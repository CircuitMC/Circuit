// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_temple.hpp"
#include "structure_json.hpp"
#include <circuit/gameplay/decoration_random.hpp>
#include <algorithm>

namespace circuit::server::jigsaw {
using namespace contracts;

Root temple_settings(const StructureRegistry::Definition& definition, unsigned order, int surface) {
    using namespace structure_json;
    fields(definition.body,{"type","biomes","step","spawn_overrides","terrain_adaptation"});
    const bool desert = definition.type == "minecraft:desert_pyramid";
    if ((!desert && definition.type!="minecraft:jungle_temple") || definition.step!="surface_structures" ||
        definition.adaptation!="none" || !field(definition.body,"spawn_overrides").members().empty())
        bad("unsupported temple definition");
    auto pool = std::make_shared<Pool>();
    pool->entries.push_back({desert ? "minecraft:tedp" : "minecraft:tejp",{},1});
    pool->total = 1;
    Root result{};
    result.pool = std::move(pool);
    result.depth = 1;
    result.height = surface;
    result.order = order;
    result.temple = desert ? Temple::desert : Temple::jungle;
    return result;
}

std::optional<Assembly> temple_marker(const Root& root, ChunkPos pos, gameplay::LevelRandom& random,
    const gameplay::StructureSet::Member& member, const Sites* sites, WorldShape shape, std::uint64_t seed) {
    const bool desert = root.temple==Temple::desert;
    const auto bearing = (static_cast<unsigned>(random.next_int(4))+2)&3;
    const auto a = chunk_origin(pos,64);
    const int width = desert ? 21 : bearing&1 ? 15 : 12;
    const int depth = desert ? 21 : bearing&1 ? 12 : 15;
    const int height = desert ? 15 : 10;
    const BlockPos b{a.x+width-1,a.y+height-1,a.z+depth-1};
    if (!within_border(a) || !within_border(b)) return {};
    int surface = root.height;
    if (sites) {
        const auto x = a.x+8, z = a.z+8;
        if (!sites->possible(member,x,z)) return {};
        if (!member.allows(sites->biome(x>>2,(sites->surface(x,z)-1)>>2,z>>2))) return {};
        const int sea = sites->terrain()->sea_level();
        for (int dx : {0,desert ? 20 : 11})
            for (int dz : {0,desert ? 20 : 14})
                if (sites->surface(a.x+dx,a.z+dz)<=sea) return {};
        int count{}, total{};
        surface = sites->surface(a.x,a.z);
        for (int i=a.x; i<=b.x; ++i) for (int j=a.z; j<=b.z; ++j) {
            const auto h = sites->surface(i,j);
            surface = std::min(surface,h);
            total += h;
            ++count;
        }
        if (!desert) surface = total/count;
    }
    // Every slice sees the same floor. Use the start column's first
    // decoration draw even if a neighbouring slice is requested first.
    auto cursor = gameplay::decoration::stream(seed,gameplay::decoration::weights(seed),pos.x,pos.z,4,root.order);
    const int base = surface - (desert ? static_cast<int>(gameplay::decoration::draw(cursor,3)) : 0);
    if (!shape.contains_y(base) || !shape.contains_y(base+height-1)) return {};
    const gameplay::StructureBox marker{a,b};
    Piece piece{&root.pool->entries.front(),static_cast<TemplateRotation>(bearing),a,marker,{}};
    piece.temple = TemplePart{root.temple,surface,base,shape.min_y,root.order};
    return Assembly{{piece},marker,64};
}

void settle_temple(Piece& piece) {
    const auto delta = piece.temple->base-piece.box.low.y;
    piece.box.low.y += delta;
    piece.box.high.y += delta;
    piece.origin = piece.box.low;
    piece.occupied = true;
}
} // namespace circuit::server::jigsaw
