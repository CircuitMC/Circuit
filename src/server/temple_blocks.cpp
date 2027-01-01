// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_temple.hpp"
#include "structure_fortress.hpp"
#include "flat_masonry.hpp"
#include "excavation_data.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <array>
#include <bit>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using features::Slot;
using features::Window;
using gameplay::Terrain;
using structure_json::bad;
namespace draw = gameplay::decoration;
namespace blocks = gameplay::blocks;
constexpr Direction compass[]{Direction::south,Direction::west,Direction::north,Direction::east};

struct Masonry {
    static constexpr std::string_view part = "temple";
    Slot air, stone, moss, brick, sandstone, smooth, cut, carved, sand, relic, orange, blue, slab;
    Slot tnt, plate, lift, dot;
    std::array<Slot,4> chest{},launcher{},steps{},stair{},lever{},piston{},repeater{},hook{},strand{},vine{};
    std::array<Slot,4> straight{},bend{},climb{};
    explicit Masonry(features::Program& plan) {
        auto& table=plan.materials;
        const auto& release=plan.release;
        using Field=gameplay::registry::Property;
        const auto add=[&](const char* name) { return table.add(release,name); };
        air=add("minecraft:air");
        stone=add("minecraft:cobblestone");
        moss=add("minecraft:mossy_cobblestone");
        brick=add("minecraft:chiseled_stone_bricks");
        sandstone=add("minecraft:sandstone");
        smooth=add("minecraft:smooth_sandstone");
        cut=add("minecraft:cut_sandstone");
        carved=add("minecraft:chiseled_sandstone");
        sand=add("minecraft:sand");
        relic=table.special(release,"minecraft:suspicious_sand");
        orange=add("minecraft:orange_terracotta");
        blue=add("minecraft:blue_terracotta");
        slab=add("minecraft:sandstone_slab");
        tnt=add("minecraft:tnt");
        plate=table.add(blocks::pressure_plate(blocks::ButtonKind::stone));
        lift=table.add(blocks::piston(Direction::up,true));
        using Side=gameplay::WireSide;
        dot=table.add(blocks::wire(0,Side::side,Side::side,Side::side,Side::side));
        constexpr const char* faces[]{"south","west","north","east"};
        for (unsigned i=0; i<4; ++i) {
            const auto d=compass[i];
            const Field facing{"facing",faces[i]};
            const std::array single{facing};
            steps[i]=table.add(release,"minecraft:sandstone_stairs",single);
            stair[i]=table.add(release,"minecraft:cobblestone_stairs",single);
            chest[i]=table.add(blocks::chest(d),true);
            launcher[i]=table.add(blocks::dispenser(d),true);
            lever[i]=table.add(blocks::lever(false,d,blocks::LeverFace::wall));
            piston[i]=table.add(blocks::piston(d,true));
            repeater[i]=table.add(blocks::repeater(opposite(d)));
            hook[i]=table.add(release,"minecraft:tripwire_hook",std::array{facing,Field{"attached","true"}});
            strand[i]=table.add(release,"minecraft:tripwire",std::array{Field{"attached","true"},
                Field{faces[i],"true"},Field{faces[i^2],"true"}});
            vine[i]=table.add(release,"minecraft:vine",std::array{Field{faces[i],"true"}});
            const auto single_line=blocks::wire().with_wire_side(d,Side::side);
            straight[i]=table.add(single_line.with_wire_side(compass[i^2],Side::side));
            bend[i]=table.add(single_line.with_wire_side(compass[(i+1)&3],Side::side));
            climb[i]=table.add(single_line.with_wire_side(compass[i^2],Side::up));
        }
    }
};

struct TempleBuilder {
    Window& view;
    const Piece& part;
    const Masonry& m;
    gameplay::RandomSequence& cursor;
    unsigned face() const { return static_cast<unsigned>(part.rotation); }
    unsigned side(unsigned local) const {
        if (local&1) return (face()&1 ? 2u : 1u) ^ (local==3 ? 2u : 0u);
        return face()^local;
    }
    Slot turn(unsigned a,unsigned b) const {
        return m.bend[((a+1)&3)==b ? a : b];
    }
    BlockPos point(int x,int y,int z) const { return fortress_point(part,x,y,z); }
    bool inside(BlockPos p) const { return chunk_of(p)==view.source && view.inside(p); }
    void put(int x,int y,int z,Slot slot) {
        const auto p=point(x,y,z);
        if (inside(p) && !view.stamp(p,slot)) bad("invalid temple cell");
    }
    void fill(int x0,int y0,int z0,int x1,int y1,int z1,Slot slot) {
        for (int y=y0;y<=y1;++y) for (int x=x0;x<=x1;++x)
            for (int z=z0;z<=z1;++z) put(x,y,z,slot);
    }
    void loot(int x,int y,int z,unsigned d,const char* name,bool trap=false) {
        const auto p=point(x,y,z);
        if (!inside(p)) return;
        gameplay::BlockEntity box{};
        box.kind=trap ? gameplay::BlockType::dispenser : gameplay::BlockType::chest;
        box.slots.resize(gameplay::container_size(box.kind));
        const auto seed=std::bit_cast<std::int64_t>(draw::long_word(cursor));
        box.loot={gameplay::DeferredLoot::Table::named,seed,name};
        if (!box.valid_loot() || !view.install(p,trap ? m.launcher[d] : m.chest[d],std::move(box)))
            bad("invalid temple inventory");
    }
    void stairs(int x,int z,int y,int count,Slot state) {
        for (int i=0;i<count;++i) {
            fill(x,y-i,z+i,x,y-i+3,z+i,m.air);
            put(x,y-i,z+i,state);
        }
    }

    void excavation() {
        const auto origin=chunk_of(part.origin);
        auto rng=draw::stream(view.plan.seed,view.plan.factors,origin.x,origin.z,4,part.temple->ordinal);
        // Select the complete buried deposit before clipping. A cut
        // through an excavation cannot allocate another set of finds.
        std::vector<BlockPos> deposit;
        for (int y=-3;y<0;++y) for (int z=11;z<=15;++z) for (int x=14;x<=18;++x)
            deposit.push_back(point(x,y,z));
        for (int y=-3;y<=-2;++y) {
            for (auto x : {13,19}) deposit.push_back(point(x,y,13));
            for (auto z : {10,16}) deposit.push_back(point(16,y,z));
        }
        for (auto n=deposit.size();n>1;--n)
            std::swap(deposit[n-1],deposit[draw::draw(rng,static_cast<unsigned>(n))]);
        const auto count=5+draw::draw(rng,3);
        const int x0=14+static_cast<int>(draw::draw(rng,5));
        const auto spot=point(x0,0,11+static_cast<int>(draw::draw(rng,5)));
        fill(13,-4,10,19,-4,16,m.cut);
        for (int i=0;i<5;++i) {
            fill(14+i,0,11,14+i,0,15,m.sand);
            put(16,-4,11+i,m.orange);
            put(14+i,-4,13,m.orange);
        }
        put(16,-4,13,m.blue);
        const auto hidden=[&](BlockPos p) {
            if (!inside(p)) return;
            auto find=buried("minecraft:archaeology/desert_pyramid",protocol::pack_position({p.x,p.y,p.z}));
            if (!view.install(p,m.relic,std::move(find))) bad("invalid buried temple loot");
        };
        hidden(spot);
        for (unsigned n=0;n<deposit.size();++n) {
            const auto p=deposit[n];
            if (n<count) hidden(p);
            else if (inside(p) && !view.stamp(p,m.sand)) bad("invalid temple sand");
        }
    }

    void desert() {
        (void)draw::draw(cursor,3);
        for (int x=0;x<=20;++x) for (int z=0;z<=20;++z) {
            auto at=point(x,-5,z);
            if (!inside(at)) continue;
            for (; at.y>view.plan.shape.min_y+1; --at.y) {
                const auto& cell=view.at(at);
                if (!cell.air && !cell.fluid() && !cell.replaceable) break;
                if (!view.stamp(at,m.sandstone)) bad("invalid temple footing");
            }
        }
        fill(0,-4,0,20,0,20,m.sandstone);
        for (int y=1;y<=9;++y) {
            const int k=20-y;
            fill(y,y,y,k,y,k,m.sandstone);
            fill(y+1,y,y+1,k-1,y,k-1,m.air);
        }
        for (int left : {0,16}) {
            fill(left,0,0,left+4,9,4,m.sandstone);
            fill(left+1,1,1,left+3,8,3,m.air);
            fill(left+1,10,1,left+3,10,3,m.sandstone);
            for (int y=2;y<=8;++y) {
                put(left+2,y,0,y==5 ? m.carved : m.orange);
                for (int x : {left+1,left+3}) put(x,y,0,y%3==1 ? m.orange : m.cut);
            }
            for (int d=1;d<=3;++d) put(left+d,10,0,m.steps[side(0)]);
            fill(left+1,1,4,left+3,3,7,m.air);
            fill(left+1,1,7,left+3,4,17,m.air);
            fill(left+1,5,6,left+3,5,17,m.cut);
            for (int z=7;z<=15;z+=2) fill(left+2,1,z,left+2,4,z,m.cut);
        }
        fill(8,1,0,12,4,6,m.sandstone);
        fill(9,1,0,11,3,7,m.air);
        fill(8,5,0,12,5,0,m.cut);
        put(10,5,0,m.carved);
        fill(5,1,5,15,4,15,m.air);
        for (int x : {7,13}) for (int z : {7,13}) fill(x,1,z,x,5,z,m.cut);
        for (int i=-3;i<=3;++i) {
            put(10+i,0,10,m.orange);
            put(10,0,10+i,m.orange);
            if (std::abs(i)==2) for (int j : {-2,2}) put(10+i,0,10+j,m.orange);
        }
        put(10,0,10,m.blue);
        fill(7,-14,7,13,-1,13,m.cut);
        fill(9,-11,9,11,-1,11,m.air);
        fill(9,-13,9,11,-13,11,m.tnt);
        put(10,-11,10,m.plate);
        // Chests are drawn in local north, east, south, west order.
        for (auto dir : {2u,3u,0u,1u}) {
            const int x=10+(dir==3 ? 2 : dir==1 ? -2 : 0);
            const int z=10+(dir==0 ? 2 : dir==2 ? -2 : 0);
            put(x,-10,z,m.air);
            put(x,-9,z,m.carved);
            loot(x,-11,z,side(dir)^2u,"minecraft:chests/desert_pyramid");
        }
        excavation();
    }

    void jungle() {
        const auto south=side(0),west=side(1),north=side(2),east=side(3);
        auto walls=cursor;
        const auto rubble=[&] { return walls.next_float()<.4f ? m.stone : m.moss; };
        const auto build=[&](int a,int y,int c,int b,int top,int d) {
            for (int j=y;j<=top;++j) for (int x=a;x<=b;++x)
                for (int z=c;z<=d;++z) put(x,j,z,rubble());
        };
        build(0,-4,0,11,0,14);
        build(1,1,1,10,4,13);
        build(2,5,2,9,6,12);
        build(3,7,3,8,7,11);
        fill(2,1,2,9,3,12,m.air);
        fill(3,4,3,8,5,11,m.air);
        fill(4,6,4,7,6,10,m.air);
        for (int x : {1,10}) for (int z : {1,13}) {
            build(x,5,z,x,8,z);
            put(x,9,z,m.brick);
        }
        for (int z=3;z<13;z+=2) for (int x : {0,11}) build(x,1,z,x,3,z);
        for (int x : {4,5,6,7}) {
            fill(x,1,0,x,2,3,m.air);
            put(x,1,0,m.stair[south]);
            put(x,1,13,m.stair[north]);
        }
        for (int x : {5,6}) {
            stairs(x,7,0,4,m.stair[north]);
            for (int i=0;i<4;++i) put(x,i+1,6-i,m.stair[north]);
        }
        fill(1,-3,7,6,-1,10,m.air);
        fill(1,-3,1,9,-1,7,m.air);
        fill(6,-3,6,10,-1,12,m.air);
        for (auto x : {1,3,5}) build(x,-3,11,x,-1,11);
        build(5,-3,8,5,-1,8);
        build(7,-3,6,7,-1,6);
        build(6,-3,1,6,-1,5);
        build(4,-3,2,4,-1,6);
        build(3,-3,1,3,-1,1);
        build(9,-3,4,9,-3,4);
        build(9,-3,3,9,-1,3);
        // The first tripwire feeds a long level run, the second climbs
        // a single support to the back of the cross-corridor launcher.
        put(1,-3,8,m.hook[east]); put(4,-3,8,m.hook[west]);
        fill(2,-3,8,3,-3,8,m.strand[east]);
        fill(5,-3,2,5,-3,7,m.straight[south]);
        put(5,-3,1,turn(south,west)); put(4,-3,1,m.straight[west]);
        put(7,-3,1,m.hook[south]); put(7,-3,5,m.hook[north]);
        fill(7,-3,2,7,-3,4,m.strand[south]);
        put(8,-3,6,m.straight[east]); put(9,-3,6,turn(north,west));
        put(9,-3,5,m.climb[south]); put(9,-2,4,m.straight[north]);
        // The four observed long-word boundaries are stable across
        // bearings. Wall texture choices cannot shift chest contents.
        for (int n=0;n<1511;++n) (void)cursor.next_long();
        constexpr auto trap="minecraft:chests/jungle_temple_dispenser";
        constexpr auto cache="minecraft:chests/jungle_temple";
        loot(3,-2,1,south,trap,true);
        loot(9,-2,3,west,trap,true);
        loot(8,-3,3,2,cache);
        put(3,-2,2,m.vine[north]);
        fill(8,-2,3,8,-1,3,m.vine[east]);
        build(8,-3,9,8,-3,10);
        build(10,-3,10,10,-3,10);
        fill(8,-3,11,10,-1,11,m.moss);
        fill(8,-2,11,10,-2,11,m.brick);
        for (int x=8;x<=10;++x) put(x,-2,12,m.lever[south]);
        fill(8,-2,9,8,-2,10,m.straight[north]);
        put(9,-2,8,m.lift);
        put(9,-1,8,m.moss);
        put(10,-2,8,m.piston[west]); put(10,-1,8,m.piston[west]);
        put(10,-2,9,m.moss); put(10,-1,9,m.dot);
        put(10,-2,10,m.repeater[south]);
        for (int n=0;n<11;++n) (void)cursor.next_long();
        loot(9,-3,10,north,cache);
    }
};

void paint(Window& view,const Piece& piece,const Masonry& materials,gameplay::RandomSequence& source) {
    if (!piece.temple || !piece.occupied) bad("unsettled temple");
    TempleBuilder temple{view,piece,materials,source};
    if (piece.temple->kind==Temple::desert) temple.desert();
    else temple.jungle();
}
} // namespace

FlatTemple flat_temples(const contracts::VersionBundle& version,std::uint64_t seed,
                         std::span<const gameplay::BlockState> layers) {
    return flat_masonry<Masonry,4>(version,seed,layers,paint);
}

Terrain::Handle temples(const contracts::VersionBundle& version,Terrain::Handle ground,
                         const BiomeMap& biomes,std::uint64_t seed,TrialPlan plan) {
    return masonry_pass<Masonry,4>(version,std::move(ground),biomes,seed,std::move(plan),paint);
}
} // namespace circuit::server::jigsaw
