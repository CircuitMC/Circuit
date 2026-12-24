// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_monument.hpp"
#include "structure_json.hpp"
#include <circuit/gameplay/world_types.hpp>
#include <bit>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using namespace structure_json;
using gameplay::LevelRandom;

// Test removal of a corridor by expanding the reachable set from one
// end. Only an alternate route to the other endpoint is needed.
struct Maze {
    static constexpr int stride[]{-25,25,5,-5,-1,1};
    std::array<std::uint64_t,64> links{};
    static std::uint64_t bit(int n) { return std::uint64_t{1}<<n; }

    bool alternate(int from,int to) const {
        auto pending=bit(from),seen=pending;
        while (pending) {
            const auto node=std::countr_zero(pending);
            pending &= pending-1;
            const auto add=links[node] & ~seen;
            if (add & bit(to)) return true;
            pending |= add;
            seen |= add;
        }
        return false;
    }

    void carve(Reef& reef,LevelRandom& stream) {
        auto& route=reef.order;
        std::uint64_t all{};
        int count{};
        for (int level=0;level<3;++level) {
            const int low=level==2 ? 1 : 0;
            for (int row=0;row<4-2*low;++row) for (int col=low;col<5-low;++col) {
                const int cell=level*25+row*5+col;
                all |= bit(cell);
                route[count++]=cell;
            }
        }
        for (int a : route) {
            for (int d=0;d<6;++d) {
                const int b=a+stride[d];
                if (b<0 || b>=64 || !(all & bit(b)) || (d==4 && a%5==0) || (d==5 && a%5==4)) continue;
                links[a] |= bit(b);
                reef.rooms[a].exits |= 1u<<d;
            }
        }
        // Exterior passages are not edges within the room graph.
        for (int a : {25,29}) reef.rooms[a].exits |= 1u<<3;
        reef.rooms[52].exits |= 1u<<1;
        while (count>1) {
            const int b=stream.next_int(count);
            std::swap(route[b],route[--count]);
        }
        for (int a : route) {
            int removed{};
            for (int tries=0;tries<5 && removed<2;++tries) {
                const int d=stream.next_int(6),b=a+stride[d];
                if (b<0 || b>=64 || !(links[a]&bit(b))) continue;
                links[a] ^= bit(b);
                links[b] ^= bit(a);
                if (alternate(a,b)) {
                    reef.rooms[a].exits ^= 1u<<d;
                    reef.rooms[b].exits ^= 1u<<(d^1);
                    ++removed;
                } else {
                    links[a] |= bit(b);
                    links[b] |= bit(a);
                }
            }
        }
    }

    void furnish(Reef& reef,LevelRandom& stream) const {
        const auto assign=[&](int a,int group,Reef::Style style) {
            reef.rooms[a].group=static_cast<std::uint8_t>(group+1);
            reef.rooms[a].style=style;
        };
        assign(2,2,Reef::entrance);
        for (int i : {0,1,5,6,25,26,30,31}) assign(reef.treasure+i,reef.treasure,Reef::vault);
        const auto free=[&](int cell,int offset) {
            int b=cell+offset;
            return b<64 && (links[cell] & bit(b)) && !reef.rooms[b].group;
        };
        for (int a : reef.order) {
            if (reef.rooms[a].group) continue;
            const bool up=free(a,25);
            int pair{};
            if (up && free(a,1) && free(a+1,25)) pair=1;
            else if (up && free(a,5) && free(a+5,25)) pair=5;
            if (pair) {
                for (int offset : {0,pair,25,25+pair}) assign(a+offset,a,Reef::gallery);
                continue;
            }
            for (int offset : {5,1,25}) if (free(a,offset)) {
                assign(a,a,Reef::gallery);
                assign(a+offset,a,Reef::gallery);
                break;
            }
            if (!reef.rooms[a].group) {
                const bool ceiling=(reef.rooms[a].exits & ~1u)==0;
                assign(a,a,ceiling ? Reef::sponge : static_cast<Reef::Style>(stream.next_int(3)));
            }
        }
        reef.high_left=(stream.next_int()&1)!=0;
    }
};
} // namespace

Root monument_settings(const StructureRegistry::Definition& def,unsigned order,const data::DataPacks& packs,
                       std::string_view flat_biome) {
    fields(def.body,{"type","step","biomes","spawn_overrides","terrain_adaptation"});
    if (def.step!="surface_structures" || def.adaptation!="none") bad("invalid monument placement");
    auto config=std::make_shared<Monument>();
    if (const auto* values=packs.tag("worldgen/biome","minecraft:required_ocean_monument_surrounding")) {
        if (values->size()>4096) bad("excessive monument biome tag");
        config->surrounding=*values;
        std::ranges::sort(config->surrounding);
        config->flat_allowed=std::ranges::binary_search(config->surrounding,flat_biome);
    }
    using Category=Monument::Category;
    const auto& overrides=field(def.body,"spawn_overrides");
    fields(overrides,{"monster","axolotls","underground_water_creature"});
    for (auto [name,category] : {std::pair{"monster",Category::monster}, {"axolotls",Category::axolotls},
                                {"underground_water_creature",Category::underground}}) {
        const auto* spec=overrides.find(name);
        if (!spec) continue;
        fields(*spec,{"spawns","bounding_box"});
        const auto& entries=field(*spec,"spawns");
        if (text(field(*spec,"bounding_box"))!="full" || entries.kind()!=Kind::array || entries.items().size()>64)
            bad("invalid monument population");
        auto& pool=config->spawns[category];
        for (const auto& group : entries.items()) {
            fields(group,{"type","weight","minCount","maxCount"});
            const auto mob=id(text(field(group,"type")));
            if (category!=Category::monster || mob!="minecraft:guardian") bad("unknown monument population");
            const int weight=integer(field(group,"weight"),1,65535);
            const int minimum=integer(field(group,"minCount"),1,64);
            const int maximum=integer(field(group,"maxCount"),minimum,64);
            pool.groups.push_back({mob,gameplay::EntityKind::guardian,weight,minimum,maximum});
            pool.total+=weight;
        }
    }
    auto pool=std::make_shared<Pool>();
    pool->entries.push_back({"minecraft:omb",{},1});
    pool->total=1;
    Root root{};
    root.pool=std::move(pool);
    root.order=order;
    root.depth=1;
    root.monument=std::move(config);
    return root;
}

std::optional<Assembly> monument_layout(const Root& root,ChunkPos pos,LevelRandom& stream,
    const gameplay::StructureSet::Member& member,const Sites* sites,WorldShape shape,std::size_t& budget) {
    const auto& config=*root.monument;
    const auto corner=chunk_origin(pos,39);
    const BlockPos a{corner.x-29,39,corner.z-29},b{corner.x+28,61,corner.z+28};
    if (!within_border(a) || !within_border(b) || !shape.contains_y(a.y) || !shape.contains_y(b.y)) return {};
    const int sea=sites ? sites->terrain()->sea_level() : shape.min_y;
    if (sites) {
        const int x=corner.x+9,z=corner.z+9;
        if (!within_border(BlockPos{x+29,sea,z+29}) || config.surrounding.empty()) return {};
        if (!sites->possible(member,corner.x+8,corner.z+8)) return {};
        if (budget<4096) bad("excessive monument survey");
        budget-=4096;
        for (int i=(x-29)>>2;i<=(x+29)>>2;++i) for (int j=(z-29)>>2;j<=(z+29)>>2;++j)
            for (int y=(sea-29)>>2;y<=(sea+29)>>2;++y)
                if (!std::ranges::binary_search(config.surrounding,sites->biome(i,y,j))) return {};
        if (!member.allows(sites->biome((corner.x+8)>>2,(sites->surface(corner.x+8,corner.z+8)-1)>>2,
                                       (corner.z+8)>>2))) return {};
    } else if (!config.flat_allowed) return {};
    auto reef=std::make_shared<Reef>();
    reef->sea=sea;
    const auto bearing=static_cast<TemplateRotation>((stream.next_int(4)+2)&3);
    reef->treasure=10+stream.next_int(4);
    Maze maze;
    maze.carve(*reef,stream);
    maze.furnish(*reef,stream);
    const gameplay::StructureBox bounds{a,b};
    Piece piece{&root.pool->entries.front(),bearing,a,bounds,{}};
    piece.reef=std::move(reef);
    return Assembly{{piece},bounds,39};
}
} // namespace circuit::server::jigsaw
