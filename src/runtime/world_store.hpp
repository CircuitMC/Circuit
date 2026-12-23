// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/terrain.hpp>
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

namespace circuit::gameplay::detail { class PortalSearch; }

namespace circuit::runtime::detail {

// One 16x16x16 section. An untouched section is all air and owns no allocation.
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

    template<class Matches>
    [[nodiscard]] bool includes_if(Matches matches) const {
        if (!bits_) return matches(air);
        for (std::uint16_t i = 0; i < size_; ++i)
            if (uses_[i] && matches(palette_[i])) return true;
        return false;
    }

    [[nodiscard]] bool includes(gameplay::BlockState a, gameplay::BlockState b) const noexcept {
        if (!bits_) return a == air || b == air;
        for (std::uint16_t i = 0; i < size_; ++i)
            if (uses_[i] && (palette_[i] == a || palette_[i] == b)) return true;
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

    // Copy an immutable terrain section for its first private write.
    [[nodiscard]] Section clone() const;
    [[nodiscard]] bool same_blocks(const Section& other) const noexcept;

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
    std::unique_ptr<gameplay::BlockState[]> palette_;
    std::unique_ptr<std::uint16_t[]> uses_;
    std::unique_ptr<std::uint64_t[]> words_;
    std::uint16_t size_{1};
    std::uint16_t random_ticking_{};
    std::uint8_t bits_{};

    template <class DropCursor>
    void write_raw(std::uint32_t index, gameplay::BlockState state, DropCursor drop_cursor) {
        if (index >= cells) throw std::out_of_range("section index");
        if (state.is_unloaded()) throw std::invalid_argument("cannot store an unloaded block");
        const auto old = slot(index);
        const auto* palette = view().palette;
        const auto before = palette[old];
        if (before == state) return;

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
class ColumnStore {
public:
    // The executor validates game state before import. Order within each
    // column-owned list is immaterial. The level-wide event FIFO stays with
    // the executor, as do all counters and random state.
    enum class Import { all, light_blocks };
    explicit ColumnStore(contracts::WorldShape shape, const gameplay::LevelDump& initial = {}, Import mode = Import::all);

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

    // Called by the chunk phase with the levels computed from the tickets.
    // The caller handles unload notifications before changing access.
    void set_levels(contracts::ChunkPos pos, gameplay::ChunkLevels levels, contracts::Tick now,
                    const std::function<void()>& drop_cursor, bool live_columns = false,
                    const gameplay::Terrain* terrain = nullptr,
                    gameplay::Terrain::FluidUpdates* pending = nullptr,
                    std::uint64_t* next_order = nullptr,
                    gameplay::StructureBirth* birth = nullptr);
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

    // Append all column-owned data, including saved columns. The caller
    // canonicalizes the whole dump before publishing it.
    void append_to(gameplay::LevelDump& level, contracts::Tick now) const;

    // Refresh only columns that could have changed. The candidate set
    // also includes mutable borrows, so it is not a persistence delta.
    void touch(contracts::ChunkPos pos) { modified_.insert(pos); }
    [[nodiscard]] bool inhabit(contracts::ChunkPos pos);
    [[nodiscard]] bool modified() const { return !modified_.empty(); }
    [[nodiscard]] bool empty() const { return columns_.empty() && pending_structures_.empty(); }
    [[nodiscard]] const auto& structure_origins() const { return structure_origins_; }
    bool claim_map_target(const contracts::VersionBundle&, const gameplay::StructureProgram&, const gameplay::MapTarget&);
    [[nodiscard]] const auto& pending_structures() const { return pending_structures_; }
    [[nodiscard]] std::size_t pending_bytes() const noexcept { return pending_bytes_; }
    void published() { modified_.clear(); }
    void refresh(gameplay::LevelDump& dst, const gameplay::LevelDump& previous, contracts::Tick now) const;

    // Rules may retain pointers across other insertions and removals in
    // the same root. Keep the per-column lists dense and the pointees fixed.
    using Entities = std::vector<std::unique_ptr<gameplay::Entity>>;
    struct Payload {
        std::vector<std::pair<contracts::BlockPos, std::unique_ptr<gameplay::BlockEntity>>> block_entities;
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
        // Sorted by absolute section Y. Moving a Section moves its owning
        // pointers, never the arrays borrowed by a SectionView.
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
    contracts::WorldShape shape_;
    [[maybe_unused]] contracts::DimensionId dimension_;
    void visit(contracts::ChunkPos pos) const;
    std::unordered_map<contracts::ChunkPos, Entities> awaiting_;
    gameplay::StructureOrigins structure_origins_;
    gameplay::PendingStructures pending_structures_;
    std::size_t pending_bytes_{};
    std::unordered_map<contracts::ChunkPos, Column> columns_;
    std::unordered_set<contracts::ChunkPos> modified_;
    void append_column(gameplay::LevelDump& level, contracts::ChunkPos pos, contracts::Tick now) const;
    Column& owner(contracts::BlockPos pos);
    [[nodiscard]] const Column* loaded(contracts::ChunkPos pos) const;
    [[nodiscard]] const Section* readable(contracts::BlockPos pos) const;
};

} // namespace circuit::runtime::detail
