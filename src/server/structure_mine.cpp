// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_mine.hpp"
#include "structure_json.hpp"
#include <algorithm>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using namespace structure_json;
using gameplay::StructureBox;
using gameplay::LevelRandom;
using enum Excavation;

// Mine connectors use the low end of a three-cell opening. The network
// grows depth first, so deferred side galleries draw only after every
// descendant of the main gallery has chosen its own exits.
struct Survey {
    const Root& root;
    LevelRandom& stream;
    std::size_t& budget;
    BlockPos pivot;
    std::vector<Piece> parts{};

    void record(MinePart meta, unsigned bearing, StructureBox box) {
        if (parts.size() >= gameplay::ColumnStructures::max_pieces) bad("too many mine pieces");
        meta.mesa = root.mesa;
        const auto& name = root.pool->entries.at(static_cast<unsigned>(meta.kind));
        Piece piece{&name,static_cast<TemplateRotation>(bearing),box.low,box,{}};
        piece.mine = std::move(meta);
        parts.push_back(std::move(piece));
    }

    bool blocked(const StructureBox& extent) {
        if (!budget) bad("excessive mine layout work");
        --budget;
        const auto& [lo,hi] = extent;
        for (const auto& p : parts) {
            const auto& [a,b] = p.box;
            if (lo.x<=b.x && hi.x>=a.x && lo.z<=b.z && hi.z>=a.z && lo.y<=b.y && hi.y>=a.y)
                return true;
        }
        return false;
    }

    std::optional<StructureBox> tunnel(BlockPos start, unsigned bearing, unsigned depth) {
        if (depth>9 || std::abs(start.x-pivot.x)>80 || std::abs(start.z-pivot.z)>80) return {};
        const auto extent = [&](int length,int side=0,int height=3,int steps=0) {
            const bool across = bearing&1;
            const int span = length-1;
            BlockPos a{start.x-(across ? (bearing==1 ? span : 0) : side),start.y-steps,
                       start.z-(across ? side : (bearing==2 ? span : 0))};
            return StructureBox{a,{a.x+(across ? span : 2+2*side),start.y+height-1,
                                   a.z+(across ? 2+2*side : span)}};
        };
        MinePart meta{};
        meta.depth = depth;
        const int type = stream.next_int(100);
        StructureBox box{};
        if (type >= 80) {
            meta.kind = crossing;
            meta.raised = stream.next_int(4)==0;
            box = extent(5,1,meta.raised ? 7 : 3);
            if (blocked(box)) return {};
        } else if (type >= 70) {
            meta.kind = stairs;
            box = extent(9,0,3,5);
            if (blocked(box)) return {};
        } else {
            meta.kind = passage;
            int count = 2+stream.next_int(3);
            for (; count; --count) {
                box = extent(count*5);
                if (!blocked(box)) break;
            }
            if (!count) return {};
            meta.sections = static_cast<unsigned>(count);
            meta.rail = stream.next_int(3)==0;
            meta.cobweb = !meta.rail && stream.next_int(23)==0;
        }
        record(meta,bearing,box);
        const auto& [a,b] = box;
        const auto exit = [&](unsigned face,int y,int shift) {
            BlockPos p{};
            switch (face) {
            case 0: p={a.x+shift,y,b.z+1}; break;
            case 1: p={a.x-1,y,a.z+shift}; break;
            case 2: p={a.x+shift,y,a.z-1}; break;
            default:p={b.x+1,y,a.z+shift}; break;
            }
            tunnel(p,face,depth+1);
        };
        if (meta.kind == stairs) {
            exit(bearing,a.y,0);
        } else if (meta.kind == crossing) {
            for (unsigned face : {2u,0u,1u,3u}) if (face != (bearing^2u)) exit(face,a.y,1);
            if (meta.raised)
                for (unsigned face : {2u,1u,3u,0u}) if (stream.next_int(2)) exit(face,a.y+4,1);
        } else {
            const int turn = stream.next_int(4);
            const int y = a.y+stream.next_int(3)-1;
            if (turn<2) exit(bearing,y,0);
            else if (bearing&1) exit(turn==2 ? 2 : 0,y,bearing==1 ? 0 : b.x-a.x-3);
            else exit(turn==2 ? 1 : 3,y,bearing==2 ? 0 : b.z-a.z-3);
            if (depth < 8) {
                const bool across = bearing&1;
                const int last = across ? b.x : b.z;
                for (int n=(across ? a.x : a.z)+3; n<last-2; n+=5) {
                    const auto junction = stream.next_int(5);
                    if (junction>1) continue;
                    if (across) tunnel({n,a.y,junction ? b.z+1 : a.z-1},junction ? 0 : 2,depth+2);
                    else tunnel({junction ? b.x+1 : a.x-1,a.y,n},junction ? 3 : 1,depth+2);
                }
            }
        }
        return box;
    }

    std::optional<Assembly> build(const Sites* sites, WorldShape shape) {
        // A double draw precedes the central room in both profiles.
        (void)stream.next_double();
        const int w = 8+stream.next_int(6);
        const int h = 5+stream.next_int(6);
        const int d = 8+stream.next_int(6);
        StructureBox hub{pivot,{pivot.x+w-1,pivot.y+h-1,pivot.z+d-1}};
        const auto& [a,b] = hub;
        record(MinePart{chamber},0,hub);
        std::vector<StructureBox> openings;
        for (unsigned face : {2u,0u,1u,3u}) {
            const int n = (face&1) ? d : w;
            for (int offset=0; offset<n; offset+=4) {
                offset += stream.next_int(n);
                if (offset+3>n) break;
                const int y = pivot.y+1+stream.next_int(h-4);
                BlockPos p{};
                switch (face) {
                case 0: p={a.x+offset,y,b.z+1}; break;
                case 1: p={a.x-1,y,a.z+offset}; break;
                case 2: p={a.x+offset,y,a.z-1}; break;
                default:p={b.x+1,y,a.z+offset}; break;
                }
                auto passageway = tunnel(p,face,1);
                if (!passageway) continue;
                auto& [lo,hi] = *passageway;
                if (face&1) {
                    lo.x = face==1 ? a.x : b.x-1;
                    hi.x = lo.x+1;
                } else {
                    lo.z = face==2 ? a.z : b.z-1;
                    hi.z = lo.z+1;
                }
                openings.push_back(*passageway);
            }
        }
        auto limits = hub;
        for (const auto& part : parts) {
            const auto& [lo,hi] = part.box;
            limits.low = {std::min(limits.low.x,lo.x),std::min(limits.low.y,lo.y),std::min(limits.low.z,lo.z)};
            limits.high = {std::max(limits.high.x,hi.x),std::max(limits.high.y,hi.y),std::max(limits.high.z,hi.z)};
        }
        if (!within_border(limits.low) || !within_border(limits.high)) return {};
        const auto center = [](int x,int y) { return x+(y-x+1)/2; };
        const int sea = sites ? sites->terrain()->sea_level() : shape.min_y;
        int dy{};
        if (root.mesa) {
            const int x = center(limits.low.x,limits.high.x), z = center(limits.low.z,limits.high.z);
            const int top = sites ? sites->surface(x,z) : root.height;
            const int y = top <= sea ? sea : sea+stream.next_int(top-sea+1);
            dy = y-center(limits.low.y,limits.high.y);
        } else {
            const int floor = sites ? shape.min_y+2 : 2;
            const int slack = sea-10-floor-(limits.high.y-limits.low.y);
            dy = floor-limits.low.y+(slack>0 ? stream.next_int(slack) : 0);
        }
        const auto shift = [dy](StructureBox& box) { box.low.y+=dy; box.high.y+=dy; };
        shift(limits);
        if (!shape.contains_y(limits.low.y) || !shape.contains_y(limits.high.y)) return {};
        for (auto& part : parts) {
            shift(part.box);
            part.origin = part.box.low;
        }
        for (auto& gap : openings) shift(gap);
        parts.front().mine->entrances = std::make_shared<const std::vector<StructureBox>>(std::move(openings));
        return Assembly{std::move(parts),limits,pivot.y+dy};
    }
};
} // namespace

Root mine_settings(const StructureRegistry::Definition& def,unsigned ordinal) {
    fields(def.body,{"type","step","biomes","spawn_overrides","terrain_adaptation","mineshaft_type"});
    const auto variant = text(field(def.body,"mineshaft_type"));
    if (def.step!="underground_structures" || def.adaptation!="none" ||
        (variant!="normal" && variant!="mesa") || !field(def.body,"spawn_overrides").members().empty())
        bad("unsupported mineshaft settings");
    auto pool = std::make_shared<Pool>();
    for (const auto* name : {"msroom","mscorridor","mscrossing","msstairs"})
        pool->entries.push_back({std::string("minecraft:")+name,{},1});
    pool->total = 4;
    Root result{};
    result.pool = std::move(pool);
    result.depth = 1;
    result.mine = true;
    result.mesa = variant == "mesa";
    result.order = ordinal;
    return result;
}

std::optional<Assembly> mine_layout(const Root& root, ChunkPos pos, LevelRandom& random,
    const gameplay::StructureSet::Member& member, const Sites* sites, WorldShape shape, std::size_t& budget) {
    if (!budget) bad("excessive mine survey");
    --budget;
    const auto origin = chunk_origin(pos);
    const int x = origin.x+2, z = origin.z+2;
    auto plan = Survey{root,random,budget,{x,50,z}}.build(sites,shape);
    if (!plan || !sites) return plan;
    const int y = plan->ground;
    if (!member.allows(sites->biome((origin.x+8)>>2,y>>2,(origin.z+8)>>2))) return {};
    return plan;
}
} // namespace circuit::server::jigsaw
