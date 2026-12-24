// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_mansion.hpp"
#include "structure_json.hpp"
#include <algorithm>
#include <array>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using namespace structure_json;
using gameplay::LevelRandom;
using gameplay::StructureBox;

enum Cell : unsigned char { spare, path, room, landing, blocked };
enum Bearing { north,east,south,west,secret };
constexpr int columns=9,rows=7;
constexpr int index(int x,int z) { return z*columns+x; }
constexpr int next(int i,int d) {
    if (i<0) return -1;
    switch (d&3) {
    case north:return i<columns ? -1 : i-columns;
    case east:return i%columns==columns-1 ? -1 : i+1;
    case south:return i>=columns*(rows-1) ? -1 : i+columns;
    default:return i%columns==0 ? -1 : i-1;
    }
}

struct Suite {
    int first{},last{},door{-1};
    bool stairs{};

    bool contains(int i) const {
        return i>=first && i<=last && i%columns>=first%columns && i%columns<=last%columns;
    }
    bool pair() const { return last-first==1 || last-first==columns; }
    int anchor() const { return door<0 ? first : door; }
};

struct Floor {
    std::array<Cell,columns*rows> cells{};
    std::array<int,columns*rows> ids{};
    std::vector<Suite> suites;
    int open{-1};

    Cell at(int i) const { return i<0 ? blocked : cells[i]; }
    bool used(int i) const { return at(i)!=spare && at(i)!=blocked; }
    void mark(int i,Cell kind) { if (at(i)==spare) cells[i]=kind; }

    void extend(LevelRandom& random,int p,int d,int length) {
        if (!length) return;
        const int f=next(p,d);
        cells[p]=path;
        mark(f,path);
        for (int i=0;i<8;++i) {
            const int turn=(random.next_int(4)+2)&3;
            if (turn==(d^2) || (turn==east && random.next_boolean())) continue;
            const auto bend=next(f,turn);
            if (at(bend)!=spare || at(next(bend,turn))!=spare) continue;
            extend(random,bend,turn,length-1);
            break;
        }
        for (int side : {d+1,d+3}) {
            mark(next(p,side),room);
            mark(next(f,side),room);
            mark(next(next(p,side),side),room);
        }
        mark(next(f,d),room);
    }

    void close_gaps() {
        bool changed;
        do {
            changed=false;
            for (int i=0;i<columns*rows;++i) if (cells[i]==spare) {
                int edges{},corners{};
                for (int d=0;d<4;++d) {
                    const int n=next(i,d);
                    edges+=used(n);
                    corners+=used(next(n,d+1));
                }
                if (edges>2 || (edges==2 && corners<=1)) {
                    changed=true;
                    cells[i]=room;
                }
            }
        } while (changed);
    }
    void ground(LevelRandom& random) {
        for (int z : {2,3}) for (int x=5;x<=8;++x) cells[index(x,z)]=x>=7 ? landing : room;
        for (int z : {1,4}) {
            cells[index(7,z)]=room;
            for (int x : {5,6,8}) cells[index(x,z)]=path;
        }
        for (int z : {0,5}) cells[index(8,z)]=path;
        for (int z : {0,5}) extend(random,index(7,z),west,6);
        for (int z : {1,4}) extend(random,index(5,z),west,3);
        close_gaps();
    }
    bool access(int p) const {
        for (int d=0;d<4;++d) if (at(next(p,d))==path) return true;
        return false;
    }
    void partition(LevelRandom& random) {
        std::vector<int> available;
        for (int i=0;i<columns*rows;++i) if (cells[i]==room) available.push_back(i);
        for (int n=static_cast<int>(available.size());n>1;--n)
            std::swap(available[n-1],available[random.next_int(n)]);
        const auto empty=[&](int i) { return at(i)==room && !ids[i]; };
        for (int p : available) {
            if (ids[p]) continue;
            int other=p;
            for (int side : {east,south,west}) {
                const auto left=next(p,side),right=next(p,side+1),corner=next(left,side+1);
                if (empty(left) && empty(right) && empty(corner)) {
                    other=corner;
                    break;
                }
            }
            if (other==p) for (int side : {east,south,west,north}) if (empty(next(p,side))) {
                other=next(p,side);
                break;
            }
            const auto west_x=std::min(p%columns,other%columns),east_x=std::max(p%columns,other%columns);
            const auto top=std::min(p/columns,other/columns),bottom=std::max(p/columns,other/columns);
            Suite unit{index(west_x,top),index(east_x,bottom)};
            const bool left=random.next_boolean(),upper=random.next_boolean();
            for (int mask : {0,3,1,2}) {
                const int i=index((left!=bool(mask&1)) ? west_x : east_x,(upper!=bool(mask&2)) ? top : bottom);
                if (access(i)) { unit.door=i;break; }
            }
            suites.push_back(unit);
            for (int z=top;z<=bottom;++z) for (int x=west_x;x<=east_x;++x)
                ids[index(x,z)]=static_cast<int>(suites.size());
        }
    }
    void attic(LevelRandom& random,Floor& below) {
        std::vector<int> candidates;
        for (int i=0;i<columns*rows;++i) if (const int n=below.ids[i]) {
            const auto& s=below.suites[n-1];
            if (s.pair() && s.door==i) candidates.push_back(n);
        }
        if (candidates.empty()) return;
        auto& stairs=below.suites[candidates[random.next_int(static_cast<int>(candidates.size()))]-1];
        const int exit=stairs.first+stairs.last-stairs.door;
        std::vector<int> choices;
        for (int d=0;d<4;++d) {
            int v=next(exit,d);
            if (below.used(v) && v!=stairs.door) choices.push_back(d);
        }
        if (choices.empty()) return;
        for (int i=0;i<columns*rows;++i) if (!below.used(i)) cells[i]=blocked;
        stairs.stairs=true;
        cells[exit]=cells[stairs.door]=landing;
        open=exit;
        const auto d=choices[random.next_int(static_cast<int>(choices.size()))];
        extend(random,next(exit,d),d,4);
        close_gaps();
        partition(random);
    }
    bool carpet(int i) const {
        return i>=0 && (cells[i]==path || (open>=0 ? i==open : cells[i]==landing && i%columns==8));
    }
};

BlockPos turn(BlockPos v,int angle) {
    switch (angle&3) {
    case 1:return {-v.z,v.y,v.x};
    case 2:return {-v.x,v.y,-v.z};
    case 3:return {v.z,v.y,-v.x};
    default:return v;
    }
}
void enclose(StructureBox& box,BlockPos p) {
    box.low={std::min(box.low.x,p.x),std::min(box.low.y,p.y),std::min(box.low.z,p.z)};
    box.high={std::max(box.high.x,p.x),std::max(box.high.y,p.y),std::max(box.high.z,p.z)};
}

struct Planner {
    const Root& root;
    LevelRandom& random;
    std::size_t& budget;
    BlockPos origin;
    int angle;
    std::vector<Piece> pieces{};

    void place(int cell,std::string_view name,int height,int r=0,int x=0,int z=0,
               TemplateMirror mirror=TemplateMirror::none) {
        if (!budget || pieces.size()>=gameplay::ColumnStructures::max_pieces) bad("excessive mansion sections");
        --budget;
        const auto it=root.mansion->index.find(name);
        if (it==root.mansion->index.end()) bad("missing mansion section");
        const auto& model=root.pool->entries[it->second];
        const auto extent=model.hall->source->size;
        BlockPos local{(cell%columns-8)*8+x,height,(cell/columns-2)*8+z};
        const auto shift=turn(local,angle);
        const BlockPos start{origin.x+shift.x,origin.y+shift.y,origin.z+shift.z};
        const auto bearing=(angle+r)&3;
        const auto far=turn({(extent.x-1)*(mirror==TemplateMirror::front_back ? -1 : 1),
                             extent.y-1,(extent.z-1)*(mirror==TemplateMirror::left_right ? -1 : 1)},bearing);
        StructureBox box{start,start};
        enclose(box,{start.x+far.x,start.y+far.y,start.z+far.z});
        Piece piece{&model,static_cast<TemplateRotation>(bearing),start,box,{}};
        piece.reflection=mirror;
        piece.footing=height==0;
        piece.overwrite=true;
        pieces.push_back(std::move(piece));
    }

    void walls(const Floor& floor,int height) {
        const bool upper=height==19;
        int p=index(8,4);
        if (upper) {
            p=-1;
            for (int z=0;z<rows && p<0;++z) for (int x=columns-1;x>=0;--x)
                if (floor.used(index(x,z))) { p=index(x,z);break; }
            if (p<0) return;
        }
        const int stop=upper ? p : index(8,2);
        constexpr int x[]{0,7,6,-1},z[]{-1,0,7,6};
        int d=east;
        do {
            place(p,height ? "wall_window" : "wall_flat",height,d+3,x[d],z[d]);
            const int ahead=next(p,d+1);
            if (!floor.used(ahead)) {
                const int side=(d+1)&3;
                constexpr int cx[]{7,0,-1,6},cz[]{6,7,0,-1};
                place(p,"wall_corner",height,d+3,cx[d],cz[d]);
                d=side;
            } else if (floor.used(next(ahead,d))) {
                p=next(ahead,d);
                d=(d+3)&3;
            } else p=ahead;
        } while (p!=stop || d!=east);
    }

    void roof(const Floor& floor,int y,const Floor& above) {
        constexpr int edges[]{east,west,north,south};
        for (int i=0;i<columns*rows;++i) if (floor.used(i) && !above.used(i)) {
            place(i,"roof",y+3);
            constexpr int x[]{-1,6,6,0},z[]{0,0,6,7};
            for (int d : edges) if (!floor.used(next(i,d)))
                place(i,"roof_front",y,d+3,x[d],z[d]);
        }
        for (int i=0;i<columns*rows;++i) if (above.used(i)) {
            constexpr int x[]{0,7,6,-1},z[]{-1,0,7,6};
            for (int d : edges) if (!floor.used(next(i,d)))
                place(i,"small_wall",y,d+3,x[d],z[d]);
            for (int d : {east,west}) if (!floor.used(next(i,d))) {
                const bool right=d==east;
                if (!floor.used(next(i,north)))
                    place(i,"small_wall_corner",y,right?0:3,right?7:-2,right?-2:-1);
                if (!floor.used(next(i,south)))
                    place(i,"small_wall_corner",y,right?1:2,right?8:-1,right?7:8);
            }
        }
        for (int i=0;i<columns*rows;++i) if (floor.used(i) && !above.used(i)) {
            for (int d : {east,west}) if (!floor.used(next(i,d))) {
                const bool right=d==east;
                for (int j : {south,north}) {
                    const auto adjacent=next(i,j);
                    const bool back=j==south;
                    if (!floor.used(adjacent))
                        place(i,"roof_corner",y,right ? (back?0:3) : (back?1:2),right?6:0,back?6:0);
                    else if (floor.used(next(adjacent,d)))
                        place(i,"roof_inner_corner",y,right ? (back?0:1) : (back?3:2),
                              right ? (back?6:9) : (back?-3:0),right ? (back?5:-2) : (back?8:1));
                }
            }
        }
    }

    std::string variant(const Suite& suite,bool upper,int door,int side) {
        const auto choose=[&](const char* name,int count) {
            return std::string(name)+std::to_string(1+random.next_int(count));
        };
        if (suite.first==suite.last) {
            const int count=upper && !root.mansion->flower_room ? 4 : 5;
            auto regular=choose(upper ? "1x1_b" : "1x1_a",count);
            return door==secret ? choose("1x1_as",4) : regular;
        }
        if (suite.pair()) {
            if (door==secret) return upper ? choose("1x2_se",1) : choose("1x2_s",2);
            const bool end=side==(door^2);
            if (!upper) return end ? choose("1x2_b",5) : choose("1x2_a",9);
            if (suite.stairs) return end ? "1x2_d_stairs" : "1x2_c_stairs";
            return end ? choose("1x2_d",5) : choose("1x2_c",4);
        }
        if (door==secret) return "2x2_s1";
        return upper ? choose("2x2_b",5) : choose("2x2_a",4);
    }

    void interior(const Suite& suite,int y,int door) {
        int side=secret;
        if (suite.first!=suite.last) for (int i=0;i<4;++i) {
            if (!suite.pair() && door!=secret && i==(door^2)) continue;
            if (suite.contains(next(suite.anchor(),i))) { side=i;break; }
        }
        const auto key=variant(suite,y!=0,door,side);
        int r=0;
        TemplateMirror mirror=TemplateMirror::none;
        if (door==secret) r=suite.pair() && side==east;
        else if (side==secret || side==((door+1)&3)) r=(door+3)&3;
        else if (side==(door^2)) r=(door+2)&3;
        else if ((door==north && suite.pair()) || door==west) {
            r=door==north ? 1 : 0;
            mirror=TemplateMirror::front_back;
        } else {
            r=(door+3)&3;
            mirror=TemplateMirror::left_right;
        }
        // Place the transformed footprint against its north-west corner.
        const auto dx=suite.first==suite.last || suite.pair() ? 6 : 14;
        const auto dz=suite.first==suite.last ? 6 : 14;
        const auto extent=turn({mirror==TemplateMirror::front_back ? -dx : dx,0,
                                mirror==TemplateMirror::left_right ? -dz : dz},r);
        place(suite.first,key,y,r,std::max(0,-extent.x),std::max(0,-extent.z),mirror);
    }

    void decorate(const Floor& floor,int y) {
        const std::string suffix=y ? "_2" : "_1";
        for (int p=0;p<columns*rows;++p) if (floor.cells[p]==path) {
            place(p,"corridor_floor",y);
            if (floor.carpet(next(p,north))) place(p,"carpet_north",y+1,0,1,0);
            if (floor.carpet(next(p,east))) place(p,"carpet_east",y+1,0,5,1);
            if (floor.carpet(next(p,south))) place(p,"carpet_south"+suffix,y,0,-1,5);
            if (floor.carpet(next(p,west))) place(p,"carpet_west"+suffix,y,0,-1,-1);
        }
        for (int p=0;p<columns*rows;++p) {
            const int id=floor.ids[p];
            if (!id && !(y==19 && floor.cells[p]==landing)) continue;
            const auto* unit=id ? &floor.suites[id-1] : nullptr;
            int door=secret;
            if (unit && unit->door==p) {
                int options[4]{},count=0;
                for (int d=0;d<4;++d) if (floor.at(next(p,d))==path) options[count++]=d;
                if (!count) bad("mansion door without corridor");
                door=options[random.next_int(count)];
            }
            for (int d : {west,east,south,north}) {
                const int v=next(p,d);
                if (d==west || d==south) {
                    if (!floor.used(v) || id==floor.ids[v]) continue;
                } else if (floor.at(v)!=path || p==floor.open) continue;
                constexpr int x[]{6,7,6,-1},z[]{-1,0,7,0};
                place(p,(door==d ? "indoors_door" : "indoors_wall")+suffix,y,(d+1)&1,x[d],z[d]);
            }
            if (unit && unit->anchor()==p) interior(*unit,y,door);
        }
    }

    std::optional<Assembly> build() {
        Floor main;
        main.ground(random);
        Floor upper=main,third;
        main.partition(random);
        upper.partition(random);
        third.attic(random,upper);
        place(index(8,2),"entrance",0,0,-9);
        walls(main,0);
        walls(upper,8);
        walls(third,19);
        roof(main,16,third);
        roof(third,27,Floor{});
        decorate(main,0);
        decorate(upper,8);
        decorate(third,19);
        auto box=pieces.front().box;
        for (const auto& piece : pieces) {
            enclose(box,piece.box.low);
            enclose(box,piece.box.high);
        }
        if (!within_border(box.low) || !within_border(box.high)) return {};
        return Assembly{std::move(pieces),box,origin.y};
    }
};
} // namespace

Root mansion_settings(const StructureRegistry::Definition& def,unsigned order,const VersionBundle& version,
                      const data::DataPacks& packs,std::size_t& cells) {
    fields(def.body,{"type","step","biomes","spawn_overrides","terrain_adaptation"});
    if (def.step!="surface_structures" || def.adaptation!="none" || !field(def.body,"spawn_overrides").members().empty())
        bad("unsupported woodland mansion settings");
    auto pool=std::make_shared<Pool>();
    auto catalog=std::make_shared<Mansion>();
    catalog->flower_room=version.protocol!=769;
    const auto load=[&](std::string name) {
        Entry part{name,{},1};
        part.hall=load_hall(version,packs,"minecraft:woodland_mansion/"+name,cells);
        for (const auto& marker : part.hall->markers) {
            const auto& k=marker.name;
            if (k!="Warrior" && k!="Mage" && k!="Group of Allays" && k!="ChestNorth" &&
                k!="ChestSouth" && k!="ChestEast" && k!="ChestWest") bad("unknown mansion marker");
        }
        catalog->index.emplace(name,pool->entries.size());
        pool->entries.push_back(std::move(part));
    };
    for (const char* key : {"entrance","corridor_floor","carpet_north","carpet_east","carpet_south_1",
            "carpet_south_2","carpet_west_1","carpet_west_2","indoors_door_1","indoors_door_2","indoors_wall_1",
            "indoors_wall_2","roof","roof_corner","roof_inner_corner","roof_front","small_wall","small_wall_corner",
            "wall_corner","wall_flat","wall_window","1x2_c_stairs","1x2_d_stairs"}) load(key);
    for (auto [prefix,n] : {std::pair{"1x1_a",5},{"1x1_as",4},{"1x1_b",catalog->flower_room?5:4},
            {"1x2_a",9},{"1x2_b",5},{"1x2_c",4},{"1x2_d",5},{"1x2_s",2},{"1x2_se",1},
            {"2x2_a",4},{"2x2_b",5},{"2x2_s",1}})
        for (int i=1;i<=n;++i) load(prefix+std::to_string(i));
    pool->total=static_cast<int>(pool->entries.size());
    Root root{};
    root.mansion=std::move(catalog);
    root.pool=std::move(pool);
    root.order=order;
    root.depth=1;
    return root;
}

std::optional<Assembly> mansion_layout(const Root& root,ChunkPos pos,LevelRandom& random,
    const gameplay::StructureSet::Member& member,const Sites& sites,std::size_t& budget) {
    if (budget<4) bad("excessive mansion survey");
    budget-=4;
    const auto base=chunk_origin(pos);
    const int rotation=random.next_int(4);
    BlockPos origin{base.x+7,0,base.z+7};
    if (!sites.possible(member,origin.x,origin.z)) return {};
    int surface=sites.surface(origin.x,origin.z);
    for (int i : {0,5}) for (int j : {0,5}) if (i || j) {
        const auto v=turn({i,0,j},rotation);
        surface=std::min(surface,sites.surface(origin.x+v.x,origin.z+v.z));
    }
    origin.y=surface-1;
    if (origin.y<60 || !member.allows(sites.biome(origin.x>>2,origin.y>>2,origin.z>>2))) return {};
    return Planner{root,random,budget,origin,rotation}.build();
}
} // namespace circuit::server::jigsaw
