// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>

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
    // Missing and saved columns and positions outside the height have no view.
    [[nodiscard]] std::optional<gameplay::SectionView> section(contracts::BlockPos pos) const;
    [[nodiscard]] bool ticks_randomly(contracts::BlockPos pos) const;
    [[nodiscard]] std::optional<contracts::Generation> generation(contracts::ChunkPos pos) const;

    template <class DropCursor>
    void write(contracts::BlockPos pos, gameplay::BlockState state, DropCursor drop_cursor) {
        auto& column = owner(pos);
        if (column.record.level == gameplay::ChunkLevel::unloaded) throw std::logic_error("write to saved column");
        if (state.is_unloaded()) throw std::invalid_argument("cannot store an unloaded block");
        if (auto* section = column.find_or_create(pos.y >> 4, !state.is_air()))
            section->write(contracts::section_local_index(pos), state, drop_cursor);
    }

    // Called by the chunk phase with the levels computed from the tickets.
    // The caller handles unload notifications before changing access.
    void set_levels(contracts::ChunkPos pos, gameplay::ChunkLevels levels, contracts::Tick now,
                    const std::function<void()>& drop_cursor);

    // After the level transitions, assign IDs from the world's counter in
    // (column, old ID) order. The observer may record but not mutate the store.
    void return_entities(contracts::Tick now, std::uint64_t& next_id,
                         const std::function<void(contracts::EntityId, const gameplay::Entity&)>& observe);

    // Append all column-owned data, including saved columns. The caller
    // canonicalizes the whole dump before publishing it.
    void append_to(gameplay::LevelDump& level, contracts::Tick now) const;

    // Rules may retain pointers across other insertions and removals in
    // the same root. Keep the per-column lists dense and the pointees fixed.
    using Entities = std::vector<std::unique_ptr<gameplay::Entity>>;
    struct Payload {
        std::vector<std::pair<contracts::BlockPos, std::unique_ptr<gameplay::BlockEntity>>> block_entities;
        Entities entities;
        std::vector<gameplay::LevelDump::PendingTick> ticks;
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
    struct Column {
        gameplay::LevelDump::Chunk record;
        // Sorted by absolute section Y. Moving a Section moves its owning
        // pointers, never the arrays borrowed by a SectionView.
        std::vector<Entry> sections;
        std::unique_ptr<Payload> payload;

        Payload& data();
        [[nodiscard]] const Section& at(std::int32_t y) const;
        Section* find_or_create(std::int32_t y, bool create);
    };

    contracts::WorldShape shape_;
    [[maybe_unused]] contracts::DimensionId dimension_;
    void visit(contracts::ChunkPos pos) const;
    std::unordered_map<contracts::ChunkPos, Entities> awaiting_;
    std::unordered_map<contracts::ChunkPos, Column> columns_;
    Column& owner(contracts::BlockPos pos);
    [[nodiscard]] const Column* loaded(contracts::ChunkPos pos) const;
    [[nodiscard]] const Section* readable(contracts::BlockPos pos) const;
};

} // namespace circuit::runtime::detail
