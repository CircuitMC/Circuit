// SPDX-License-Identifier: AGPL-3.0-only
#include "world_store.hpp"

namespace circuit::runtime::detail {
namespace {
// Same low-bit-first layout as SectionView. Padding at the end of a word
// is unused even when it could hold part of the next index.
void put(std::uint64_t* words, unsigned bits, std::uint32_t index, std::uint16_t slot) {
    const auto per = 64 / bits;
    const auto shift = index % per * bits;
    const auto mask = ((std::uint64_t{1} << bits) - 1) << shift;
    auto& word = words[index / per];
    word = (word & ~mask) | (std::uint64_t{slot} << shift);
}
} // namespace

std::uint16_t Section::slot(std::uint32_t index) const noexcept {
    if (!bits_) return 0;
    const auto per = 64 / bits_;
    const auto shift = index % per * bits_;
    return static_cast<std::uint16_t>((words_[index / per] >> shift) & ((1u << bits_) - 1));
}

void Section::grow() {
    const auto width = bits_ + 1;
    const auto capacity = 1u << width;
    const auto per = 64 / width;
    auto palette = std::make_unique<gameplay::BlockState[]>(capacity);
    auto uses = std::make_unique<std::uint16_t[]>(capacity);
    auto words = std::make_unique<std::uint64_t[]>((cells + per - 1) / per);
    if (bits_) {
        std::copy_n(palette_.get(), size_, palette.get());
        std::copy_n(uses_.get(), size_, uses.get());
        for (std::uint32_t i = 0; i < cells; ++i) put(words.get(), width, i, slot(i));
    } else {
        palette[0] = air;
        uses[0] = cells;
    }
    palette_ = std::move(palette);
    uses_ = std::move(uses);
    words_ = std::move(words);
    bits_ = width;
}

std::uint16_t Section::insert(std::uint16_t old, gameplay::BlockState state) {
    // Recycle dead entries before growing. With 4096 live states the old
    // cell necessarily owns its slot alone, so 12 bits always suffice.
    std::uint16_t next = size_;
    if (bits_) {
        if (uses_[old] == 1) next = old;
        else {
            for (std::uint16_t i = 0; i < size_; ++i)
                if (!uses_[i]) {
                    next = i;
                    break;
                }
        }
    }
    if (next == size_) {
        if (size_ == (1u << bits_)) grow();
        ++size_;
    }
    palette_[next] = state;
    return next;
}

void Section::replace(std::uint32_t index, std::uint16_t old, std::uint16_t next, gameplay::BlockState before, gameplay::BlockState state) {
    --uses_[old];
    ++uses_[next];
    put(words_.get(), bits_, index, next);
    if (gameplay::ticks_section_randomly(before)) --random_ticking_;
    if (gameplay::ticks_section_randomly(state)) ++random_ticking_;
}

void Section::append_blocks(contracts::BlockPos origin, gameplay::LevelDump& level) const {
    if (!bits_) return;
    const auto blocks = view();
    for (int x = 0; x < 16; ++x)
        for (int y = 0; y < 16; ++y)
            for (int z = 0; z < 16; ++z) {
                const auto state = blocks.at(contracts::section_local_index({x, y, z}));
                if (!state.is_air()) level.blocks.emplace_back(contracts::BlockPos{origin.x + x, origin.y + y, origin.z + z}, state.raw());
            }
}

} // namespace circuit::runtime::detail
