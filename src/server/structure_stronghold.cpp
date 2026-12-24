// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_stronghold.hpp"
#include "structure_json.hpp"
#include <algorithm>
#include <array>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using namespace structure_json;
using gameplay::StructureBox;
using gameplay::LevelRandom;
using enum Passage;

// Measured on generated structure starts. The connector is the centre
// of a three-block doorway, one cell above the walkable floor.
struct Room {
    const char* name;
    int width, height, length, across, rise, tickets, limit;
    unsigned first{};
};
constexpr Room types[]{
    {"shs",     5,  5,  7, 2, 1, 40, 0},
    {"shph",    9,  5, 11, 2, 1,  5, 5},
    {"shlt",    5,  5,  5, 2, 1, 20, 0},
    {"shrt",    5,  5,  5, 2, 1, 20, 0},
    {"shrc",   11,  7, 11, 5, 1, 10, 6},
    {"shssd",   5, 11,  8, 2, 7,  5, 5},
    {"shsd",    5, 11,  5, 2, 7,  5, 5},
    {"sh5c",   10,  9, 11, 5, 3,  5, 4},
    {"shcc",    5,  5,  7, 2, 1,  5, 4},
    {"shli",   14, 11, 15, 5, 1, 10, 2, 5},
    {"shpr",   11,  8, 16, 5, 1, 20, 1, 6},
    {"shfc",    5,  5,  4, 2, 1,  0, 0},
    {"shstart", 5, 11,  5, 2, 0,  0, 0}
};
constexpr auto slot(Passage id) { return static_cast<unsigned>(id); }
static_assert(std::size(types) == slot(Passage::count));

bool overlaps(const StructureBox& a, const StructureBox& b) {
    return a.low.x <= b.high.x && b.low.x <= a.high.x && a.low.z <= b.high.z &&
           b.low.z <= a.high.z && a.low.y <= b.high.y && b.low.y <= a.high.y;
}

struct PassagePlan {
    const Pool& names;
    LevelRandom stream;
    std::size_t& budget;
    BlockPos anchor;
    std::array<int,slot(link)> counts{};
    Passage last{Passage::count};
    std::vector<Piece> pieces{};
    std::vector<unsigned> frontier{};

    void charge() {
        if (!budget) bad("excessive stronghold survey");
        --budget;
    }

    const StructureBox* hit(const StructureBox& box) const {
        for (const auto& p : pieces) if (overlaps(box,p.box)) return &p.box;
        return nullptr;
    }

    void attach(Passage kind, unsigned depth, unsigned face, StructureBox box) {
        if (pieces.size() >= gameplay::ColumnStructures::max_pieces) bad("excessive stronghold length");
        StrongPart data{kind,depth};
        if (kind != link && kind != entrance && kind != gateway) {
            const auto roll = stream.next_int(5);
            data.door = roll < 2 ? 0u : static_cast<unsigned>(roll-1);
        }
        if (kind == hall) {
            if (stream.next_int(2) == 0) data.detail |= 1;
            if (stream.next_int(2) == 0) data.detail |= 2;
        } else if (kind == fork) {
            for (unsigned mask : {1u,2u,4u}) if (stream.next_int(2)) data.detail |= mask;
            if (stream.next_int(3)) data.detail |= 8;
        } else if (kind == court) {
            data.detail = static_cast<unsigned>(stream.next_int(5));
        } else if (kind == link) {
            data.detail = static_cast<unsigned>(1 + ((face&1) ? box.high.x-box.low.x : box.high.z-box.low.z));
        } else if (kind == library) {
            data.detail = box.high.y-box.low.y == 10;
        }
        if (depth) frontier.push_back(static_cast<unsigned>(pieces.size()));
        Piece part{&names.entries.at(slot(kind)),static_cast<TemplateRotation>(face),box.low,box,{}};
        part.stronghold = data;
        part.ground_level_delta = 0;
        pieces.push_back(std::move(part));
    }

    void extend(unsigned depth, unsigned face, BlockPos entry) {
        const bool across = face&1;
        if (depth > 51 || std::abs(entry.x-(across ? 0 : 1)-anchor.x) > 112 ||
            std::abs(entry.z-(across ? 1 : 0)-anchor.z) > 112) return;
        const auto room = [&](Passage type, int length = 0) {
            const auto& r = types[slot(type)];
            const int d = (length ? length : r.length)-1;
            BlockPos lo{entry.x-(across ? (face==1 ? d : 0) : r.across),entry.y-r.rise,
                        entry.z-(across ? r.across : (face==2 ? d : 0))};
            return StructureBox{lo,{lo.x+(across ? d : r.width-1),lo.y+r.height-1,lo.z+(across ? r.width-1 : d)}};
        };
        // The stairwell always opens onto a junction. This one is not
        // charged to the ordinary room quota.
        if (depth == 1) return attach(fork,depth,face,room(fork));
        bool quota = false;
        std::array<int,slot(link)> ends{};
        int total{};
        for (unsigned i=0; i<ends.size(); ++i) {
            const auto& spec = types[i];
            if (!spec.limit || counts[i] < spec.limit) {
                total += spec.tickets;
                quota |= spec.limit != 0;
            }
            ends[i] = total;
        }
        if (!quota) return;
        for (unsigned round=0; round<5; ++round) {
            const auto draw = stream.next_int(total);
            for (unsigned i=0; i<ends.size(); ++i) {
                if (ends[i] <= draw || (i && ends[i-1] == ends[i])) continue;
                const auto kind = static_cast<Passage>(i);
                if (kind == last || depth < types[i].first) break;
                charge();
                auto box = room(kind);
                if (box.low.y <= 10) continue;
                // A collision offers the same opening to the next room.
                // This differs from an ineligible draw, which rolls again.
                if (hit(box)) {
                    if (kind != library) continue;
                    box.high.y -= 5;
                    if (hit(box)) continue;
                }
                ++counts[i];
                last = kind;
                return attach(kind,depth,face,box);
            }
        }
        // Short passages can join a room exactly at its existing wall.
        const auto* wall = hit(room(link));
        if (wall && wall->low.y == entry.y-1)
            for (int n : {2,1}) if (!overlaps(*wall,room(link,n)))
                return attach(link,depth,face,room(link,n+1));
    }

    void expand(unsigned index) {
        // Copy connection data before adding any child. Insertion can
        // reallocate pieces and the frontier can contain dead ends.
        const auto [a,b] = pieces[index].box;
        const auto [kind,parent,door,options] = *pieces[index].stronghold;
        const auto facing = static_cast<unsigned>(pieces[index].rotation);
        const auto front = [&](int x) {
            switch (facing) {
            case 0: return extend(parent+1,0,{a.x+x,a.y+1,b.z+1});
            case 1: return extend(parent+1,1,{a.x-1,a.y+1,a.z+x});
            case 2: return extend(parent+1,2,{a.x+x,a.y+1,a.z-1});
            default:return extend(parent+1,3,{b.x+1,a.y+1,a.z+x});
            }
        };
        const auto side = [&](bool high, int along, int rise = 1) {
            if (facing & 1) extend(parent+1,high ? 0 : 2,{a.x+along,a.y+rise,high ? b.z+1 : a.z-1});
            else extend(parent+1,high ? 3 : 1,{high ? b.x+1 : a.x-1,a.y+rise,a.z+along});
        };
        switch (kind) {
        case hall:
            front(2);
            if (options&1) side(false,3);
            if (options&2) side(true,3);
            break;
        case entrance: case cells: case ramp: case spiral: case cache: front(2); break;
        case left: case right: side((kind == left) == (facing < 2),2); break;
        case court: front(5); side(false,5); side(true,5); break;
        case fork:
            front(6);
            for (unsigned i=0; i<4; ++i) if (options & (1u<<i)) {
                const bool raised = bool(i&1) != (facing==1 || facing==2);
                side(i>=2,(i&1) ? 8 : 2,raised ? 5 : 3);
            }
            break;
        default: break;
        }
    }

    std::optional<Assembly> route(const gameplay::Terrain* terrain) {
        charge();
        const auto face = static_cast<unsigned>((stream.next_int(4)+2)%4);
        attach(entrance,0,face,{anchor,{anchor.x+4,anchor.y+10,anchor.z+4}});
        expand(0);
        while (!frontier.empty()) {
            const auto at = stream.next_int(static_cast<int>(frontier.size()));
            const auto pick = frontier[at];
            frontier.erase(frontier.begin()+at);
            expand(pick);
        }
        if (counts[slot(gateway)] != 1) return {};
        auto bounds = pieces.front().box;
        for (const auto& part : pieces) {
            const auto& [lo,hi] = part.box;
            bounds.low = {std::min(bounds.low.x,lo.x),std::min(bounds.low.y,lo.y),std::min(bounds.low.z,lo.z)};
            bounds.high = {std::max(bounds.high.x,hi.x),std::max(bounds.high.y,hi.y),std::max(bounds.high.z,hi.z)};
        }
        // Flat starts use Y=2 even on a four-layer world. The thickness
        // affects only clipping, not the graph or its vertical offset.
        const int floor = terrain ? terrain->shape().min_y+2 : 2;
        const int span = terrain ? terrain->sea_level()-10-floor-(bounds.high.y-bounds.low.y) : 0;
        const int delta = floor-bounds.low.y+(span > 0 ? stream.next_int(span) : 0);
        bounds.low.y += delta;
        bounds.high.y += delta;
        for (auto& part : pieces) {
            part.origin.y += delta;
            part.box.low.y += delta;
            part.box.high.y += delta;
        }
        return Assembly{std::move(pieces),bounds,anchor.y+delta};
    }
};
} // namespace

Root stronghold_settings(const StructureRegistry::Definition& def, unsigned ordinal) {
    fields(def.body,{"type","step","biomes","spawn_overrides","terrain_adaptation"});
    if (def.step != "surface_structures" || (def.adaptation != "bury" && def.adaptation != "none") ||
        !field(def.body,"spawn_overrides").members().empty()) bad("unsupported stronghold settings");
    auto pool = std::make_shared<Pool>();
    for (const auto& room : types) pool->entries.push_back({std::string("minecraft:")+room.name,{},1});
    pool->total = static_cast<int>(std::size(types));
    Root root{};
    root.pool = std::move(pool);
    root.depth = 1;
    root.order = ordinal;
    root.stronghold = true;
    root.buried_hold = def.adaptation == "bury";
    return root;
}

std::optional<Assembly> stronghold_layout(const Root& root, ChunkPos pos, std::uint64_t seed,
    const gameplay::StructureSet::Member& member, const Sites* sites, WorldShape shape, std::size_t& budget) {
    const auto p = chunk_origin(pos);
    if (sites && !member.allows(sites->biome((p.x+8)>>2,sites->surface(p.x+8,p.z+8)>>2,(p.z+8)>>2))) return {};
    const auto* terrain = sites ? sites->terrain() : nullptr;
    for (unsigned i=0; i<128; ++i) {
        auto source = gameplay::StructureLayout::start_random(seed+i,pos);
        auto result = PassagePlan{*root.pool,source,budget,{p.x+2,64,p.z+2}}.route(terrain);
        if (!result) continue;
        const auto& [lo,hi] = result->bounds;
        if (!within_border(lo) || !within_border(hi) ||
            !shape.contains_y(lo.y) || !shape.contains_y(hi.y)) return {};
        result->bounds.low.x -= root.margin();
        result->bounds.high.x += root.margin();
        result->bounds.low.z -= root.margin();
        result->bounds.high.z += root.margin();
        return result;
    }
    bad("stronghold survey did not reach a gateway");
}
} // namespace circuit::server::jigsaw
