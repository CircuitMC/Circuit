// SPDX-License-Identifier: AGPL-3.0-only
#include "flat_tree.hpp"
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

    if (tree.in_square) {
        auto palette = flat_detail::tree_palette(bundle, tree);
        if (!palette) return std::unexpected(palette.error());
        result.states_ = *palette;
        result.square_ = true;
    }
    auto fixed = tree;
    fixed.in_square = false;
    fixed.height_rand_a = fixed.height_rand_b = 0;
    const auto count = tree.height_rand_a + tree.height_rand_b + 1;
    result.variants_.resize(count);
    for (int i = 0; i < count; ++i) {
        fixed.height = tree.height + i;
        auto cells = flat_decorations(bundle, layers, fixed);
        if (!cells) return std::unexpected(cells.error());
        if (tree.in_square && i == 0)
            result.root_ = std::ranges::min_element(*cells, {}, [](const auto& cell) { return cell.first.y; })->first.y;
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

FlatGrove::Site FlatGrove::sample(std::uint64_t x, std::uint64_t z) const noexcept {
    // Calibrated on the single vegetation placement in the supported pack.
    // The offset is specific to this step and feature index.
    constexpr std::uint64_t offset = 90000;
    const auto origin = 16 * (x * x_weight_ + z * z_weight_);
    auto sequence = source((seed_ ^ origin) + offset);
    Site site;
    if (square_) {
        site.x = static_cast<int>(draw(sequence, 16));
        site.z = static_cast<int>(draw(sequence, 16));
    }
    const auto first = draw(sequence, bound_a_);
    site.variant = first + draw(sequence, bound_b_);
    return site;
}

std::int32_t FlatGrove::height(contracts::ChunkPos anchor) const noexcept {
    return base_ + static_cast<std::int32_t>(sample(anchor.x, anchor.z).variant);
}

FlatDecorations FlatGrove::column(contracts::ChunkPos pos) const {
    if (square_) return scattered_column(pos);
    std::array<const FlatDecorations*, 4> parts{};
    std::size_t count = 0;
    for (unsigned i = 0; i < parts.size(); ++i) {
        const auto x = static_cast<std::uint64_t>(pos.x) + (i & 1u);
        const auto z = static_cast<std::uint64_t>(pos.z) + (i >> 1);
        parts[i] = &variants_[sample(x, z).variant][i];
        count += parts[i]->size();
    }
    FlatDecorations cells;
    cells.reserve(count);
    for (const auto* part : parts) cells.insert(cells.end(), part->begin(), part->end());
    std::ranges::sort(cells, {}, &FlatDecorations::value_type::first);
    return cells;
}

// A placement affects the receiving column only. Expand the neighbouring
// proposals into a temporary volume with room for six leaf updates on each
// side. Even the widest supported crown from a second neighbour is outside
// this volume. A one-cell border lets the walk stop at its edges.
FlatDecorations FlatGrove::scattered_column(contracts::ChunkPos pos) const {
    constexpr int span = 16 + 2 * (6 + 1);
    constexpr int layer = span * span;
    constexpr int margin = 7;
    constexpr std::uint8_t empty = 255, leaf = 7;
    std::array<std::uint8_t, layer * 19> distances;
    distances.fill(empty);
    std::vector<int> frontier;
    frontier.reserve(256);
    for (int dz = -1; dz <= 1; ++dz) {
        for (int dx = -1; dx <= 1; ++dx) {
            const auto site = sample(static_cast<std::uint64_t>(pos.x) + dx,
                                     static_cast<std::uint64_t>(pos.z) + dz);
            const auto x = 16 * dx + site.x + margin;
            const auto z = 16 * dz + site.z + margin;
            for (const auto& part : variants_[site.variant]) {
                for (const auto& [p, state] : part) {
                    const int nx = x + (p.x < 8 ? p.x : p.x - 16);
                    const int nz = z + (p.z < 8 ? p.z : p.z - 16);
                    if (nx < 1 || nx >= span - 1 || nz < 1 || nz >= span - 1) continue;
                    const int index = (1 + p.y - root_) * layer + nz * span + nx;
                    // Only one root is possible per column. A trunk always
                    // survives a competing crown, independently of visit order.
                    if (state == states_[0]) {
                        distances[index] = 0;
                        frontier.push_back(index);
                    } else if (distances[index] == empty) {
                        distances[index] = leaf;
                    }
                }
            }
        }
    }

    // A shorter route through another tree only counts when leaves
    // connect it to a trunk. Never measure straight through air.
    for (std::size_t next = 0; next < frontier.size(); ++next) {
        const int at = frontier[next];
        const auto distance = distances[at] + 1;
        if (distance >= leaf) continue;
        for (const int delta : {-1, 1, -span, span, -layer, layer}) {
            auto& cell = distances[at + delta];
            if (cell != leaf) continue;
            cell = static_cast<std::uint8_t>(distance);
            frontier.push_back(at + delta);
        }
    }
    FlatDecorations cells;
    cells.reserve(128);
    for (int x = 0; x < 16; ++x) {
        for (int y = 0; y <= 16; ++y) {
            const int row = (1 + y) * layer + margin * span + x + margin;
            for (int z = 0; z < 16; ++z) {
                const auto d = distances[row + z * span];
                if (d == empty) continue;
                cells.emplace_back(contracts::BlockPos{x, root_ + y, z}, states_[d]);
            }
        }
    }
    return cells;
}
} // namespace circuit::gameplay
