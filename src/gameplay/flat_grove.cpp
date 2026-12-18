// SPDX-License-Identifier: AGPL-3.0-only
#include "flat_tree.hpp"
#include <circuit/gameplay/random_sequence.hpp>
#include <algorithm>
#include <bit>
#include <limits>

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
    if (tree.rarity < 0) return std::unexpected("invalid tree rarity");
    if (tree.attempts < 0 || tree.attempts > FlatTree::max_attempts ||
        ((tree.attempts != 1 || !tree.choices.empty()) && (!tree.in_square || tree.rarity)))
        return std::unexpected("invalid tree placement count or order");
    FlatGrove result;
    result.attempts_ = tree.attempts;
    if (!tree.choices.empty()) {
        if (tree.choices.size() > FlatTree::max_choices) return std::unexpected("too many tree count choices");
        std::int32_t maximum = 0;
        for (const auto [value, weight] : tree.choices) {
            if (value < 0 || value > tree.attempts || weight < 1 ||
                result.weight_ > static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max() - weight))
                return std::unexpected("invalid tree count distribution");
            maximum = std::max(maximum, value);
            result.weight_ += static_cast<std::uint32_t>(weight);
        }
        if (maximum != tree.attempts) return std::unexpected("tree count bound mismatch");
        result.choices_ = tree.choices;
    }
    if (tree.rarity) result.probability_ = 1.f / static_cast<float>(tree.rarity);
    result.seed_ = seed;
    result.base_ = tree.height;
    result.bound_a_ = static_cast<std::uint32_t>(tree.height_rand_a) + 1;
    result.bound_b_ = static_cast<std::uint32_t>(tree.height_rand_b) + 1;
    auto sequence = source(seed);
    result.x_weight_ = weight(sequence);
    result.z_weight_ = weight(sequence);

    if (tree.in_square || tree.blob || tree.rarity) {
        auto palette = flat_detail::tree_palette(bundle, tree);
        if (!palette) return std::unexpected(palette.error());
        result.states_ = *palette;
        result.square_ = tree.in_square;
        result.blob_ = tree.blob;
    }
    auto fixed = tree;
    fixed.in_square = false;
    fixed.rarity = 0;
    fixed.attempts = 1;
    fixed.choices.clear();
    fixed.height_rand_a = fixed.height_rand_b = 0;
    const auto count = tree.height_rand_a + tree.height_rand_b + 1;
    result.variants_.resize(count);
    for (int i = 0; i < count; ++i) {
        fixed.height = tree.height + i;
        auto cells = flat_detail::tree_shape(bundle, layers, fixed);
        if (!cells) return std::unexpected(cells.error());
        if ((tree.in_square || tree.blob || tree.rarity) && i == 0)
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

RandomSequence FlatGrove::stream(std::uint64_t x, std::uint64_t z) const noexcept {
    // Calibrated on the single vegetation placement in the supported pack.
    // The offset is specific to this step and feature index.
    constexpr std::uint64_t offset = 90000;
    const auto origin = 16 * (x * x_weight_ + z * z_weight_);
    return source((seed_ ^ origin) + offset);
}

FlatGrove::Site FlatGrove::sample(std::uint64_t x, std::uint64_t z) const noexcept {
    if (!attempts_) return {.absent = true};
    auto sequence = stream(x, z);
    if (!draw_count(sequence)) return {.absent = true};
    return draw_site(sequence);
}

std::int32_t FlatGrove::draw_count(RandomSequence& sequence) const noexcept {
    if (choices_.empty()) return attempts_;
    auto ticket = draw(sequence, weight_);
    for (const auto [value, weight] : choices_) {
        const auto width = static_cast<std::uint32_t>(weight);
        if (ticket < width) return value;
        ticket -= width;
    }
    std::unreachable(); // The validated positive weights cover the draw exactly.
}

FlatGrove::Site FlatGrove::draw_site(RandomSequence& sequence) const noexcept {
    auto site = draw_position(sequence);
    if (!site.absent) draw_shape(sequence, site);
    return site;
}

FlatGrove::Site FlatGrove::draw_position(RandomSequence& sequence) const noexcept {
    Site site;
    if (probability_ && sequence.next_float() >= probability_) {
        site.absent = true;
        return site;
    }
    if (square_) {
        site.x = static_cast<int>(draw(sequence, 16));
        site.z = static_cast<int>(draw(sequence, 16));
    }
    return site;
}

void FlatGrove::draw_shape(RandomSequence& sequence, Site& site) const noexcept {
    const auto first = draw(sequence, bound_a_);
    site.variant = first + draw(sequence, bound_b_);
    if (blob_) {
        // The upper corners are always missing, but still advance the
        // sequence. Draw all 16 before clipping or considering other trees.
        for (unsigned i = 0; i < 16; ++i)
            if (draw(sequence, 2) && i >= 4) site.corners |= static_cast<std::uint16_t>(1u << i);
    }
}

bool FlatGrove::keeps(const Site& site, contracts::BlockPos p) const noexcept {
    if (!blob_) return true;
    const int depth = root_ + base_ + static_cast<int>(site.variant) - p.y;
    if (depth < 0 || depth > 3) return true;
    const int radius = 1 + depth / 2;
    if ((p.x != radius && p.x != 16 - radius) || (p.z != radius && p.z != 16 - radius)) return true;
    // Folded coordinates 14 and 15 lie on the negative side.
    const int bit = 4 * depth + 2 * (p.x == radius) + (p.z == radius);
    return (site.corners & (1u << bit)) != 0;
}

std::int32_t FlatGrove::height(contracts::ChunkPos anchor) const noexcept {
    const auto site = sample(anchor.x, anchor.z);
    return site.absent ? 0 : base_ + static_cast<std::int32_t>(site.variant);
}

FlatDecorations FlatGrove::column(contracts::ChunkPos pos) const {
    if (square_ || blob_ || probability_) return scattered_column(pos);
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
    if (!attempts_) return {};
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
            auto sequence = stream(static_cast<std::uint64_t>(pos.x) + dx,
                                   static_cast<std::uint64_t>(pos.z) + dz);
            const auto count = draw_count(sequence);
            for (int attempt = 0; attempt < count; ++attempt) {
                const auto site = draw_site(sequence);
                if (site.absent) continue;
                const auto x = 16 * dx + site.x + margin;
                const auto z = 16 * dz + site.z + margin;
                for (const auto& part : variants_[site.variant]) {
                    for (const auto& [p, state] : part) {
                        if (!keeps(site, p)) continue;
                        const int nx = x + (p.x < 8 ? p.x : p.x - 16);
                        const int nz = z + (p.z < 8 ? p.z : p.z - 16);
                        if (nx < 1 || nx >= span - 1 || nz < 1 || nz >= span - 1) continue;
                        const int index = (1 + p.y - root_) * layer + nz * span + nx;
                        // Logs win against leaves even when two roots coincide.
                        if (state == states_[0] && distances[index] != 0) {
                            distances[index] = 0;
                            frontier.push_back(index);
                        } else if (distances[index] == empty) {
                            distances[index] = leaf;
                        }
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
