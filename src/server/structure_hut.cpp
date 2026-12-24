// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_hut.hpp"
#include "structure_json.hpp"
#include <circuit/gameplay/decoration_random.hpp>
#include <circuit/gameplay/hut_resident.hpp>
#include <algorithm>
#include <bit>

namespace circuit::server::jigsaw {
using namespace contracts;
using structure_json::bad;

std::optional<Assembly> hut_marker(ChunkPos pos, const gameplay::StructureSet::Member& member,
    const Root& root, gameplay::LevelRandom& random, const Sites& sites) {
    constexpr int marker = 64;
    const auto origin = chunk_origin(pos, marker);
    if (!std::ranges::all_of(sites.palette(), [&](const auto& name) { return member.allows(name); })) {
        const int x = origin.x + 8, z = origin.z + 8;
        if (!sites.possible(member, x, z)) return {};
        if (!member.allows(sites.biome(x >> 2, (sites.surface(x,z) - 1) >> 2, z >> 2))) return {};
    }
    const auto facing = (static_cast<unsigned>(random.next_int(4)) + 2) & 3;
    const bool along_x = facing & 1;
    gameplay::StructureBox box{origin, {origin.x + (along_x ? 8 : 6), marker + 6, origin.z + (along_x ? 6 : 8)}};
    if (!within_border(box.low) || !within_border(box.high)) return {};
    const auto& choice = root.pool->entries.front();
    Piece piece{&choice, static_cast<TemplateRotation>(facing), origin, box, {}};
    return Assembly{{piece}, box, marker};
}

void settle_hut(Piece& hut, const Sites& sites) {
    // HPos averages the first air block over the rotated footprint. The
    // survey precedes decorations, so prior column loads cannot alter it.
    int total{}, count{};
    for (int z = hut.box.low.z; z <= hut.box.high.z; ++z)
        for (int x = hut.box.low.x; x <= hut.box.high.x; ++x) {
            total += sites.surface(x,z);
            ++count;
        }
    if (count != 63) bad("invalid swamp hut footprint");
    // A pack can raise the ground to the top of the world. The hut then
    // stands as high as it fits.
    const auto shape = sites.terrain()->shape();
    if (shape.height < 7) bad("swamp hut outside build height");
    const int y = std::clamp(total / count, shape.min_y, shape.min_y + shape.height - 7);
    hut.origin.y = hut.box.low.y = y;
    hut.box.high.y = y + 6;
    hut.occupied = true;
}

void place_hut(const Piece& hut, gameplay::StructureBirth& result, std::size_t& cells) {
    const auto& tiles = hut.element->hut->tiles.at(static_cast<unsigned>(hut.rotation));
    if (!hut.occupied || tiles.size() > cells) bad("invalid swamp hut placement budget");
    cells -= tiles.size();
    for (const auto& [offset, value] : tiles) {
        const BlockPos pos{hut.origin.x + offset.x, hut.origin.y + offset.y, hut.origin.z + offset.z};
        if (!hut.box.contains(pos)) bad("swamp hut cell outside piece");
        const auto [it, inserted] = result.writes.emplace(pos, value);
        if (!inserted && it->second != value) bad("conflicting swamp hut cell");
    }
}

void add_residents(const VersionBundle& version, std::uint64_t seed, const Piece& hut, unsigned ordinal,
                   std::int64_t day, std::vector<gameplay::Entity>& out) {
    using gameplay::EntityKind;
    constexpr int x[]{2,3,2,5}, z[]{5,2,3,2};
    const auto o = static_cast<unsigned>(hut.rotation);
    if (!hut.occupied || o >= 4) bad("unplaced hut residents");
    const Vec3 feet{hut.origin.x + x[o] + .5, hut.origin.y + 2., hut.origin.z + z[o] + .5};
    const auto pos = chunk_of(hut.origin);
    namespace draw = gameplay::decoration;
    auto stream = draw::stream(seed, draw::weights(seed), pos.x, pos.z, 4, ordinal);
    gameplay::LevelRandom random(std::bit_cast<std::int64_t>(draw::long_word(stream)));
    for (const auto kind : {EntityKind::witch, EntityKind::cat})
        out.push_back(gameplay::hut_resident(kind, feet, random, version, hut.element->hut->black_cats, day));
}
} // namespace circuit::server::jigsaw
