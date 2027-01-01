// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_monument.hpp"
#include "flat_masonry.hpp"
#include <bit>
#include <bitset>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using features::Slot;
using gameplay::Terrain;
using gameplay::decoration::draw;

struct Palette {
    static constexpr std::string_view part = "ocean monument";
    Slot air,water,stone,brick,black,sponge,light,gold;
    explicit Palette(features::Program& p) {
        auto add=[&](const char* key) { return p.materials.add(p.release,key); };
        air=add("minecraft:air");
        water=add("minecraft:water");
        stone=add("minecraft:prismarine");
        brick=add("minecraft:prismarine_bricks");
        black=add("minecraft:dark_prismarine");
        sponge=add("minecraft:wet_sponge");
        light=add("minecraft:sea_lantern");
        gold=add("minecraft:gold_block");
    }
};

struct Visitor {
    features::Window& window;
    const Piece& piece;
    const Palette& m;
    const Reef& reef;
    gameplay::RandomSequence& random;
    int x0{},z0{},x1{},z1{};
    std::array<std::bitset<256>,25> wet{};
    void stamp(BlockPos p,Slot slot) {
        if (slot==m.water && p.y>=reef.sea && !wet.at(p.y-39).test((p.z&15)*16+(p.x&15))) slot=m.air;
        window.stamp(p,slot);
    }

    // Inverse projection clips the whole maze to one 16x16 column. In
    // particular no neighbouring slice can publish the same elder.
    void clip() {
        const auto& [a,b]=piece.box;
        const auto origin=chunk_origin(window.source,39);
        switch (static_cast<unsigned>(piece.rotation)) {
        case 0: x0=origin.x-a.x; z0=origin.z-a.z; break;
        case 1: x0=origin.z-a.z; z0=b.x-origin.x-15; break;
        case 2: x0=origin.x-a.x; z0=b.z-origin.z-15; break;
        case 3: x0=origin.z-a.z; z0=origin.x-a.x; break;
        default: structure_json::bad("unsupported monument bearing");
        }
        x1=std::min(57,x0+15);
        z1=std::min(57,z0+15);
        x0=std::max(0,x0);
        z0=std::max(0,z0);
    }
    bool owns(int x,int z) const { return x>=x0 && x<=x1 && z>=z0 && z<=z1; }
    void put(int x,int y,int z,Slot slot) {
        if (owns(x,z)) stamp(fortress_point(piece,x,y,z),slot);
    }
    void fill(int x,int y,int z,int u,int v,int w,Slot slot) {
        for (int i=std::max(x,x0);i<=std::min(u,x1);++i)
            for (int j=std::max(z,z0);j<=std::min(w,z1);++j) {
                auto p=fortress_point(piece,i,y,j);
                for (int h=y;h<=v;++h,++p.y) stamp(p,slot);
            }
    }
    void rim(int x,int y,int z,int u,int w,Slot slot) {
        for (int depth : {z,w}) fill(x,y,depth,u,y,depth,slot);
        for (int col : {x,u}) fill(col,y,z+1,col,y,w-1,slot);
    }
    void foundation() {
        for (int i=x0;i<=x1;++i) for (int j=z0;j<=z1;++j) {
            auto p=fortress_point(piece,i,0,j);
            const bool foot=(i%9<4 && j%9<4 && (i<4 || i>53 || j>53 || (j<4 && i/9!=3)));
            if (foot) {
                auto below=p;
                while (--below.y>window.plan.shape.min_y && window.at(below).replaceable)
                    window.stamp(below,m.brick);
            }
            window.stamp(p,foot ? m.brick : m.stone);
            for (++p.y;p.y<=std::max(64,reef.sea)-1 && window.plan.shape.contains_y(p.y);++p.y) {
                const auto& prior=window.at(p);
                if (prior.water && p.y<64) wet[p.y-39].set((p.z&15)*16+(p.x&15));
                if (prior.water || prior.name=="ice" || prior.name=="packed_ice" || prior.name=="blue_ice") continue;
                if (p.y<reef.sea) window.stamp(p,m.water);
                else if (!prior.air) window.stamp(p,m.air);
            }
        }
    }
    void elder(int x,int y,int z) {
        if (!owns(x,z)) return;
        const auto p=fortress_point(piece,x,y,z);
        gameplay::Entity actor{gameplay::EntityKind::elder_guardian};
        actor.position={p.x+.5,static_cast<double>(p.y),p.z+.5};
        actor.mob().persistent=true;
        window.resident(std::move(actor));
    }
    void wing(int x,bool high) {
        for (int h=1;h<=4;++h) {
            for (int side : {-1,1}) {
                const int a=x+(12-h)*side;
                fill(a,h,h-1,a,h,20,m.brick);
                fill(a-side,h,h,a-side,h,20,m.stone);
            }
            fill(x-12+h,h,h-1,x+12-h,h,h-1,m.brick);
        }
        fill(x-7,4,4,x+7,4,20,m.stone);
        for (int h=5;h<=8;++h) rim(x-12+h,h,h-1,x+12-h,20,m.brick);
        fill(x-4,8,7,x+4,8,20,m.stone);
        fill(x-6,1,6,x+6,7,20,m.water);
        for (int side : {-1,1}) {
            const int edge=x+side*9;
            fill(edge,1,5,edge,3,20,m.brick);
            for (int z : {6,10,14,18}) put(edge,4,z,m.stone);
            for (int z : {11,13}) {
                fill(x+side,1,z,x+side,high ? 5 : 2,z,m.brick);
                put(x+side,1,z,m.light);
                if (high) put(x+side,5,z,m.light);
            }
        }
        if (high) {
            fill(x-3,4,10,x+3,4,17,m.brick);
            fill(x-2,5,11,x+2,5,16,m.black);
            for (int side : {-1,1}) for (int z : {11,13}) put(x+side,5,z,m.light);
            elder(x,6,14);
        } else {
            fill(x-4,2,14,x+4,2,20,m.brick);
            for (int side : {-1,1}) {
                for (int z : {10,13,16,19}) put(x+side*5,4,z,m.light);
                put(x+side*3,4,7,m.light);
                for (int z : {5,19}) put(x+side*7,2,z,m.light);
            }
            elder(x,3,17);
        }
    }
    void outer() {
        for (int h=1;h<=12;++h) {
            const int edge=h/2;
            const auto stone=(h%4==0 ? m.brick : m.stone);
            for (int x : {edge,57-edge}) fill(x,h,21,x,h,57-edge,stone);
            fill(edge+1,h,57-edge,56-edge,h,57-edge,stone);
            for (int side : {8,49}) fill(side,h,22,side,h,51,stone);
        }
        for (int x : {5,50}) for (int z=24;z<=50;z+=3)
            fill(x,5,z,x+2,5,z,m.brick);
        fill(8,8,21,49,8,54,m.stone);
        for (int i=0;i<5;++i) rim(8+i,8+i,21,49-i,54-i,m.brick);
        fill(16,12,21,41,12,39,m.stone);
        for (int i=0;i<4;++i) rim(21+i,13+i,21+i,36-i,36-i,m.brick);
        fill(25,16,25,32,16,32,m.stone);
        for (int x : {25,32}) for (int z : {25,32}) {
            fill(x,17,z,x,21,z,m.brick);
            put(x,20,z,m.light);
        }
        rim(26,21,26,31,31,m.brick);
        rim(27,22,27,30,30,m.brick);
        for (int x : {22,35}) for (int z=24;z<=33;z+=3) put(x,13,z,m.light);
        for (int z : {22,35}) for (int x=24;x<=33;x+=3) put(x,13,z,m.light);
        for (int z=5;z<=17;z+=4) {
            for (int x : {25,32}) {
                fill(x,1,z,x,3,z,m.brick);
                put(x==25 ? 26 : 31,5,z,m.light);
                put(x==25 ? 26 : 31,4,z,m.brick);
            }
            fill(27,6,z,30,6,z,m.brick);
        }
        wing(12,reef.high_left);
        wing(45,!reef.high_left);
        // A flooded penthouse connects to the upper central stair.
        fill(23,13,23,34,15,34,m.water);
        rim(23,13,23,34,34,m.brick);
        fill(28,12,25,29,12,26,m.water);
        elder(28,14,28);
    }

    void chamber(int id) {
        const int x=9+id%5*8,y=id/25*4,z=22+id%25/5*8;
        if (x+7<x0 || x>x1 || z+7<z0 || z>z1) return;
        const auto& room=reef.rooms[id];
        const auto channel=[&](int d,int other) {
            return other>=0 && other<64 && (d>=4 ? id/5==other/5 : true) &&
                   reef.rooms[other].group==room.group;
        };
        const auto floor=[&](int h,int d,int other) {
            if (!channel(d,other)) {
                fill(x,h,z,x+7,h,z+7,m.stone);
                if (room.door(d)) {
                    rim(x+2,h,z+2,x+5,z+5,m.brick);
                    fill(x+3,h,z+3,x+4,h,z+4,m.water);
                }
            } else fill(x,h,z,x+7,h,z+7,m.water);
        };
        if (y) floor(y,0,id-25);
        floor(y+4,1,id+25);
        fill(x,y+1,z,x+7,y+3,z+7,m.water);
        for (int d=2;d<=5;++d) {
            const int delta=d==2 ? 5 : d==3 ? -5 : d==4 ? -1 : 1;
            if (channel(d,id+delta)) continue;
            for (int h=1;h<=3;++h) {
                auto material=h!=2 ? m.brick : room.style==Reef::band || room.style==Reef::sponge ? m.black : m.stone;
                for (int i=0;i<8;++i) {
                    if (h<3 && (i==3 || i==4) && (room.door(d) || (room.style==Reef::entrance && d==3))) continue;
                    put(x+(d<4 ? i : d==4 ? 0 : 7),y+h,z+(d>=4 ? i : d==2 ? 7 : 0),material);
                }
            }
        }
        if (room.style==Reef::sponge) {
            // Advance through all 36 cells even at a chunk boundary.
            for (int i=x+1;i<x+7;++i) for (int j=z+1;j<z+7;++j) {
                if (!draw(random,3)) continue;
                if (!draw(random,4)) put(i,y+2,j,m.sponge);
                put(i,y+3,j,m.sponge);
            }
        } else if (room.style==Reef::alcove || room.style==Reef::pillars || room.style==Reef::band) {
            const bool middle=room.style!=Reef::alcove && draw(random,2) && !room.door(0) && !room.door(1) &&
                              std::popcount(static_cast<unsigned>(room.exits))>1;
            if (middle) for (int h=1;h<=3;++h) fill(x+3,y+h,z+3,x+4,y+h,z+4,h==2 ? m.stone : m.brick);
            if (room.style==Reef::band) return;
            const int offset=room.style==Reef::pillars ? 2 : 1;
            for (int i : {offset,7-offset}) for (int j : {offset,7-offset}) {
                fill(x+i,y+1,z+j,x+i,y+3,z+j,m.brick);
                put(x+i,y+2,z+j,m.light);
            }
        } else if (room.style==Reef::gallery) {
            for (int i : {1,6}) {
                if (channel(2,id+5)) put(x+i,y+2,z+6,m.light);
                if (channel(5,id+1)) put(x+6,y+2,z+i,m.light);
            }
        }
    }

    void build() {
        clip();
        foundation();
        outer();
        for (int i : reef.order) chamber(i);
        const int x=16+(reef.treasure-10)*8;
        fill(x-1,3,44,x+2,6,47,m.black);
        fill(x,4,45,x+1,5,46,m.gold);
        for (int i : {x-1,x+2}) for (int z : {44,47}) for (int y : {3,6}) put(i,y,z,m.light);
    }
};

void paint(features::Window& window,const Piece& piece,const Palette& m,gameplay::RandomSequence& cursor) {
    if (!piece.reef) structure_json::bad("missing monument layout");
    Visitor{window,piece,m,*piece.reef,cursor}.build();
}
} // namespace

FlatReef flat_monuments(const VersionBundle& version,std::uint64_t seed,std::span<const gameplay::BlockState> layers) {
    return flat_masonry<Palette,4>(version,seed,layers,paint);
}

Terrain::Handle monuments(const VersionBundle& version,Terrain::Handle ground,const BiomeMap& biomes,
                          std::uint64_t seed,TrialPlan plan) {
    return masonry_pass<Palette,4>(version,std::move(ground),biomes,seed,std::move(plan),paint,true);
}
} // namespace circuit::server::jigsaw
