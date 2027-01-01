// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_mine.hpp"
#include "flat_masonry.hpp"
#include "structure_fortress.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/rules.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <bit>
#include <vector>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using features::Window;
using features::Slot;
using gameplay::Terrain;
using structure_json::bad;
using enum Excavation;
namespace draw = gameplay::decoration;

struct Timbers {
    Slot planks, upright, post;
    std::array<Slot,16> joined; // the upright by its connections, in the order of `faces`
};
constexpr std::array faces{Direction::south,Direction::west,Direction::north,Direction::east};
struct Supplies {
    static constexpr std::string_view part = "mineshaft";
    Slot air, web, cage, chain;
    std::array<Slot,2> track{};
    std::array<Slot,4> light{};
    std::array<Timbers,2> wood{};
    explicit Supplies(features::Program& plan) {
        auto& table = plan.materials;
        const auto& release = plan.release;
        using Field = gameplay::registry::Property;
        air = table.add(release,"minecraft:cave_air");
        chain = table.add(release,"minecraft:chain");
        web = table.add(release,"minecraft:cobweb");
        cage = table.special(release,"minecraft:spawner");
        for (unsigned i=0; i<2; ++i) {
            const auto name = i ? std::string("minecraft:dark_oak") : std::string("minecraft:oak");
            wood[i] = {table.add(release,name+"_planks"),table.add(release,name+"_fence"),
                       table.add(release,name+"_log"),{}};
            constexpr const char* sides[]{"south","west","north","east"};
            for (unsigned bits=0; plan.biomes.placement && bits<16; ++bits) {
                std::array<Field,4> fields{};
                for (unsigned n=0; n<4; ++n) fields[n]={sides[n],bits&(1u<<n) ? "true" : "false"};
                wood[i].joined[bits] = table.add(release,name+"_fence",fields);
            }
            track[i] = table.add(release,"minecraft:rail",std::array{Field{"shape",i ? "east_west":"north_south"}});
        }
        constexpr const char* dirs[]{"south","west","north","east"};
        for (unsigned i=0; i<4; ++i)
            light[i] = table.add(release,"minecraft:wall_torch",std::array{Field{"facing",dirs[i]}});
    }
};

class Shaft {
    Window& view_;
    const Piece& piece_;
    const MinePart& part_;
    const Supplies& m_;
    const Timbers& wood_;
    gameplay::RandomSequence& random_;
    unsigned bearing_;
    using Point = BlockPos;

    Point pos(int x,int y,int z) const { return fortress_point(piece_,x,y,z); }
    bool here(Point p) const { return chunk_of(p)==view_.source && view_.inside(p); }
    bool solid(Point p) const { return here(p) && view_.at(p).solid; }
    void put(Point p,Slot slot) {
        if (here(p) && !view_.stamp(p,slot)) bad("invalid mine placement");
    }
    void clear(Point p) { put(p,m_.air); }
    std::vector<Point> posts_;
    void post(Point p) {
        if (!here(p)) return;
        put(p,wood_.upright);
        if (view_.plan.biomes.placement) posts_.push_back(p);
    }
    // A post holds on to the wall behind it, and to no open side.
    void join_posts() {
        const auto& blocks = view_.plan.materials;
        for (const auto& p : posts_) {
            const auto now = view_.get(p);
            if (now!=wood_.upright) continue;
            unsigned bits{};
            for (unsigned n=0; n<4; ++n) {
                const auto q = p.relative(faces[n]);
                if (!here(q) && !view_.plan.ground) continue; // a flat layer sees its own column
                if (gameplay::connector_joins(blocks[now].block,blocks[view_.get(q)].block,faces[n])) bits |= 1u<<n;
            }
            if (bits) put(p,wood_.joined[bits]);
        }
    }
    void walkway(Point p) {
        if (!here(p) || view_.at(p).solid || p.y>=view_.top(p,features::Surface::ocean)) return;
        put(p,wood_.planks);
    }

    bool flooded() const {
        const auto& [a,b] = piece_.box;
        const auto base = chunk_origin(view_.source);
        const int x0 = std::max(a.x-1,base.x), x1 = std::min(b.x+1,base.x+15);
        const int z0 = std::max(a.z-1,base.z), z1 = std::min(b.z+1,base.z+15);
        const auto wet = [&](Point p) { return here(p) && view_.at(p).fluid(); };
        for (int x=x0; x<=x1; ++x) for (int z=z0; z<=z1; ++z) {
            if (wet({x,a.y-1,z}) || wet({x,b.y+1,z})) return true;
            if (x!=x0 && x!=x1 && z!=z0 && z!=z1) continue;
            for (int y=a.y; y<=b.y; ++y) if (wet({x,y,z})) return true;
        }
        return false;
    }

    void room() {
        const auto& [a,b] = piece_.box;
        const int w=b.x-a.x+1, d=b.z-a.z+1, h=b.y-a.y+1;
        for (int x=0; x<w; ++x) for (int z=0; z<d; ++z) {
            const double dx=(2.*x+1)/w-1, dz=(2.*z+1)/d-1;
            for (int y=1; y<h; ++y) {
                const double dy=(y-3.)/(h-3.);
                if (y<=3 || dx*dx+dy*dy+dz*dz<=1.05) clear({a.x+x,a.y+y,a.z+z});
            }
        }
        for (const auto& [l,r] : *part_.entrances)
            for (int x=l.x; x<=r.x; ++x) for (int z=l.z; z<=r.z; ++z)
                for (int y=r.y-2; y<=r.y; ++y) clear({x,y,z});
    }
    void junction() {
        const auto a = piece_.box.low;
        const int top = part_.raised ? 6 : 2;
        for (int x=0; x<5; ++x) for (int z=0; z<5; ++z) {
            const bool dx=x==0 || x==4, dz=z==0 || z==4;
            if (dx && dz) continue;
            for (int y=0; y<=top; ++y)
                if (y!=3 || (!dx && !dz)) clear({a.x+x,a.y+y,a.z+z});
            walkway({a.x+x,a.y-1,a.z+z});
        }
        for (int x : {1,3}) for (int z : {1,3}) {
            if (!solid({a.x+x,a.y+top+1,a.z+z})) continue;
            for (int y=0; y<=top; ++y) put({a.x+x,a.y+y,a.z+z},wood_.planks);
        }
    }
    void descent() {
        for (int z=0; z<9; ++z) for (int x=0; x<3; ++x) {
            const int level = std::clamp(6-z,0,5);
            for (int y=level; y<=std::min(7,level+3); ++y) clear(pos(x,y,z));
        }
    }
    void support(int z) {
        if (!solid(pos(0,3,z)) || !solid(pos(1,3,z)) || !solid(pos(2,3,z))) return;
        for (int x : {0,2}) {
            post(pos(x,0,z));
            post(pos(x,1,z));
            put(pos(x,2,z),wood_.planks);
        }
        if (!draw::draw(random_,4)) return;
        put(pos(1,2,z),wood_.planks);
        if (random_.next_float()<.05f) put(pos(1,2,z-1),m_.light[bearing_^2u]);
        if (random_.next_float()<.05f) put(pos(1,2,z+1),m_.light[bearing_]);
    }
    // The nearer of floor and roof carries the deck, the floor if both are
    // as near (recorded). Any other block ends the search on its side.
    void nearest_brace(int x,int z) {
        bool down = true, up = true;
        for (int dy=1; dy<=50 && (down || up); ++dy) {
            const auto foot = pos(x,-1-dy,z), roof = pos(x,dy-1,z);
            if (down) {
                down = dy<=20 && here(foot) && !view_.at(foot).lava;
                if (down && view_.at(foot).solid) {
                    down = false;
                    if (gameplay::registry::sturdy_face(view_.at(foot).raw,Direction::up)) {
                        for (int i=1; i<dy; ++i) put(pos(x,-1-i,z),wood_.post);
                        return;
                    }
                }
            }
            if (!up || !here(roof)) {
                up = false;
                continue;
            }
            if (!view_.at(roof).solid) continue;
            up = false;
            if (dy<=2) continue;
            post(pos(x,0,z));
            for (int y=1; y<dy-1; ++y) put(pos(x,y,z),m_.chain);
            return;
        }
    }
    void brace(int x,int z) {
        const auto deck = pos(x,-1,z);
        if (!here(deck) || view_.get(deck)!=wood_.planks) return;
        if (view_.plan.biomes.placement) return nearest_brace(x,z);
        for (int dy=1; dy<=20; ++dy) {
            const auto foot = pos(x,-1-dy,z);
            if (!here(foot) || view_.at(foot).lava) break;
            if (!view_.at(foot).solid) continue;
            for (int i=1; i<dy; ++i) put(pos(x,-1-i,z),wood_.post);
            return;
        }
        for (int dy=1; dy<=50; ++dy) {
            const auto roof = pos(x,dy-1,z);
            if (!here(roof)) break;
            if (!view_.at(roof).solid) continue;
            if (dy<=2) return;
            post(pos(x,0,z));
            for (int y=1; y<dy-1; ++y) put(pos(x,y,z),m_.chain);
            return;
        }
    }
    void abandoned_cart(Point p) {
        if (draw::draw(random_,100) || !here(p) || !view_.at(p).air || !solid(p.relative(Direction::down))) return;
        const auto direction = (bearing_&1) ^ (draw::draw(random_,2) == 0);
        put(p,m_.track[direction]);
        gameplay::CartData cargo{.type=gameplay::CartType::chest};
        cargo.slots.resize(gameplay::CartData::capacity(cargo.type));
        const auto seed = std::bit_cast<std::int64_t>(draw::long_word(random_));
        cargo.loot = {gameplay::DeferredLoot::Table::named,seed,"minecraft:chests/abandoned_mineshaft"};
        gameplay::Entity cart{gameplay::EntityKind::minecart};
        cart.position = {p.x+.5,p.y+.5,p.z+.5};
        cart.minecart().load = gameplay::CartRecord(std::move(cargo));
        view_.resident(std::move(cart));
    }

    void passageway() {
        const int length=static_cast<int>(part_.sections)*5;
        for (int z=0; z<length; ++z) for (int x=0; x<3; ++x) {
            clear(pos(x,0,z));
            clear(pos(x,1,z));
            if (random_.next_float()<.8f) clear(pos(x,2,z));
        }
        if (part_.cobweb)
            for (int y=0; y<2; ++y) for (int x=0; x<3; ++x) for (int z=0; z<length; ++z) {
                const auto p=pos(x,y,z);
                if (random_.next_float()<.6f && here(p) && p.y<view_.top(p,features::Surface::ocean)) put(p,m_.web);
            }
        // Ownership is fixed by the first support. Adjacent requests
        // must not race to take the single spawner in this corridor.
        const auto seat = fortress_device(piece_);
        bool pending = seat.has_value();
        const bool owner = seat && here(*seat);
        for (int z=2; z<length; z+=5) {
            support(z);
            for (int delta : {-1,1,-2,2}) for (int x : {0,2}) {
                const auto p = pos(x,2,z+delta);
                if (!here(p) || p.y>=view_.top(p,features::Surface::ocean)) continue;
                if (random_.next_float() >= (std::abs(delta)==1 ? .1f : .05f)) continue;
                int neighbours{};
                for (auto side : {Direction::up,Direction::down,Direction::north,Direction::south,Direction::west,Direction::east})
                    if (solid(p.relative(side))) ++neighbours;
                if (neighbours>=2) put(p,m_.web);
            }
            abandoned_cart(pos(2,0,z-1));
            abandoned_cart(pos(0,0,z+1));
            if (pending) {
                // Replay this slice's candidate draws until it has a
                // possible site. A prior visit to another slice cannot
                // alter the following rails, carts or their loot seeds.
                auto p = pos(1,0,z+static_cast<int>(draw::draw(random_,3))-1);
                if (!here(p)) {
                    if (!owner) continue;
                    p = *seat;
                }
                if (p.y >= view_.top(p,features::Surface::ocean)) continue;
                pending = false;
                if (!owner || piece_.occupied) continue;
                gameplay::BlockEntity cage{};
                cage.kind = gameplay::BlockType::other;
                cage.spawner.emplace(SpawnerMob::cave_spider);
                if (!view_.install(p,m_.cage,std::move(cage))) bad("invalid mine cage");
            }
        }
        for (int z=0; z<length; ++z) for (int x=0; x<3; ++x) walkway(pos(x,-1,z));
        for (int x : {0,2}) {
            brace(x,2);
            if (length>5) brace(x,length-3);
        }
        if (part_.rail) for (int z=0; z<length; ++z) {
            const auto p=pos(1,0,z);
            if (!solid(pos(1,-1,z))) continue;
            const float chance=p.y<view_.top(p,features::Surface::ocean) ? .7f : .9f;
            if (random_.next_float()<chance) put(p,m_.track[bearing_&1]);
        }
    }
public:
    Shaft(Window& view,const Piece& piece,const Supplies& m,gameplay::RandomSequence& random)
        : view_(view),piece_(piece),part_(*piece.mine),m_(m),wood_(m.wood[part_.mesa]),random_(random),
          bearing_(static_cast<unsigned>(piece.rotation)) {}

    void build() {
        if (flooded()) return;
        switch (part_.kind) {
        case chamber: room(); break;
        case passage: passageway(); break;
        case crossing: junction(); break;
        case stairs: descent(); break;
        }
        join_posts();
    }
};
} // namespace

FlatMines flat_mineshafts(const contracts::VersionBundle& version, std::uint64_t seed,
                           std::span<const gameplay::BlockState> layers) {
    return flat_masonry<Supplies,3>(version,seed,layers,
        [](Window& view,const Piece& piece,const Supplies& materials,gameplay::RandomSequence& random) {
            Shaft(view,piece,materials,random).build();
        });
}

Terrain::Handle mineshafts(const VersionBundle& version,Terrain::Handle ground,const BiomeMap& biomes,
                            std::uint64_t seed,TrialPlan plan) {
    return masonry_pass<Supplies,3>(version,std::move(ground),biomes,seed,std::move(plan),
        [](Window& view,const Piece& piece,const Supplies& materials,gameplay::RandomSequence& random) {
            Shaft(view,piece,materials,random).build();
        },true);
}
} // namespace circuit::server::jigsaw
