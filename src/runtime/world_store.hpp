// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <algorithm>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <utility>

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
        if (index >= cells) throw std::out_of_range("section index");
        if (state.is_unloaded()) throw std::invalid_argument("cannot store an unloaded block");
        if (state.is_air()) state = air;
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

    // Transfer the storage to the saved column. Its old slot becomes empty.
    template <class DropCursor>
    [[nodiscard]] Section unload(DropCursor drop_cursor) {
        drop_cursor();
        return std::exchange(*this, Section{});
    }

    // Append non-air cells in BlockPos order. The caller canonicalizes the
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

    [[nodiscard]] std::uint16_t slot(std::uint32_t index) const noexcept;
    void grow();
    std::uint16_t insert(std::uint16_t old, gameplay::BlockState state);
    void replace(std::uint32_t index, std::uint16_t old, std::uint16_t next, gameplay::BlockState before, gameplay::BlockState state);
};

} // namespace circuit::runtime::detail
