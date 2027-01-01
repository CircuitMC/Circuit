// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_fortress.hpp"
#include "feature_program.hpp"
#include "structure_json.hpp"
#include "masonry_pass.hpp"
#include "recorded_rooms.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/decoration_random.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <algorithm>
#include <bit>
#include <optional>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using gameplay::Terrain;
using features::Slot;
using features::Window;
using structure_json::bad;
namespace draw = gameplay::decoration;
using enum Gallery;

struct Masonry {
    static constexpr std::string_view part = "fortress";
    Slot brick, air, lava, soil, plant, cage;
    // Facing indices follow the saved piece bearing.
    std::array<Slot,4> step{}, box{};
    std::array<Slot,16> rail{};
    // Generator revision `placement`: the recorded rooms, by Gallery.
    std::optional<RoomStates> recorded;
    std::array<RoomPlan,static_cast<std::size_t>(Gallery::count)> rooms{};
    explicit Masonry(features::Program& program) {
        auto& table = program.materials;
        const auto& release = program.release;
        brick = table.add(release,"minecraft:nether_bricks");
        air = table.add(release,"minecraft:air");
        lava = table.add(release,"minecraft:lava");
        soil = table.add(release,"minecraft:soul_sand");
        plant = table.add(release,"minecraft:nether_wart");
        cage = table.special(release,"minecraft:spawner");
        constexpr const char* faces[]{"south","west","north","east"};
        constexpr Direction dirs[]{Direction::south,Direction::west,Direction::north,Direction::east};
        using Field = gameplay::registry::Property;
        for (unsigned i=0; i<4; ++i) {
            step[i] = table.add(release,"minecraft:nether_brick_stairs",std::array{Field{"facing",faces[i]}});
            box[i] = table.add(gameplay::blocks::chest(dirs[i]),true);
        }
        for (unsigned bits=0; bits<16; ++bits) {
            std::array<Field,4> fields{};
            for (unsigned i=0; i<4; ++i) fields[i]={faces[i],bits&(1u<<i) ? "true" : "false"};
            rail[bits] = table.add(release,"minecraft:nether_brick_fence",fields);
        }
        if (!program.biomes.placement) return;
        constexpr std::array<std::string_view,static_cast<std::size_t>(Gallery::count)> kinds{
            "nebs","nebcr","nerc","nesr","nemt","nece","nesc","nescsc","nescrt","nesclt","neccs","nectb","necsr","nebef"};
        const auto known = fortress_rooms();
        recorded.emplace(program,known.states);
        for (const auto& room : known.rooms) {
            const auto at = std::ranges::find(kinds,room.kind);
            if (at==kinds.end()) bad("unknown recorded fortress room");
            rooms[static_cast<std::size_t>(at-kinds.begin())] = room.plan;
        }
    }
};

// A local design for each navigable footprint. The builders keep the
// entry and exit planes continuous across all four saved orientations.
class Room {
    Window& view_;
    const Piece& piece_;
    const Masonry& m_;
    unsigned face_;

    void place(int x,int y,int z,Slot state) {
        const auto p = fortress_point(piece_,x,y,z);
        if (chunk_of(p) == view_.source && !view_.stamp(p,state)) bad("invalid gallery placement");
    }
    void fill(int x0,int y0,int z0,int x1,int y1,int z1,Slot state) {
        for (int x=x0; x<=x1; ++x) for (int z=z0; z<=z1; ++z) {
            auto site = fortress_point(piece_,x,y0,z);
            if (chunk_of(site) != view_.source) continue;
            for (int h=y0; h<=y1; ++h,++site.y)
                if (!view_.stamp(site,state)) bad("gallery outside dimension");
        }
    }
    void pier(int x,int z) {
        auto site = fortress_point(piece_,x,-1,z);
        if (chunk_of(site) != view_.source) return;
        while (site.y > view_.plan.shape.min_y+1) {
            const auto& below = view_.at(site);
            if (!below.air && !below.fluid() && !below.replaceable) break;
            if (!view_.stamp(site,m_.brick)) bad("invalid fortress pier");
            --site.y;
        }
    }
    void supports(int x0,int z0,int x1,int z1) {
        for (int x=x0; x<=x1; ++x) for (int z=z0; z<=z1; ++z) pier(x,z);
    }
    Slot bars(bool along_z) const {
        return m_.rail[(along_z != bool(face_&1)) ? 5 : 10];
    }
    void span(bool cross) {
        const auto strip = [&](int x0,int y0,int z0,int x1,int y1,int z1,Slot what) {
            if (cross) fill(z0,y0,x0,z1,y1,x1,what);
            else fill(x0,y0,z0,x1,y1,z1,what);
        };
        const int low = cross || piece_.fortress->kind==static_cast<unsigned>(crossroads) ? 7 : 0;
        strip(low,3,0,low+4,4,18,m_.brick);
        strip(low+1,5,0,low+3,9,18,m_.air);
        for (int z=0; z<=18; ++z) {
            const auto distance=std::min(z,18-z);
            if (distance<6) strip(low,distance<4 ? 0 : 2,z,low+4,2,z,m_.brick);
            if (distance<3) {
                if (cross) supports(z,low,z,low+4);
                else supports(low,z,low+4,z);
            }
            if (low && z>=7 && z<=11) continue;
            for (int x : {low,low+4}) {
                strip(x,5,z,x,5,z,m_.brick);
                if (!low && (distance==1 || distance==4)) strip(x,6,z,x,7,z,bars(!cross));
            }
        }
    }
    void junction(bool raised) {
        supports(0,0,6,6);
        fill(0,0,0,6,1,6,m_.brick);
        fill(0,2,0,6,raised ? 10 : 8,6,m_.air);
        for (int x : {0,6}) for (int z : {0,6}) {
            fill(x,2,z,x,6,z,m_.brick);
            fill(x,3,z,x,4,z,bars(false));
        }
        for (int n : {0,6}) {
            fill(n,5,0,n,6,6,m_.brick);
            fill(0,5,n,6,6,n,m_.brick);
        }
        if (raised) {
            fill(0,2,0,0,8,6,m_.brick);
            fill(0,2,6,6,8,6,m_.brick);
            fill(6,2,0,6,7,6,m_.brick);
            for (int z=1; z<=5; ++z) fill(1,2,z,2,z+1,z,m_.brick);
            fill(3,2,4,4,7,5,m_.brick);
            fill(4,2,2,6,7,4,m_.brick);
            fill(4,8,2,6,10,4,m_.air);
        }
    }
    void altar() {
        fill(0,2,0,6,7,8,m_.air);
        supports(0,0,6,6);
        for (int z=0; z<=8; ++z) {
            const int top=1+std::clamp(z-1,0,3);
            fill(1,0,z,5,top,z,m_.brick);
            for (int x : {0,6}) {
                fill(x,0,z,x,top+1,z,m_.brick);
                if (z>=3) place(x,top+2,z,bars(true));
            }
        }
        fill(1,5,8,5,5,8,m_.brick);
        fill(1,6,8,5,6,8,bars(false));
        fill(2,7,8,4,7,8,bars(false));
    }
    void gallery(Gallery type) {
        supports(0,0,4,4);
        fill(0,0,0,4,1,4,m_.brick);
        fill(0,2,0,4,5,4,m_.air);
        fill(0,6,0,4,6,4,m_.brick);
        for (int x : {0,4}) {
            fill(x,2,0,x,5,4,m_.brick);
            if (type==intersection || (x==0 ? type==left : type==right))
                fill(x,2,1,x,5,3,m_.air);
            else for (int z : {1,3}) fill(x,3,z,x,4,z,bars(true));
        }
        if (type==left || type==right) fill(0,2,4,4,5,4,m_.brick);
    }
    void ramp() {
        supports(0,0,4,9);
        for (int z=0; z<10; ++z) {
            const int step=std::max(8-z,1);
            const int ceiling=step+5;
            fill(0,0,z,4,step,z,m_.brick);
            fill(0,step+1,z,4,ceiling,z,m_.brick);
            fill(1,step+1,z,3,ceiling-1,z,m_.air);
            if (z<7) fill(1,step,z,3,step,z,m_.step[(face_+2)%4]);
            if (z%2==0) for (int x : {0,4}) fill(x,step+2,z,x,step+3,z,bars(true));
        }
    }
    void overlook() {
        supports(0,0,8,4);
        fill(0,0,0,8,1,8,m_.brick);
        fill(0,2,0,8,6,8,m_.air);
        fill(0,6,0,8,6,4,m_.brick);
        fill(0,2,8,8,2,8,m_.brick);
        fill(0,3,8,8,3,8,bars(false));
        for (int x : {0,8}) {
            fill(x,2,0,x,5,0,m_.brick);
            fill(x,2,4,x,5,4,m_.brick);
        }
    }
    void court(bool farm) {
        fill(0,0,0,12,4,12,m_.brick);
        fill(0,5,0,12,13,12,m_.air);
        supports(4,0,8,2);
        supports(4,10,8,12);
        supports(0,4,2,8);
        supports(10,4,12,8);
        for (int i : {0,12}) {
            fill(i,5,0,i,11,12,m_.brick);
            fill(0,5,i,12,11,i,m_.brick);
            fill(5,5,i,7,8,i,m_.air);
            for (int z : {2,4,8,10}) fill(i,6,z,i,9,z,bars(true));
            for (int x : {2,4,8,10}) fill(x,9,i,x,10,i,bars(false));
            fill(i,12,0,i,12,12,bars(true));
            fill(0,12,i,12,12,i,bars(false));
        }
        if (farm) {
            for (int x : {2,9}) {
                fill(x,4,4,x+1,4,8,m_.soil);
                fill(x,5,4,x+1,5,8,m_.plant);
            }
            for (int n=0; n<8; ++n) {
                fill(5,5,n+3,7,5+n,n+3,m_.brick);
                fill(5,5+n,n+3,7,5+n,n+3,m_.step[face_]);
            }
            fill(5,12,11,7,12,12,m_.brick);
            fill(5,13,11,7,13,12,m_.air);
            fill(5,5,9,7,8,12,m_.air);
            fill(5,5,8,7,8,8,m_.air);
            fill(4,5,9,4,8,10,m_.air);
        } else {
            fill(5,5,5,7,5,7,m_.brick);
            fill(6,0,6,6,4,6,m_.air);
            auto p = fortress_point(piece_,6,5,6);
            if (chunk_of(p) == view_.source) view_.put(p,m_.lava,1);
        }
    }
    void rubble() {
        gameplay::LevelRandom random(piece_.fortress->erosion);
        for (int x=0; x<5; ++x) for (int y : {3,4}) fill(x,y,0,x,y,random.next_int(8),m_.brick);
        for (int x : {0,4}) fill(x,5,0,x,5,random.next_int(8),m_.brick);
        for (int x=0; x<5; ++x) fill(x,2,0,x,2,random.next_int(5),m_.brick);
        for (int x=0; x<5; ++x) for (int y : {0,1}) fill(x,y,0,x,y,random.next_int(3),m_.brick);
    }
public:
    Room(Window& view, const Piece& piece, const Masonry& materials)
        : view_(view),piece_(piece),m_(materials),face_(static_cast<unsigned>(piece.rotation)) {}

    void build(gameplay::RandomSequence& stream) {
        const auto type=static_cast<Gallery>(piece_.fortress->kind);
        if (m_.recorded && type!=broken) {
            lay(view_,piece_,m_.rooms[piece_.fortress->kind],*m_.recorded,m_.brick);
            const auto well = fortress_point(piece_,6,5,6);
            if (type==entrance && chunk_of(well)==view_.source) view_.put(well,m_.lava,1);
        } else switch (type) {
        case bridge: span(false); break;
        case crossroads: span(false); span(true); break;
        case arches: case landing: junction(type==landing); break;
        case hall: case intersection: case left: case right: gallery(type); break;
        case stairs: ramp(); break;
        case throne: altar(); break;
        case garden: case entrance: court(type==garden); break;
        case balcony: overlook(); break;
        case broken: rubble(); break;
        case Gallery::count: bad("invalid fortress room");
        }
        const auto device=fortress_device(piece_);
        if (!device || chunk_of(*device)!=view_.source) return;
        gameplay::BlockEntity object{};
        if (type==throne) {
            object.kind=gameplay::BlockType::other;
            object.spawner.emplace(SpawnerMob::blaze);
            if (!view_.install(*device,m_.cage,std::move(object))) bad("invalid blaze cage");
            return;
        }
        object.kind=gameplay::BlockType::chest;
        object.slots.resize(27);
        auto seed=std::bit_cast<std::int64_t>(draw::long_word(stream));
        if (!seed) bad("unrepresentable fortress loot seed");
        object.loot={gameplay::DeferredLoot::Table::named,seed,"minecraft:chests/nether_bridge"};
        const unsigned front=type==right ? (face_==0 ? 2 : 0) : (face_==3 ? 1 : face_==2 ? 0 : 2);
        if (!view_.install(*device,m_.box[front],std::move(object))) bad("invalid fortress chest");
    }
};

struct Paint {
    void operator()(Window& view,const Piece& piece,const Masonry& materials,gameplay::RandomSequence& stream) const {
        Room(view,piece,materials).build(stream);
    }
    void finish(Window& view,const Piece& piece,const Masonry& materials) const {
        if (materials.recorded) join(view,piece,materials.rooms[piece.fortress->kind],*materials.recorded);
    }
};
} // namespace

Terrain::Handle fortresses(const VersionBundle& version,Terrain::Handle ground,const BiomeMap& biomes,
                           std::uint64_t seed, TrialPlan plan) {
    return masonry_pass<Masonry,7>(version,std::move(ground),biomes,seed,std::move(plan),Paint{});
}
} // namespace circuit::server::jigsaw
