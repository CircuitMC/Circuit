// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/flat.hpp>
#include <circuit/gameplay/random_sequence.hpp>
#include <algorithm>
#include <bit>

namespace circuit::gameplay {
namespace {
// The seed path is local to decoration. Never draw from any simulation
// sequence, or advance a neighbour's generator in order to read its tree.
RandomSequence source(std::uint64_t seed) noexcept {
    return RandomSequence::create(std::bit_cast<std::int64_t>(seed), {}, {0, true, false});
}

std::uint64_t weight(RandomSequence& rng) noexcept {
    const auto high = rng.next_long() & 0xffffffff00000000ull;
    const auto low = static_cast<std::uint32_t>(rng.next_long() >> 32);
    // The second word is signed. Addition can borrow from the high word.
    return (high + static_cast<std::uint64_t>(std::bit_cast<std::int32_t>(low))) | 1;
}

std::uint32_t draw(RandomSequence& rng, std::uint32_t bound) noexcept {
    // A bound of one still consumes a draw. Reject the incomplete bucket
    // at the top of the 31-bit range before reducing non-power-of-two bounds.
    if (std::has_single_bit(bound))
        return static_cast<std::uint32_t>(((rng.next_long() >> 33) * bound) >> 31);
    const auto limit = ((1u << 31) / bound) * bound;
    for (;;) {
        const auto value = static_cast<std::uint32_t>(rng.next_long() >> 33);
        if (value < limit) return value % bound;
    }
}
} // namespace

std::expected<FlatGrove, std::string> FlatGrove::compile(
    const contracts::VersionBundle& bundle, std::span<const FlatLayer> layers,
    const FlatTree& tree, std::uint64_t seed) {
    if (tree.height < 3 || tree.height > 16 || tree.height_rand_a < 0 || tree.height_rand_b < 0 ||
        tree.height_rand_a > 16 - tree.height || tree.height_rand_b > 16 - tree.height - tree.height_rand_a)
        return std::unexpected("unsupported tree height range");
    FlatGrove result;
    result.seed_ = seed;
    result.base_ = tree.height;
    result.bound_a_ = static_cast<std::uint32_t>(tree.height_rand_a) + 1;
    result.bound_b_ = static_cast<std::uint32_t>(tree.height_rand_b) + 1;
    auto sequence = source(seed);
    result.x_weight_ = weight(sequence);
    result.z_weight_ = weight(sequence);

    auto fixed = tree;
    fixed.height_rand_a = fixed.height_rand_b = 0;
    const auto count = tree.height_rand_a + tree.height_rand_b + 1;
    result.variants_.resize(count);
    for (int i = 0; i < count; ++i) {
        fixed.height = tree.height + i;
        auto cells = flat_decorations(bundle, layers, fixed);
        if (!cells) return std::unexpected(cells.error());
        for (const auto& cell : *cells) {
            // Crowns span fewer than eight blocks. Folded coordinates in
            // the upper half come from the next column along that axis.
            const auto& p = cell.first;
            const unsigned offset = (p.x >= 8 ? 1u : 0u) | (p.z >= 8 ? 2u : 0u);
            result.variants_[i][offset].push_back(cell);
        }
    }
    return result;
}

std::uint32_t FlatGrove::index(std::uint64_t x, std::uint64_t z) const noexcept {
    // Calibrated on the single vegetation placement in the supported pack.
    // The offset is specific to this step and feature index.
    constexpr std::uint64_t offset = 90000;
    const auto origin = 16 * (x * x_weight_ + z * z_weight_);
    auto sequence = source((seed_ ^ origin) + offset);
    const auto first = draw(sequence, bound_a_);
    return first + draw(sequence, bound_b_);
}

std::int32_t FlatGrove::height(contracts::ChunkPos anchor) const noexcept {
    return base_ + static_cast<std::int32_t>(index(anchor.x, anchor.z));
}

FlatDecorations FlatGrove::column(contracts::ChunkPos pos) const {
    std::array<const FlatDecorations*, 4> parts{};
    std::size_t count = 0;
    for (unsigned i = 0; i < parts.size(); ++i) {
        const auto x = static_cast<std::uint64_t>(pos.x) + (i & 1u);
        const auto z = static_cast<std::uint64_t>(pos.z) + (i >> 1);
        parts[i] = &variants_[index(x, z)][i];
        count += parts[i]->size();
    }
    FlatDecorations cells;
    cells.reserve(count);
    for (const auto* part : parts) cells.insert(cells.end(), part->begin(), part->end());
    std::ranges::sort(cells, {}, &FlatDecorations::value_type::first);
    return cells;
}
} // namespace circuit::gameplay
