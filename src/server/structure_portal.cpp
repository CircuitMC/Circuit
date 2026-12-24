// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_portal.hpp"
#include "structure_json.hpp"
#include <algorithm>
#include <array>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using gameplay::LevelRandom;
using structure_json::bad;
using Mode = PortalPlacement;

const PortalSetup& choose(const PortalSettings& options, LevelRandom& random) {
    if (options.choices.size() == 1) return options.choices.front();
    auto f = random.next_float();
    for (const auto& setup : options.choices) {
        f -= setup.weight / options.weight;
        if (f < 0.f) return setup;
    }
    return options.choices.back();
}

// First choose the upper end of the search. All heights, including the
// two partly buried offsets, are relative to the highest occupied cell.
int start_height(const PortalDraw& pick, LevelRandom& random, int top, int bottom, int height) {
    const auto between = [&](int lo, int hi) {
        return hi <= lo ? hi : lo + random.next_int(hi - lo + 1);
    };
    switch (pick.setup->placement) {
        case Mode::buried: return top - height + between(2, 8);
        case Mode::mountain: return between(70, top - height);
        case Mode::underground: return between(bottom + 15, top - height);
        case Mode::nether:
            if (pick.pocket) return between(32, 100);
            return random.next_float() < .5f ? between(27, 29) : between(29, 100);
        default: return top;
    }
}

// Three corners have to agree on one Y. Taking the third highest surface
// alone would count the roof of a cave as support for a piece below it.
int support(const StructureFloor& floor, StructureProbe mode, const gameplay::StructureBox& box,
            int upper, int limit) {
    if (upper <= limit) return upper;
    std::array<BlockPos, 4> samples{box.low, box.high, BlockPos{box.low.x,0,box.high.z},
                                    BlockPos{box.high.x,0,box.low.z}};
    for (auto& pos : samples) pos.y = upper + 1;
    while (upper > limit) {
        std::array<int,4> row;
        for (std::size_t i = 0; i < row.size(); ++i) {
            auto& at = samples[i];
            if (at.y > upper) {
                at.y = upper;
                at.y = floor(at, mode).value_or(limit);
                if (at.y > upper) bad("invalid support height");
            }
            row[i] = at.y;
        }
        if (std::ranges::count(row,upper) >= 3) return upper;
        std::ranges::sort(row);
        upper = row[1];
    }
    return limit;
}
} // namespace

std::string_view portal_mode(PortalPlacement mode) {
    constexpr std::array<std::string_view, 6> names{"on_land_surface", "on_ocean_floor",
        "in_mountain", "underground", "partly_buried", "in_nether"};
    return names.at(static_cast<unsigned>(mode));
}

BlockPos portal_cell(const Piece& piece, BlockPos local) {
    const auto size = piece.element->portal->size;
    const int u = size.x / 2, v = size.z / 2;
    int x = (piece.portal.mirror ? -local.x : local.x) - u;
    int z = local.z - v;
    for (unsigned n = 0; n < static_cast<unsigned>(piece.rotation); ++n) {
        const auto tmp = x;
        x = -z;
        z = tmp;
    }
    return {piece.origin.x + u + x, piece.origin.y + local.y, piece.origin.z + v + z};
}

std::optional<Assembly> portal_marker(ChunkPos pos, const gameplay::StructureSet::Member& member,
    const Root& root, LevelRandom& random, const Sites& sites, const StructureFloor& floor) {
    const auto& options = *root.portal;
    const auto& setup = choose(options, random);
    const bool pocket = setup.pocket == 1.f || (setup.pocket > 0.f && random.next_float() < setup.pocket);
    const bool giant = random.next_float() < .05f;
    const auto& entry = root.pool->entries.at(giant ? 10 + random.next_int(3) : random.next_int(10));
    const auto turn = static_cast<TemplateRotation>(random.next_int(4));
    Piece piece{&entry, turn, chunk_origin(pos,0), {}, {}};
    piece.portal = {&setup, random.next_float() >= .5f, pocket, false};
    const auto size = entry.portal->size;
    const auto a = portal_cell(piece,{});
    const auto b = portal_cell(piece,{size.x-1,size.y-1,size.z-1});
    piece.box = {{std::min(a.x,b.x), 0, std::min(a.z,b.z)},
                 {std::max(a.x,b.x), 0, std::max(a.z,b.z)}};
    auto& [lo,hi] = piece.box;
    constexpr auto border = world_border / 16 * 16;
    if (lo.x < -border || lo.z < -border || hi.x >= border || hi.z >= border) return {};
    const int x = lo.x + (hi.x-lo.x+1)/2, z = lo.z + (hi.z-lo.z+1)/2;
    if (!sites.possible(member, x, z)) return {};
    const bool ocean = setup.placement == Mode::ocean;
    const auto shape = options.shape;
    const int top = ocean ? floor({x,0,z}, StructureProbe::ocean_floor).value_or(shape.min_y-1)
                          : sites.surface(x,z) - 1;
    const auto upper = start_height(piece.portal,random,top,shape.min_y,size.y);
    const auto y = support(floor, ocean ? StructureProbe::solid_below : StructureProbe::covered_below,
                           piece.box, upper, shape.min_y+15);
    if (!sites.terrain()->shape().contains_y(y) || !sites.terrain()->shape().contains_y(y+size.y-1)) return {};
    const auto biome = sites.biome(x >> 2, y >> 2, z >> 2);
    if (!member.allows(biome)) return {};
    lo.y = piece.origin.y = y;
    hi.y = y + size.y - 1;
    if (setup.freeze) {
        const auto* climate = sites.terrain()->weather(biome);
        if (!climate) bad("missing portal biome climate");
        piece.portal.cold = climate->cold(x,y,z,sites.terrain()->sea_level());
    }
    return Assembly{{piece}, piece.box, y};
}
} // namespace circuit::server::jigsaw
