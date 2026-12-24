// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_igloo.hpp"
#include "portal_blocks.hpp"
#include "ruin_slice.hpp"
#include "structure_order.hpp"
#include "structure_json.hpp"
#include "terrain_noise.hpp"
#include <circuit/gameplay/decoration_random.hpp>
#include <algorithm>
#include <bit>
#include <limits>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using structure_json::bad;
namespace draw = gameplay::decoration;

int height(const Sites& sites, const StructureFloor& floor, int x, int z, bool land) {
    if (land) return sites.surface(x, z);
    const auto y = floor({x, 0, z}, StructureProbe::ocean_floor);
    if (!y) bad("missing raw floor for shipwreck");
    return *y + 1;
}

} // namespace

BlockPos ship_cell(const Piece& piece, BlockPos local) {
    if (piece.element->ruin) return ruin_cell(piece, local);
    if (piece.element->igloo != IglooPart::none) return igloo_cell(piece, local);
    int x = local.x - 4, z = local.z - 15;
    for (unsigned i = 0; i < static_cast<unsigned>(piece.rotation); ++i) {
        const auto tmp = x;
        x = -z;
        z = tmp;
    }
    return {piece.origin.x + 4 + x, piece.origin.y + local.y, piece.origin.z + 15 + z};
}

std::optional<Assembly> ship_marker(ChunkPos pos, const gameplay::StructureSet::Member& member,
    const Root& root, gameplay::LevelRandom& random, const Sites& sites, const StructureFloor& floor) {
    const auto turn = static_cast<TemplateRotation>(random.next_int(4));
    const auto& choice = root.pool->entries.at(random.next_int(root.pool->total));
    const auto origin = chunk_origin(pos, ship_marker_y);
    if (!std::ranges::all_of(sites.palette(), [&](const auto& biome) { return member.allows(biome); })) {
        const int x = origin.x + 8, z = origin.z + 8;
        if (!sites.possible(member, x, z)) return {};
        const int y = height(sites, floor, x, z, choice.beached) - 1;
        if (!member.allows(sites.biome(x >> 2, y >> 2, z >> 2))) return {};
    }
    Piece piece{&choice, turn, origin, {}, {}};
    const auto& size = choice.hull->size;
    const auto first = ship_cell(piece, {});
    const auto last = ship_cell(piece, {size.x - 1, size.y - 1, size.z - 1});
    piece.box = {{std::min(first.x, last.x), first.y, std::min(first.z, last.z)},
                 {std::max(first.x, last.x), last.y, std::max(first.z, last.z)}};
    if (!within_border(piece.box.low) || !within_border(piece.box.high) ||
        !within_border(BlockPos{origin.x + size.x - 1, origin.y, origin.z + size.z - 1})) return {};
    return Assembly{{piece}, piece.box, origin.y};
}

int ship_height(const Piece& piece, const Sites& sites, const StructureFloor& floor) {
    // Slope probes in both releases use the unrotated template rectangle.
    // An earlier feature can replace blocks here without moving this plane.
    const auto size = piece.element->hull->size;
    int total{}, lowest = std::numeric_limits<int>::max();
    for (int z = 0; z < size.z; ++z) for (int x = 0; x < size.x; ++x) {
        const auto top = height(sites, floor, piece.origin.x + x, piece.origin.z + z, piece.element->beached);
        lowest = std::min(lowest, top);
        total += top;
    }
    if (piece.element->beached) return lowest - size.y / 2;
    return total / (size.x * size.z);
}

void move_ship(Piece& piece, int y) {
    piece.box.low.y = piece.origin.y = y;
    piece.box.high.y = y + piece.element->hull->size.y - 1;
}

void resolve_ships(std::uint64_t seed, ChunkPos target, const Sites& sites, const StructureFloor& floor, ShipSlices& slices) {
    if (slices.empty()) return;
    const auto weights = draw::weights(seed);
    std::ranges::sort(slices, {}, &ShipSlice::ordinal);
    auto tail = std::span(slices);
    std::size_t budget = 1u << 20;
    while (!tail.empty()) {
        const auto key = tail.front().ordinal;
        const auto end = std::ranges::find_if(tail, [key](const auto& entry) { return entry.ordinal != key; });
        auto group = tail.first(static_cast<std::size_t>(end - tail.begin()));
        tail = tail.subspan(group.size());
        if (group.front().piece.element->portal) {
            const auto center = [](const ShipSlice& slice) {
                return chunk_of(portal_center(slice.piece.box));
            };
            std::ranges::sort(group,{},center);
            while (!group.empty()) {
                const auto col = center(group.front());
                std::size_t n = 0;
                while (n < group.size() && center(group[n]) == col) ++n;
                order_slices(group.first(n));
                group = group.subspan(n);
            }
            continue;
        }
        order_slices(group);
        auto random = draw::stream(seed, weights, target.x, target.z, 4, key);
        RuinSurface surface;
        for (auto& selected : group) {
            if (selected.reference_only) continue;
            auto& piece = selected.piece;
            const auto& hull = *piece.element->hull;
            const auto cost = hull.cells.size() + static_cast<unsigned>(hull.size.x * hull.size.z);
            if (cost > budget) bad("excessive ship placement work");
            budget -= cost;
            if (piece.element->ruin) {
                // All three layers of a site have the same footprint.
                // No earlier site or neighbour can change their support.
                if (selected.section % 3 == 0) surface.clear();
                resolve_ruin(seed, target, floor, sites.terrain()->shape(), selected, surface, random);
                continue;
            }
            if (piece.element->igloo != IglooPart::none) {
                settle_igloo(piece, igloo_height(piece, sites));
            } else {
                const auto sink = piece.element->beached ? static_cast<int>(draw::draw(random, 3)) : 0;
                move_ship(piece, ship_height(piece, sites, floor) - sink);
            }
            const auto p = piece.origin;
            gameplay::LevelRandom paint(std::bit_cast<std::int64_t>(terrain_position_seed(p.x, p.y, p.z)));
            selected.palette = static_cast<unsigned>(paint.next_int(static_cast<int>(hull.palettes.size())));
            const auto& bounds = sites.terrain()->shape();
            // Container placement consumes a long for every clipped chest
            // before the data markers assign the actual table seeds.
            std::size_t count{};
            for (const auto& item : hull.cells) if (!item.loot.empty()) {
                const auto at = ship_cell(piece, item.offset);
                if (chunk_of(at) != target) continue;
                if (!bounds.contains_y(at.y) || !bounds.contains_y(at.y + 1))
                    bad("clipped template chest or marker");
                (void)draw::long_word(random);
                ++count;
            }
            selected.loot.reserve(count);
            for (std::size_t i = 0; i < count; ++i)
                selected.loot.push_back(std::bit_cast<std::int64_t>(draw::long_word(random)));
        }
    }
}
} // namespace circuit::server::jigsaw
