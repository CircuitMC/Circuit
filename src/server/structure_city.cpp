// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_city.hpp"
#include "structure_json.hpp"
#include <algorithm>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using namespace structure_json;
using gameplay::LevelRandom;
using gameplay::StructureBox;
using Branch=std::vector<Piece>;

enum Room : unsigned {
    base, roof, cap, gentle, straight, steep, broad, deck, turret, first_mid, mid, mid_roof, ship,
    first_high, high, high_roof, shaft, storey, tip
};
constexpr const char* keys[]{"base_floor","base_roof","bridge_end","bridge_gentle_stairs","bridge_piece",
    "bridge_steep_stairs","fat_tower_base","fat_tower_middle","fat_tower_top","second_floor_1",
    "second_floor_2","second_roof","ship","third_floor_1","third_floor_2","third_roof",
    "tower_base","tower_piece","tower_top"};
static_assert(std::size(keys)==tip+1);

struct Anchor {
    BlockPos p;
    unsigned turn{};
    std::int32_t group{};

    BlockPos offset(int x,int y,int z) const {
        const int dx[]{x,-z,-x,z},dz[]{z,x,-z,-x};
        return {p.x+dx[turn],p.y+y,p.z+dz[turn]};
    }
};

bool meets(const StructureBox& a,const StructureBox& b) {
    return !(a.low.x>b.high.x || a.low.y>b.high.y || a.low.z>b.high.z ||
             a.high.x<b.low.x || a.high.y<b.low.y || a.high.z<b.low.z);
}
void enclose(StructureBox& a,BlockPos b) {
    a.low={std::min(a.low.x,b.x),std::min(a.low.y,b.y),std::min(a.low.z,b.z)};
    a.high={std::max(a.high.x,b.x),std::max(a.high.y,b.y),std::max(a.high.z,b.z)};
}

// Each recursive choice builds a private branch. Its first contact with
// the parent determines whether the branch fits. A rejected branch still
// consumes its draws, including a possible ship allocation.
class City {
    const Pool& rooms_;
    LevelRandom& rng_;
    std::size_t& budget_;
    bool vessel_{};
    enum class Plan { tower, wide, walkway, house };

    Anchor join(Branch& pieces,Anchor a,Room room,int x,int y,int z,unsigned turn=0,int group=0) {
        if (!budget_ || pieces.size()>=gameplay::ColumnStructures::max_pieces)
            bad("excessive end city branch");
        --budget_;
        const auto& model=rooms_.entries.at(room);
        const auto extent=model.hall->source->size;
        auto p=a.offset(x,y,z);
        const Anchor child{p,(a.turn+turn)&3,group};
        StructureBox box{p,p};
        enclose(box,child.offset(extent.x-1,extent.y-1,extent.z-1));
        Piece part{&model,static_cast<TemplateRotation>(child.turn),p,box,{}};
        part.overwrite=room!=first_mid && room!=mid && room!=first_high && room!=high && room!=mid_roof;
        part.branch=group;
        pieces.push_back(std::move(part));
        return child;
    }

    bool branch(Branch& out,Anchor start,int depth,Plan plan,int rise=0) {
        if (depth>8) return false;
        Branch pending;
        switch (plan) {
        case Plan::tower: if (!tower(pending,start,depth)) return false; break;
        case Plan::wide: wide(pending,start,depth); break;
        case Plan::walkway: if (!walkway(pending,start,depth)) return false; break;
        case Plan::house: house(pending,start,depth,rise); break;
        }
        const auto tag=rng_.next_int();
        for (auto& piece : pending) {
            piece.branch=tag;
            for (const auto& prior : out) {
                if (meets(prior.box,piece.box)) {
                    if (prior.branch!=start.group) return false;
                    break;
                }
            }
        }
        if (pending.size()>gameplay::ColumnStructures::max_pieces-out.size()) bad("excessive end city size");
        std::ranges::move(pending,std::back_inserter(out));
        return true;
    }

    void arms(Branch& pieces,Anchor a,int depth,bool large) {
        struct Exit { int x,z; unsigned turn; };
        constexpr Exit small[]{{1,0,0},{6,1,1},{0,5,3},{5,6,2}};
        constexpr Exit big[]{{4,0,0},{12,4,1},{0,8,3},{8,12,2}};
        for (unsigned n=0;n<4;++n) if (rng_.next_boolean()) {
            const auto [x,z,turn]=(large ? big : small)[n];
            auto gate=join(pieces,a,cap,x,-1,z,turn);
            branch(pieces,gate,depth+1,Plan::walkway);
        }
    }

    bool tower(Branch& pieces,Anchor a,int depth) {
        const int x=3+rng_.next_int(2),z=3+rng_.next_int(2);
        auto b=join(pieces,a,shaft,x,-3,z);
        auto top=join(pieces,b,storey,0,7,0);
        std::optional<Anchor> side;
        if (!rng_.next_int(3)) side=top;
        int height=1+rng_.next_int(3);
        while (height--) {
            top=join(pieces,top,storey,0,4,0);
            if (height && rng_.next_boolean()) side=top;
        }
        if (side) arms(pieces,*side,depth,false);
        else if (depth!=7) return branch(pieces,top,depth+1,Plan::wide);
        join(pieces,top,tip,-1,4,-1);
        return true;
    }

    void wide(Branch& pieces,Anchor a,int depth) {
        auto start=join(pieces,a,broad,-3,4,-3);
        auto top=join(pieces,start,deck,0,4,0);
        for (int i=0;i<2 && rng_.next_int(3);++i) {
            top=join(pieces,top,deck,0,8,0);
            arms(pieces,top,depth,true);
        }
        join(pieces,top,turret,-2,8,-2);
    }

    bool walkway(Branch& pieces,Anchor a,int depth) {
        int count=rng_.next_int(4)+1;
        auto tail=join(pieces,a,straight,0,0,-4,0,-1);
        int rise=0;
        while (count--) {
            if (rng_.next_boolean()) {
                tail=join(pieces,tail,straight,0,rise,-4);
                rise=0;
            } else {
                const bool short_step=rng_.next_boolean();
                tail=join(pieces,tail,short_step ? steep : gentle,0,rise,short_step ? -4 : -8);
                rise=4;
            }
        }
        if (!vessel_ && !rng_.next_int(10-depth)) {
            const int x=rng_.next_int(8)-8,z=rng_.next_int(10)-70;
            join(pieces,tail,ship,x,rise,z);
            vessel_=true;
        } else if (!branch(pieces,tail,depth+1,Plan::house,rise)) return false;
        join(pieces,tail,cap,4,rise,0,2,-1);
        return true;
    }

    void house(Branch& pieces,Anchor a,int depth,int rise) {
        const int floors=depth ? rng_.next_int(3) : 2;
        auto top=depth ? join(pieces,a,base,-3,1+rise,-11) : join(pieces,a,base,0,0,0);
        if (!floors) {
            join(pieces,top,roof,-1,4,-1);
            return;
        }
        top=join(pieces,top,depth ? mid : first_mid,-1,0,-1);
        if (floors==2) top=join(pieces,top,depth ? high : first_high,-1,4,-1);
        top=join(pieces,top,floors==2 ? high_roof : mid_roof,-1,8,-1);
        branch(pieces,top,depth+1,Plan::tower);
    }

public:
    City(const Pool& pool,LevelRandom& rng,std::size_t& limit): rooms_(pool),rng_(rng),budget_(limit) {}
    std::optional<Assembly> place(Anchor anchor) {
        Branch pieces;
        house(pieces,anchor,0,0);
        StructureBox bounds=pieces.front().box;
        for (const auto& p : pieces) {
            enclose(bounds,p.box.low);
            enclose(bounds,p.box.high);
        }
        if (!within_border(bounds.low) || !within_border(bounds.high)) return {};
        return Assembly{std::move(pieces),bounds,anchor.p.y};
    }
};
} // namespace

Root city_settings(const StructureRegistry::Definition& def,unsigned order,const VersionBundle& version,
                   const data::DataPacks& packs,std::size_t& cells) {
    fields(def.body,{"type","step","biomes","spawn_overrides","terrain_adaptation"});
    if (def.step!="surface_structures" || def.adaptation!="none" || !field(def.body,"spawn_overrides").members().empty())
        bad("unsupported end city settings");
    auto pool=std::make_shared<Pool>();
    for (auto name : keys) {
        Entry part{name,{},1};
        part.hall=load_hall(version,packs,std::string("minecraft:end_city/")+name,cells);
        for (const auto& marker : part.hall->markers) {
            if (marker.name!="Sentry" && marker.name!="Chest" && marker.name!="Elytra")
                bad("unknown end city marker");
        }
        pool->entries.push_back(std::move(part));
    }
    pool->total=static_cast<int>(pool->entries.size());
    Root root{};
    root.city=true;
    root.depth=1;
    root.pool=std::move(pool);
    root.order=order;
    return root;
}

std::optional<Assembly> city_layout(const Root& root,ChunkPos pos,LevelRandom& random,
    const gameplay::StructureSet::Member& member,const Sites& sites,std::size_t& budget) {
    if (budget<4) bad("excessive end city survey");
    budget-=4;
    const auto a=chunk_origin(pos);
    Anchor foot{{a.x+7,0,a.z+7},static_cast<unsigned>(random.next_int(4))};
    if (!sites.possible(member,foot.p.x,foot.p.z)) return {};
    int height=sites.surface(foot.p.x,foot.p.z);
    for (int i : {0,5}) for (int j : {0,5}) {
        if (!i && !j) continue;
        const auto p=foot.offset(i,0,j);
        height=std::min(height,sites.surface(p.x,p.z));
    }
    foot.p.y=height-1;
    if (foot.p.y<60 || !member.allows(sites.biome(foot.p.x>>2,foot.p.y>>2,foot.p.z>>2))) return {};
    return City(*root.pool,random,budget).place(foot);
}
} // namespace circuit::server::jigsaw
