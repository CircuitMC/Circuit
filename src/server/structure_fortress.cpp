// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_fortress.hpp"
#include "structure_json.hpp"
#include <circuit/gameplay/world_types.hpp>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using namespace structure_json;
using gameplay::StructureBox;
using gameplay::LevelRandom;
using gameplay::EntityKind;
using enum Gallery;

// Footprints use local coordinates. The entrance plane is measured
// above the bottom of the box, independently of its horizontal facing.
struct Module {
    const char* id;
    int width, height, length, floor;
    int weight, limit;
    bool repeat{};
};
constexpr Module rooms[]{
    {"nebs",   5,10,19,3,30,0,true},
    {"nebcr", 19,10,19,3,10,4},
    {"nerc",   7, 9, 7,0,10,4},
    {"nesr",   7,11, 7,0,10,3},
    {"nemt",   7, 8, 9,0, 5,2},
    {"nece",  13,14,13,3, 5,1},
    {"nesc",   5, 7, 5,0,25,0,true},
    {"nescsc", 5, 7, 5,0,15,5},
    {"nescrt", 5, 7, 5,0, 5,10},
    {"nesclt", 5, 7, 5,0, 5,10},
    {"neccs",  5,14,10,7,10,3,true},
    {"nectb",  9, 7, 9,0, 7,2},
    {"necsr", 13,14,13,3, 5,2},
    {"nebef",  5,10, 8,3, 0,0}
};
constexpr unsigned index(Gallery type) { return static_cast<unsigned>(type); }
static_assert(std::size(rooms)==index(Gallery::count));

bool intersects(const StructureBox& a, const StructureBox& b) {
    return a.low.x <= b.high.x && b.low.x <= a.high.x && a.low.z <= b.high.z &&
           b.low.z <= a.high.z && a.low.y <= b.high.y && b.low.y <= a.high.y;
}

struct Builder {
    LevelRandom& stream;
    const Pool& choices;
    std::size_t& work;
    int x, z;
    std::array<int,std::size(rooms)> used{};
    unsigned last{index(Gallery::count)};
    std::vector<Piece> parts{};
    std::vector<std::size_t> pending{};

    bool attach(unsigned kind, unsigned depth, unsigned face, BlockPos entry) {
        if (!work) bad("excessive fortress layout work");
        --work;
        const auto& spec = rooms[kind];
        const bool across = face & 1;
        const auto length = spec.length-1;
        const BlockPos low{entry.x - (across ? (face == 1 ? length : 0) : spec.width/2),
                           entry.y-spec.floor,
                           entry.z - (across ? spec.width/2 : (face == 2 ? length : 0))};
        const StructureBox box{low,{low.x+(across ? length : spec.width-1),low.y+spec.height-1,
                                    low.z+(across ? spec.width-1 : length)}};
        if (low.y <= 10 || std::ranges::any_of(parts,[&](const auto& p){return intersects(p.box,box);}))
            return false;
        FortressPart data{kind,depth};
        if (kind == index(broken)) data.erosion = stream.next_int();
        if (kind == index(left) || kind == index(right)) data.chest = stream.next_int(3) == 0;
        if (parts.size() >= 512) bad("oversized fortress");
        Piece piece{&choices.entries.at(kind),static_cast<TemplateRotation>(face),low,box,{}};
        piece.fortress = data;
        pending.push_back(parts.size());
        parts.push_back(std::move(piece));
        return true;
    }

    void branch(BlockPos entry, unsigned depth, unsigned face, bool indoor) {
        // The travel limit is checked at the low edge of the three-wide
        // doorway. A viable broken end outside the limit still draws a seed.
        if (std::abs(entry.x-x-1+static_cast<int>(face&1)) > 112 ||
            std::abs(entry.z-z-static_cast<int>(face&1)) > 112) {
            if (attach(index(broken),depth,face,entry)) {
                pending.pop_back();
                parts.pop_back();
            }
            return;
        }
        const unsigned first = indoor ? index(hall) : index(bridge);
        const unsigned end = indoor ? index(broken) : index(hall);
        const auto eligible = [&](unsigned i) { return !rooms[i].limit || used[i]<rooms[i].limit; };
        int total{};
        for (auto i=first; i<end; ++i) if (eligible(i)) total += rooms[i].weight;
        if (total>rooms[first].weight && depth<=30) {
            // A collision can fall through to the next fitting alternative.
            // A disallowed repetition instead starts a new weighted draw.
            for (unsigned round=0; round<5; ++round) {
                int pick=stream.next_int(total);
                for (auto i=first; i<end; ++i) {
                    if (!eligible(i)) continue;
                    pick-=rooms[i].weight;
                    if (pick>=0) continue;
                    if (last==i && !rooms[i].repeat) break;
                    if (attach(i,depth,face,entry)) {
                        ++used[i];
                        last=i;
                        return;
                    }
                }
            }
        }
        attach(index(broken),depth,face,entry);
    }

    void grow(const Piece& piece) {
        // Copy the parent before an insertion can relocate the vector.
        const auto [lo,hi]=piece.box;
        const auto facing=static_cast<unsigned>(piece.rotation);
        const auto depth=piece.fortress->depth+1;
        const auto mid_x=lo.x+(hi.x-lo.x)/2, mid_z=lo.z+(hi.z-lo.z)/2;
        const auto forward = [&](int height, bool inner) {
            const BlockPos port{facing==1 ? lo.x-1 : facing==3 ? hi.x+1 : mid_x,
                                lo.y+height,
                                facing==2 ? lo.z-1 : facing==0 ? hi.z+1 : mid_z};
            branch(port,depth,facing,inner);
        };
        const auto side = [&](bool positive, int height, bool inner, int shift=0) {
            if (facing&1) branch({mid_x+shift,lo.y+height,positive ? hi.z+1 : lo.z-1},
                                 depth,positive ? 0u : 2u,inner);
            else branch({positive ? hi.x+1 : lo.x-1,lo.y+height,mid_z+shift},
                        depth,positive ? 3u : 1u,inner);
        };
        const auto kind=static_cast<Gallery>(piece.fortress->kind);
        switch (kind) {
        case crossroads: case arches: case intersection: {
            const bool inner=kind==intersection;
            const int h=kind==crossroads ? 3 : 0;
            forward(h,inner);
            side(false,h,inner);
            side(true,h,inner);
            break;
        }
        case bridge: case entrance: forward(3,kind==entrance); break;
        case landing: side(true,6,false); break;
        case hall: case stairs: forward(0,true); break;
        case left: case right: side(kind==right,0,true); break;
        case garden: forward(3,true); forward(11,true); break;
        case balcony: {
            const int shift=facing==1 || facing==2 ? 2 : -2;
            for (bool positive : {false,true}) side(positive,0,stream.next_int(8)!=0,shift);
            break;
        }
        case broken: case throne: break;
        case Gallery::count: bad("unknown fortress gallery");
        }
    }

    std::optional<Assembly> finish(WorldShape shape) {
        const auto face=static_cast<unsigned>((stream.next_int(4)+2)%4);
        const auto& start=choices.entries.at(index(crossroads));
        Piece first{&start,static_cast<TemplateRotation>(face),{x,64,z},{{x,64,z},{x+18,73,z+18}},{}};
        first.fortress=FortressPart{index(crossroads),0};
        parts.push_back(first);
        grow(first);
        while (!pending.empty()) {
            const auto pick=stream.next_int(static_cast<std::int32_t>(pending.size()));
            const auto i=pending[pick];
            pending.erase(pending.begin()+pick);
            grow(parts[i]);
        }
        auto box=first.box;
        for (const auto& part : parts) {
            const auto& [a,b]=part.box;
            box.low={std::min(a.x,box.low.x),std::min(a.y,box.low.y),std::min(a.z,box.low.z)};
            box.high={std::max(b.x,box.high.x),std::max(b.y,box.high.y),std::max(b.z,box.high.z)};
        }
        const int room=22-(box.high.y-box.low.y);
        const int delta=48-box.low.y+(room>1 ? stream.next_int(room) : 0);
        box.low.y+=delta;
        box.high.y+=delta;
        if (!within_border(box.low) || !within_border(box.high) ||
            !shape.contains_y(box.low.y) || !shape.contains_y(box.high.y)) return {};
        for (auto& part : parts) {
            part.origin.y+=delta;
            part.box.low.y+=delta;
            part.box.high.y+=delta;
        }
        return Assembly{std::move(parts),box,64+delta};
    }
};
} // namespace

Root fortress_settings(const StructureRegistry::Definition& def, unsigned ordinal) {
    fields(def.body,{"type","step","biomes","spawn_overrides","terrain_adaptation"});
    if (def.step!="underground_decoration" || def.adaptation!="none") bad("invalid fortress step or adaptation");
    auto settings=std::make_shared<Fortress>();
    const auto& spawns=field(def.body,"spawn_overrides");
    fields(spawns,{"monster"});
    if (const auto* group=spawns.find("monster")) {
        fields(*group,{"bounding_box","spawns"});
        const auto& list=field(*group,"spawns");
        if (text(field(*group,"bounding_box"))!="piece" || list.kind()!=Kind::array ||
            list.items().size()>64) bad("invalid fortress spawn rules");
        auto& pool=settings->monsters.emplace();
        for (const auto& item : list.items()) {
            fields(item,{"type","minCount","maxCount","weight"});
            const auto name=id(text(field(item,"type")));
            std::optional<EntityKind> type;
            for (auto candidate : {EntityKind::blaze,EntityKind::zombified_piglin,EntityKind::wither_skeleton,
                                  EntityKind::skeleton,EntityKind::magma_cube})
                if (gameplay::entity_kind_name(candidate)==name) type=candidate;
            if (!type) bad("unsupported fortress spawn");
            const auto weight=integer(field(item,"weight"),1,65535);
            const auto low=integer(field(item,"minCount"),1,64);
            const auto high=integer(field(item,"maxCount"),low,64);
            pool.total+=weight;
            pool.groups.push_back({name,type,weight,low,high});
        }
    }
    auto pool=std::make_shared<Pool>();
    for (const auto& room : rooms) pool->entries.push_back({std::string("minecraft:")+room.id,{},1});
    pool->total=static_cast<int>(std::size(rooms));
    Root root{};
    root.pool=std::move(pool);
    root.depth=1;
    root.order=ordinal;
    root.fortress=std::move(settings);
    return root;
}

std::optional<Assembly> fortress_layout(const Root& root, ChunkPos pos, LevelRandom& random,
    const gameplay::StructureSet::Member& member, const Sites& sites, std::size_t& budget) {
    if (!budget) bad("excessive fortress survey");
    --budget;
    const auto base=chunk_origin(pos);
    if (!member.allows(sites.biome((base.x+8)>>2,64>>2,(base.z+8)>>2))) return {};
    return Builder{random,*root.pool,budget,base.x+2,base.z+2}.finish(sites.terrain()->shape());
}

BlockPos fortress_point(const Piece& piece, int x, int y, int z) {
    const auto& [a,b]=piece.box;
    switch (static_cast<unsigned>(piece.rotation)) {
    case 0: return {a.x+x,a.y+y,a.z+z};
    case 1: return {b.x-z,a.y+y,a.z+x};
    case 2: return {a.x+x,a.y+y,b.z-z};
    case 3: return {a.x+z,a.y+y,a.z+x};
    default: bad("invalid fortress bearing");
    }
}

std::optional<BlockPos> fortress_device(const Piece& piece) {
    // A spider passage reserves one owner at the first support. The
    // decoration stream may offset the cage within that same column.
    if (piece.mine && piece.mine->cobweb) return fortress_point(piece,1,0,2);
    if (piece.stronghold) {
        if (piece.stronghold->room == Passage::gateway) return fortress_point(piece,5,3,6);
        if (piece.stronghold->room == Passage::cache) return fortress_point(piece,3,2,3);
        return {};
    }
    if (!piece.fortress) return {};
    const auto type=static_cast<Gallery>(piece.fortress->kind);
    if (type==Gallery::throne) return fortress_point(piece,3,5,5);
    if (piece.fortress->chest) return fortress_point(piece,type==Gallery::left ? 3 : 1,2,3);
    return {};
}
} // namespace circuit::server::jigsaw
