// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/column_blocks.hpp>
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/terrain.hpp>
#include "projection.hpp"
#include <circuit/runtime/interrupt.hpp>
#include <circuit/gameplay/structure_program.hpp>
#include <algorithm>
#include <array>
#include <set>
#include <span>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace circuit::gameplay { struct GeneratedColumn; }
namespace circuit::gameplay::detail { class PortalSearch; }
namespace circuit::gameplay::places { class Search; }

namespace circuit::runtime::detail {

// One 16x16x16 section. An untouched section is all air and owns no allocation.
// A copy shares the storage until either side writes, so the images of a
// published tick and the light solver's blocks cost nothing while unchanged.
// The executor supplies a callback that drops its RuleContext cursor if it
// points here. A write into the word array alone keeps that cursor valid.
class Section {
public:
    [[nodiscard]] gameplay::SectionView view() const noexcept {
        return gameplay::SectionView::make(bits_ ? palette_.get() : &air, words_.get(), bits_);
    }
    [[nodiscard]] bool ticks_randomly() const noexcept { return random_ticking_ != 0; }

    [[nodiscard]] bool has_blocks() const noexcept {
        if (!bits_) return false;
        // A palette slot survives removal of its last block.
        for (std::uint16_t i = 0; i < size_; ++i)
            if (uses_[i] && !palette_[i].is_air()) return true;
        return false;
    }

    // Calls out(index), ascending, for each cell whose state matches. Asks
    // once for each state in use and stops after the last such cell.
    template <class Matches, class Out>
    void visit(Matches matches, Out out) const {
        if (!bits_) {
            if (matches(air))
                for (std::uint32_t i = 0; i < cells; ++i) out(i);
            return;
        }
        // Most sections have none and allocate nothing.
        std::vector<bool> wanted;
        std::size_t left = 0;
        for (std::uint16_t i = 0; i < size_; ++i)
            if (uses_[i] && matches(palette_[i])) {
                wanted.resize(size_);
                wanted[i] = true;
                left += uses_[i];
            }
        for (std::uint32_t i = 0; left; ++i)
            if (wanted[slot(i)]) {
                out(i);
                --left;
            }
    }

    // The cells that hold anything but ordinary air.
    [[nodiscard]] std::size_t block_count() const noexcept {
        std::size_t count = 0;
        if (bits_)
            for (std::uint16_t i = 0; i < size_; ++i)
                if (palette_[i] != air) count += uses_[i];
        return count;
    }

    [[nodiscard]] bool includes(gameplay::BlockState a, gameplay::BlockState b) const noexcept {
        if (!bits_) return a == air || b == air;
        for (std::uint16_t i = 0; i < size_; ++i)
            if (uses_[i] && (palette_[i] == a || palette_[i] == b)) return true;
        return false;
    }

    [[nodiscard]] bool holds(std::uint32_t first, std::uint32_t last) const noexcept {
        if (!bits_) return air.raw() >= first && air.raw() <= last;
        for (std::uint16_t i = 0; i < size_; ++i)
            if (uses_[i] && palette_[i].raw() >= first && palette_[i].raw() <= last) return true;
        return false;
    }

    // index is section_local_index(pos). States come from validated commands
    // and rules. As in the oracle, all three kinds of air read back as air.
    template <class DropCursor>
    void write(std::uint32_t index, gameplay::BlockState state, DropCursor drop_cursor) {
        write_raw(index, state.is_air() ? air : state, drop_cursor);
    }

    // Initial population only, before a cursor can borrow this section.
    // Saved cave and void air are distinct states until a rule writes here.
    void restore_cell(std::uint32_t index, gameplay::BlockState state) {
        write_raw(index, state, [] {});
    }

    // An independent copy with storage of its own.
    [[nodiscard]] Section clone() const;
    [[nodiscard]] bool same_blocks(const Section& other) const noexcept;
    // Both read the same arrays. Equal sections may still be stored apart.
    [[nodiscard]] bool shares(const Section& other) const noexcept { return words_ == other.words_; }

    // Calls out(index) for each cell that differs from `before`.
    template <class Out>
    void diff(const Section& before, Out out) const {
        if (shares(before)) return;
        const auto old = before.view(), now = view();
        // Below equal palettes an equal word holds equal cells.
        const bool aligned = bits_ && bits_ == before.bits_ &&
            std::equal(palette_.get(), palette_.get() + std::min(size_, before.size_), before.palette_.get());
        const std::uint32_t step = aligned ? 64 / bits_ : cells;
        for (std::uint32_t first = 0, word = 0; first < cells; first += step, ++word) {
            if (aligned && words_[word] == before.words_[word]) continue;
            for (auto i = first; i < std::min(cells, first + step); ++i)
                if (now.at(i) != old.at(i)) out(i);
        }
    }

    // Transfer the storage to the saved column. Its old slot becomes empty.
    template <class DropCursor>
    [[nodiscard]] Section unload(DropCursor drop_cursor) {
        drop_cursor();
        return std::exchange(*this, Section{});
    }

    // Append all cells except ordinary air in BlockPos order. The caller canonicalizes the
    // whole level after collecting all sections.
    void append_blocks(contracts::BlockPos origin, gameplay::LevelDump& level) const;

private:
    static constexpr auto air = gameplay::blocks::air();
    static constexpr std::uint32_t cells = 4096;
    // Shared by copies of this section and immutable while they exist.
    std::shared_ptr<gameplay::BlockState[]> palette_;
    std::shared_ptr<std::uint16_t[]> uses_;
    std::shared_ptr<std::uint64_t[]> words_;
    std::uint16_t size_{1};
    std::uint16_t random_ticking_{};
    std::uint8_t bits_{};

    template <class DropCursor>
    void write_raw(std::uint32_t index, gameplay::BlockState state, DropCursor drop_cursor) {
        if (index >= cells) throw std::out_of_range("section index");
        if (state.is_unloaded()) throw std::invalid_argument("cannot store an unloaded block");
        const auto old = slot(index);
        const auto before = view().palette[old];
        if (before == state) return;
        if (words_.use_count() > 1) {
            drop_cursor();
            *this = clone();
        }

        const auto* palette = view().palette;
        const auto* end = palette + size_;
        const auto* found = std::find(palette, end, state);
        auto next = static_cast<std::uint16_t>(found - palette);
        if (found == end) {
            drop_cursor();
            next = insert(old, state);
        }
        replace(index, old, next, before, state);
    }

    [[nodiscard]] std::uint16_t slot(std::uint32_t index) const noexcept;
    void grow();
    std::uint16_t insert(std::uint16_t old, gameplay::BlockState state);
    void replace(std::uint32_t index, std::uint16_t old, std::uint16_t next, gameplay::BlockState before, gameplay::BlockState state);
};

// One dimension. A node owns its sections and keeps the less frequently
// accessed records out of the block lookup path. Unloading hides the node
// without discarding the data needed for a subsequent reload.
class PackedColumns;

class ColumnStore {
public:
    // The executor validates game state before import. Order within each
    // column-owned list is immaterial. The level-wide event FIFO stays with
    // the executor, as do all counters and random state.
    enum class Import { all, light_blocks };
    explicit ColumnStore(contracts::WorldShape shape, const gameplay::LevelDump& initial = {}, Import mode = Import::all,
                         const std::atomic<bool>* interrupt = nullptr);

    // A view borrows the palette and words until the next cursor drop.
    void find_portal(gameplay::detail::PortalSearch& search) const;
    [[nodiscard]] std::vector<contracts::BlockPos> find_blocks(contracts::ChunkPos low,
                                                               contracts::ChunkPos high,
                                                               bool (*matches)(gameplay::BlockState)) const;
    [[nodiscard]] std::vector<contracts::BlockPos> lightning_rods(contracts::ChunkPos low,
                                                                 contracts::ChunkPos high) const;
    // Missing and saved columns and positions outside the height have no view.
    [[nodiscard]] std::optional<gameplay::SectionView> section(contracts::BlockPos pos) const;
    [[nodiscard]] std::optional<std::int32_t> column_top(std::int32_t x, std::int32_t z) const;
    [[nodiscard]] bool ticks_randomly(contracts::BlockPos pos) const;
    // Whether the section of a position has a state between two raw values.
    [[nodiscard]] bool holds(contracts::BlockPos pos, std::uint32_t first, std::uint32_t last) const;
    [[nodiscard]] std::int32_t next_random_section(contracts::ChunkPos pos, std::int32_t first) const;
    [[nodiscard]] std::optional<contracts::Generation> generation(contracts::ChunkPos pos) const;
    [[nodiscard]] std::optional<std::uint32_t> light_coverage(contracts::ChunkPos pos) const;

    template <class DropCursor>
    void write(contracts::BlockPos pos, gameplay::BlockState state, DropCursor drop_cursor) {
        auto& column = owner(pos);
        if (column.record.level == gameplay::ChunkLevel::unloaded) throw std::logic_error("write to saved column");
        if (state.is_unloaded()) throw std::invalid_argument("cannot store an unloaded block");
        touch(contracts::chunk_of(pos));
        const auto y = pos.y >> 4;
        const auto index = contracts::section_local_index(pos);
        if (column.generated) {
            if (auto* section = column.blocks.find_or_create(y, false)) {
                section->write(index, state, drop_cursor);
                return;
            }
            if (const auto* shared = flat_.find(y)) {
                if (shared->view().at(index) == (state.is_air() ? gameplay::blocks::air() : state)) return;
                // Even a write of an existing palette entry changes the
                // borrowed array when this column stops sharing the section.
                auto copy = shared->clone();
                copy.write(index, state, [] {});
                drop_cursor();
                *column.blocks.find_or_create(y, true) = std::move(copy);
                return;
            }
        }
        if (auto* section = column.blocks.find_or_create(y, !state.is_air()))
            section->write(index, state, drop_cursor);
    }

    // Install once during construction, before borrowing any section
    // views. Restored data is shared only after checking every cell.
    void set_flat_terrain(std::span<const std::pair<std::int32_t, gameplay::BlockState>> rows,
                          std::span<const std::pair<contracts::BlockPos, gameplay::BlockState>> decorations = {});
    // Bottom through the highest non-air row, including gaps. Empty if
    // even one of these columns differs from the plain layer template.
    [[nodiscard]] std::span<const gameplay::BlockState> common_layers(std::span<const contracts::ChunkPos> area) const;

    // Called by the chunk phase with the levels computed from the tickets.
    // The caller handles unload notifications before changing access.
    void set_levels(contracts::ChunkPos pos, gameplay::ChunkLevels levels, contracts::Tick now,
                    const std::function<void()>& drop_cursor, bool live_columns = false,
                    const gameplay::Terrain* terrain = nullptr,
                    gameplay::GeneratedColumn* generated = nullptr,
                    std::uint64_t* next_order = nullptr,
                    gameplay::StructureBirth* birth = nullptr);
    // After set_levels unloaded the column.
    void save_moving_blocks(contracts::ChunkPos pos, const contracts::VersionBundle& bundle);
    [[nodiscard]] std::optional<std::size_t> pending_after(
        contracts::ChunkPos, const gameplay::StructureBirth&) const;

    // Each list merges the heads of runnable column heaps. A suspended
    // column keeps its remaining ticks locally until it can run again.
    void resume(contracts::Tick now);
    void schedule(contracts::TickList list, gameplay::ScheduledTick tick);
    [[nodiscard]] std::vector<gameplay::ScheduledTick> drain(contracts::TickList list, contracts::Tick now,
                                                            std::size_t limit);

    // After the level transitions, assign IDs from the world's counter in
    // (column, old ID) order. The observer may record but not mutate the store.
    void return_entities(const contracts::VersionBundle& bundle, contracts::Tick now, std::uint64_t& next_id,
                         const std::function<void(contracts::EntityId, const gameplay::Entity&)>& observe);

    // Append all column-owned data, including saved columns. The blocks are
    // in canonical order; the caller canonicalizes the other lists.
    void append_to(gameplay::LevelDump& level, contracts::Tick now) const;
    // Append everything except blocks and return their independent packed copy.
    [[nodiscard]] std::shared_ptr<const PackedColumns> snapshot(gameplay::LevelDump& level, contracts::Tick now) const;
    [[nodiscard]] bool empty() const { return columns_.empty() && pending_structures_.empty(); }
    [[nodiscard]] const auto& structure_origins() const { return structure_origins_; }
    void find_place(gameplay::places::Search& search) const;
    bool claim_map_target(const contracts::VersionBundle&, const gameplay::StructureProgram&, const gameplay::MapTarget&);
    [[nodiscard]] const auto& pending_structures() const { return pending_structures_; }
    [[nodiscard]] std::size_t pending_bytes() const noexcept { return pending_bytes_; }
    // Whether the last published tick changed the unfinished columns.
    [[nodiscard]] bool pending_changed() const { return pending_changed_; }

    // A tracked store remembers what it last published of each loaded
    // column, its image. publish() compares the touched columns with their
    // images and reports the differences, so its cost follows the changes.
    // Every mutation of a column needs a touch() in the same tick, and one
    // of an unloaded column, which has no image, needs it beforehand. An
    // audited store also keeps the images of unloaded columns and throws
    // when a column changed without its mark.
    void track(contracts::Tick now, bool audit);
    void touch(contracts::ChunkPos pos) {
        if (tracked_ && modified_.insert(pos).second) remember(pos);
    }
    bool inhabit(contracts::ChunkPos pos);
    void set_biomes(contracts::ChunkPos pos, gameplay::ColumnBiomes biomes);
    void begin_tick() { starts_.clear(); }
    void publish(contracts::Tick now, Published& out);
    // Capture the completed step before the next command batch can move
    // or remove the entity. Only a ticket change needs the visits in ID order.
    struct Step {
        contracts::EntityId id;
        contracts::ChunkPos column;
        gameplay::EntityKind kind;
    };
    [[nodiscard]] std::span<const Step> stepped() {
        std::ranges::sort(stepped_, {}, &Step::id);
        return stepped_;
    }

    // Reads of the state at the start of the current tick or, between two
    // ticks, of the last one.
    [[nodiscard]] std::optional<contracts::Generation> start_generation(contracts::ChunkPos pos) const;
    [[nodiscard]] std::optional<std::uint8_t> start_piston(contracts::BlockPos pos) const;
    [[nodiscard]] std::vector<contracts::ChunkPos> start_columns() const;

    // For the light solver's blocks: make `pos` a loaded column that shares
    // the sections `live` has, or had at the start; and drop it again.
    void share_start(contracts::ChunkPos pos, const ColumnStore& live);
    void share(contracts::ChunkPos pos, const ColumnStore& live);
    void forget(contracts::ChunkPos pos);

    // Rules may retain pointers across other insertions and removals in
    // the same root. Keep the per-column lists dense and the pointees fixed.
    using Entities = std::vector<std::unique_ptr<gameplay::Entity>>;
    struct Payload {
        std::vector<std::pair<contracts::BlockPos, std::unique_ptr<gameplay::BlockEntity>>> block_entities;
        // Only dense columns need an index. The vector still owns the
        // objects and determines their order.
        using BlockIndex = std::unordered_map<contracts::BlockPos, gameplay::BlockEntity*>;
        std::unique_ptr<BlockIndex> by_position;
        Entities entities;
        std::array<std::vector<gameplay::ScheduledTick>, 2> ticks;
        gameplay::TurnOffs turn_offs;
    };
    [[nodiscard]] const gameplay::LevelDump::Chunk* record(contracts::ChunkPos pos) const;
    [[nodiscard]] Payload* payload(contracts::ChunkPos pos);
    [[nodiscard]] Payload& ensure_payload(contracts::ChunkPos pos);

    // A rule may spawn across the boundary before the adjacent column
    // loads. Keep its ID without inventing a column or a reload.
    [[nodiscard]] Entities& entities(contracts::ChunkPos pos);
    [[nodiscard]] const auto& awaiting_first_load() const { return awaiting_; }

private:
    struct Entry {
        std::int32_t y;
        Section section;
    };
    struct Sections {
        // Sorted by absolute section Y. Moving or copying a Section never
        // moves the arrays borrowed by a SectionView.
        std::vector<Entry> entries;
        [[nodiscard]] const Section* find(std::int32_t y) const;
        Section* find_or_create(std::int32_t y, bool create);
    };
    struct Column {
        gameplay::LevelDump::Chunk record;
        Sections blocks;
        std::unique_ptr<Payload> payload;
        // A private section shadows the entire corresponding flat section,
        // including cells that the player removed.
        bool generated{};

        Payload& data();
    };

    struct Earlier {
        bool operator()(const gameplay::ScheduledTick& a, const gameplay::ScheduledTick& b) const {
            return gameplay::tick_before(a, b);
        }
    };
    std::array<std::set<gameplay::ScheduledTick, Earlier>, 2> ready_;
    std::set<std::pair<contracts::Tick, contracts::ChunkPos>> resumes_;
    std::set<contracts::ChunkPos> returning_;
    void index(const Column& column, bool add);

    Sections flat_;
    std::vector<gameplay::BlockState> layers_;
    contracts::WorldShape shape_;
    [[maybe_unused]] contracts::DimensionId dimension_;
    void visit(contracts::ChunkPos pos) const;
    std::unordered_map<contracts::ChunkPos, Entities> awaiting_;
    gameplay::StructureOrigins structure_origins_;
    gameplay::PendingStructures pending_structures_;
    std::size_t pending_bytes_{};
    // As last published, once this tick edits them. An explored world has
    // too many of them to copy or compare on every tick.
    std::optional<gameplay::PendingStructures> pending_before_;
    bool pending_changed_{};
    void edit_pending() {
        if (tracked_ && !pending_before_) pending_before_ = pending_structures_;
    }
    std::unordered_map<contracts::ChunkPos, Column> columns_;

    // Nearly every read of the world starts with its column, and most of
    // them stay in a few. The map keeps a column in place until forget().
    struct Near {
        contracts::ChunkPos pos;
        Column* column{};
    };
    static constexpr std::int32_t near_side = 16;
    mutable std::array<Near, near_side * near_side> near_{};
    [[nodiscard]] Near& near(contracts::ChunkPos pos) const {
        return near_[static_cast<std::size_t>((pos.x & (near_side - 1)) * near_side + (pos.z & (near_side - 1)))];
    }
    [[nodiscard]] Column* find_column(contracts::ChunkPos pos) const {
        auto& known = near(pos);
        if (known.column && known.pos == pos) return known.column;
        return search_column(pos);
    }
    // Moving between distant players evicts whole neighborhoods from near_.
    // Keep a second, bounded set of pointers for these revisits. Cache no
    // misses or load levels: arrivals and departures take effect immediately.
    struct alignas(64) Bucket {
        std::array<Near, 4> entries{};
    };
    mutable std::vector<Bucket> recent_;
    [[nodiscard]] Bucket& bucket(contracts::ChunkPos pos) const {
        return recent_[std::hash<contracts::ChunkPos>{}(pos) & (recent_.size() - 1)];
    }
    Column* search_column(contracts::ChunkPos pos) const;

    // What the last publish said of one column. The sections are shared
    // with the column until it writes to them.
    struct Image {
        bool exists{}; // false while its entities await the first load
        gameplay::LevelDump::Chunk record;
        Sections blocks;
        bool generated{};
        std::vector<std::pair<contracts::BlockPos, gameplay::BlockEntity>> block_entities; // by position
        std::vector<gameplay::Entity> entities;                                            // by ID
        std::array<std::vector<gameplay::ScheduledTick>, 2> ticks;                         // in heap order
        gameplay::TurnOffs turn_offs;
    };
    // What a changed column was before the last publish.
    struct Start {
        gameplay::LevelDump::Chunk record;
        Sections blocks;
        bool generated{};
        std::vector<std::pair<contracts::BlockPos, std::uint8_t>> pistons; // moving, by position
    };
    // The changed cells of one section: bit z of rows[x << 4 | y].
    struct Edit {
        contracts::ChunkPos pos;
        std::int32_t y;
        Section cells;
        std::array<std::uint16_t, 256> rows{};
    };
    bool tracked_{}, audit_{};
    std::vector<Edit> edits_; // of the publish in progress
    std::unordered_set<contracts::ChunkPos> modified_;
    std::vector<contracts::ChunkPos> inhabited_;
    std::unordered_map<contracts::ChunkPos, Image> images_;
    std::unordered_map<contracts::ChunkPos, Start> starts_;
    std::vector<Step> stepped_;
    void remember_step(const gameplay::Entity& e, contracts::Tick now) {
        if (now && e.last_tick == now && !e.returns)
            stepped_.push_back({e.id, contracts::chunk_of(contracts::block_of(e.position)), e.kind});
    }
    void remember(contracts::ChunkPos pos);
    [[nodiscard]] Image image_of(contracts::ChunkPos pos, contracts::Tick now) const;
    void require_marked(contracts::ChunkPos pos, contracts::Tick now) const;
    void compare(contracts::ChunkPos pos, contracts::Tick now, Published& out);
    void report_edits(ChangeFeed& feed);
    [[nodiscard]] const Section* section_of(const Sections& own, bool generated, std::int32_t y) const;
    void share(contracts::ChunkPos pos, const ColumnStore& live, const Sections& own, bool generated);
    void append_records(gameplay::LevelDump& level, contracts::Tick now) const;
    void append_blocks(gameplay::LevelDump& level) const;
    void append_blocks(contracts::ChunkPos pos, decltype(gameplay::LevelDump::blocks)& out) const;
    friend class PackedColumns;
    void append_column(gameplay::LevelDump& level, contracts::ChunkPos pos, contracts::Tick now) const;
    Column& owner(contracts::BlockPos pos);
    [[nodiscard]] const Column* loaded(contracts::ChunkPos pos) const;
    [[nodiscard]] const Section* readable(contracts::BlockPos pos) const;
};

// A copy of the blocks of a store that shares nothing with it.
class PackedColumns final : public gameplay::ColumnBlocks {
    ColumnStore store_;
public:
    explicit PackedColumns(const ColumnStore& live);
    void append(contracts::ChunkPos, decltype(gameplay::LevelDump::blocks)&) const override;
    // All columns at once, in the order of a dump.
    void expand(gameplay::LevelDump&) const;
};

} // namespace circuit::runtime::detail
