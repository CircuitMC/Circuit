// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_stronghold.hpp"
#include "structure_fortress.hpp"
#include "feature_program.hpp"
#include "structure_json.hpp"
#include "masonry_pass.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/decoration_random.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <bit>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using gameplay::Terrain;
using features::Slot;
using features::Window;
using structure_json::bad;
namespace draw = gameplay::decoration;
using enum Passage;

struct Stone {
    static constexpr std::string_view part = "stronghold";
    Slot brick, moss, cracked, infested, air, wood, book, web, bars, slab, cobble,
         flame, lava, water, cage, portal;
    std::array<Slot,4> stair{}, stair_brick{}, box{}, ladder{}, button{}, light{}, empty{}, set{};
    std::array<std::array<Slot,4>,2> lower{}, upper{};
    explicit Stone(features::Program& program) {
        auto& table = program.materials;
        const auto& release = program.release;
        const auto add = [&](const char* name) { return table.add(release,name); };
        brick = add("minecraft:stone_bricks");
        moss = add("minecraft:mossy_stone_bricks");
        cracked = add("minecraft:cracked_stone_bricks");
        infested = add("minecraft:infested_stone_bricks");
        air = add("minecraft:cave_air");
        wood = add("minecraft:oak_planks");
        book = add("minecraft:bookshelf");
        web = add("minecraft:cobweb");
        bars = add("minecraft:iron_bars");
        slab = add("minecraft:smooth_stone_slab");
        cobble = add("minecraft:cobblestone");
        flame = add("minecraft:torch");
        lava = add("minecraft:lava");
        water = add("minecraft:water");
        cage = table.special(release,"minecraft:spawner");
        portal = table.special(release,"minecraft:end_portal");
        constexpr const char* faces[]{"south","west","north","east"};
        constexpr Direction dirs[]{Direction::south,Direction::west,Direction::north,Direction::east};
        using Field = gameplay::registry::Property;
        for (unsigned i=0; i<4; ++i) {
            const auto facing = Field{"facing",faces[i]};
            const std::array single{facing};
            stair[i] = table.add(release,"minecraft:cobblestone_stairs",single);
            stair_brick[i] = table.add(release,"minecraft:stone_brick_stairs",single);
            box[i] = table.add(gameplay::blocks::chest(dirs[i]),true);
            ladder[i] = table.add(release,"minecraft:ladder",single);
            light[i] = table.add(release,"minecraft:wall_torch",single);
            button[i] = table.add(release,"minecraft:stone_button",std::array{facing,Field{"face","wall"}});
            empty[i] = table.add(release,"minecraft:end_portal_frame",std::array{facing,Field{"eye","false"}});
            set[i] = table.add(release,"minecraft:end_portal_frame",std::array{facing,Field{"eye","true"}});
            for (unsigned metal=0; metal<2; ++metal) {
                const auto type = metal ? "minecraft:iron_door" : "minecraft:oak_door";
                lower[metal][i] = table.add(release,type,std::array{facing,Field{"half","lower"}});
                upper[metal][i] = table.add(release,type,std::array{facing,Field{"half","upper"}});
            }
        }
    }
    Slot worn(float n) const {
        if (n < .2f) return cracked;
        if (n < .5f) return moss;
        return n < .55f ? infested : brick;
    }
};

// A room is drawn only into the requesting column. The local axes follow
// the saved orientation, including the mirror on a west or north exit.
template<class View>
class GalleryPlan {
    View& view_;
    const Piece& piece_;
    const Stone& m_;
    gameplay::RandomSequence& random_;
    const StrongPart& data_;
    const unsigned forward_, backward_, east_, west_;
    const int width_, height_, length_;

    BlockPos at(int x,int y,int z) const { return fortress_point(piece_,x,y,z); }
    bool here(BlockPos p) const { return chunk_of(p) == view_.source; }
    void put(int x,int y,int z,Slot block) {
        const auto p = at(x,y,z);
        if (here(p) && !view_.stamp(p,block)) bad("stronghold cell outside terrain");
    }
    void fill(int x,int y,int z,int u,int v,int w,Slot block) {
        for (int i=x; i<=u; ++i) for (int k=z; k<=w; ++k)
            for (int j=y; j<=v; ++j) put(i,j,k,block);
    }
    void weather(int x,int y,int z,int u,int v,int w) {
        for (int j=y; j<=v; ++j) for (int i=x; i<=u; ++i) for (int k=z; k<=w; ++k)
            put(i,j,k,m_.worn(random_.next_float()));
    }
    void surround() {
        const bool sealed = data_.room == gateway;
        for (int y=0; y<height_; ++y) for (int x=0; x<width_; ++x) for (int z=0; z<length_; ++z) {
            const auto p = at(x,y,z);
            if (!sealed && (!here(p) || view_.at(p).air)) continue;
            const bool wall = !x || !y || !z || x+1==width_ || y+1==height_ || z+1==length_;
            const auto material = wall ? m_.worn(random_.next_float()) : m_.air;
            if (here(p) && !view_.stamp(p,material)) bad("stronghold outside terrain");
        }
    }

    void door(int x,int y,int z,unsigned style) {
        fill(x-1,y,z,x+1,y+2,z,m_.air);
        if (!style) return;
        const auto block = style == 2 ? m_.bars : m_.brick;
        for (int side : {-1,1}) fill(x+side,y,z,x+side,y+2,z,block);
        put(x,y+2,z,block);
        if (style==2) return;
        const bool iron = style == 3;
        put(x,y,z,m_.lower[iron][backward_]);
        put(x,y+1,z,m_.upper[iron][backward_]);
        if (iron) {
            put(x+1,y+1,z+1,m_.button[forward_]);
            put(x+1,y+1,z-1,m_.button[backward_]);
        }
    }
    void side(bool positive,int z,int y=1) {
        const int x = positive ? width_-1 : 0;
        fill(x,y,z-1,x,y+2,z+1,m_.air);
    }

    void chest(int x,int y,int z,const char* table,unsigned facing) {
        const auto p = at(x,y,z);
        if (!here(p)) return;
        gameplay::BlockEntity object{};
        object.kind = gameplay::BlockType::chest;
        object.slots.resize(27);
        const auto seed = std::bit_cast<std::int64_t>(draw::long_word(random_));
        if (!seed) bad("unrepresentable stronghold loot seed");
        object.loot = {gameplay::DeferredLoot::Table::named,seed,table};
        if (!view_.install(p,m_.box[facing],std::move(object))) bad("invalid stronghold chest");
    }
    void path() {
        door(2,1,0,data_.door);
        door(2,1,length_-1,0);
        if (data_.room == cache) {
            fill(3,1,2,3,1,4,m_.brick);
            for (int z : {2,4}) put(3,2,z,m_.slab);
            chest(3,2,3,"minecraft:chests/stronghold_corridor",west_);
        } else {
            for (int z : {1,5}) for (int x : {1,3}) {
                if (random_.next_float()<.1f) put(x,2,z,m_.light[x==1 ? east_ : west_]);
            }
            if (data_.detail&1) side(false,3);
            if (data_.detail&2) side(true,3);
        }
    }
    void descent() {
        door(2,7,0,data_.door);
        door(2,1,length_-1,0);
        if (data_.room == ramp) {
            for (int z=1; z<=6; ++z) {
                fill(1,6-z,z,3,6-z,z,m_.stair[backward_]);
                if (z<6) fill(1,5-z,z,3,5-z,z,m_.brick);
            }
            return;
        }
        // A half turn fits the six-block descent inside a 3x3 shaft.
        constexpr int steps[][3]{{2,5,1},{3,4,1},{3,3,2},{3,2,3},{2,1,3}};
        const unsigned facing[]{backward_,west_,backward_,backward_,east_};
        unsigned i{};
        for (const auto& p : steps) {
            fill(p[0],1,p[2],p[0],p[1]-1,p[2],m_.brick);
            put(p[0],p[1],p[2],m_.stair[facing[i++]]);
        }
    }
    void junction() {
        door(5,3,0,data_.door);
        door(6,1,10,0);
        // Only the shell checks the existing stone. The two landings,
        // side supports and lintel draw aging samples even across a seam.
        weather(1,1,1,8,2,3);
        weather(1,4,7,8,4,9);
        for (int x : {1,8}) weather(x,1,2,x,2,9);
        weather(2,8,5,6,8,5);
        fill(4,1,4,7,1,4,m_.stair[backward_]);
        for (int x : {1,2,3,8}) {
            for (int z=4; z<7; ++z) {
                fill(x,1,z,x,z-2,z,m_.brick);
                put(x,z-1,z,m_.stair[forward_]);
            }
        }
        for (unsigned i=0; i<2; ++i) {
            if (data_.detail & (1u<<(2*i))) side(i,2,3);
            if (data_.detail & (2u<<(2*i))) side(i,8,5);
        }
        put(2,5,9,m_.flame);
    }
    void prison() {
        door(2,1,0,data_.door);
        door(2,1,10,0);
        fill(4,1,1,4,3,9,m_.bars);
        fill(5,1,5,7,3,5,m_.brick);
        for (const int z : {1,4,6,9})
            for (int y=1; y<=3; ++y) put(4,y,z,m_.worn(random_.next_float()));
        for (const int z : {2,8}) {
            put(4,1,z,m_.lower[1][west_]);
            put(4,2,z,m_.upper[1][west_]);
        }
    }
    void square() {
        door(5,1,0,data_.door);
        door(5,1,10,0);
        side(true,5);
        side(false,5);
        if (data_.detail==2) {
            fill(1,3,1,9,3,9,m_.wood);
            fill(3,3,3,7,3,7,m_.air);
            for (int x : {2,8}) for (int z : {2,8})
                fill(x,1,z,x,2,z,m_.cobble);
            fill(1,1,3,1,4,3,m_.ladder[east_]);
            put(5,4,2,m_.flame);
            chest(3,4,8,"minecraft:chests/stronghold_crossing",2);
        } else if (data_.detail==1) {
            fill(3,1,3,7,1,7,m_.brick);
            fill(4,1,4,6,1,6,m_.air);
            fill(5,1,5,5,3,5,m_.brick);
            put(5,4,5,m_.water);
        } else if (!data_.detail) {
            fill(5,1,5,5,3,5,m_.brick);
            for (int i=4; i<=6; ++i) {
                put(i,1,4,m_.slab);
                put(i,1,6,m_.slab);
            }
            put(5,4,5,m_.flame);
        }
    }
    void stacks() {
        door(5,1,0,data_.door);
        for (int y=1; y<=4; ++y) for (int x=2; x<=11; ++x) for (int z=1; z<=13; ++z)
            if (random_.next_float() < .07f) put(x,y,z,m_.web);
        for (int x : {1,12}) for (int z=1; z<=13; ++z)
            fill(x,1,z,x,height_-2,z,z%4==1 ? m_.wood : m_.book);
        for (int z : {3,6,9,12}) {
            fill(3,1,z,5,3,z,m_.book);
            fill(8,1,z,10,3,z,m_.book);
            put(5,4,z,m_.flame);
        }
        put(3,2,5,m_.book);
        put(3,4,5,m_.air);
        chest(3,3,5,"minecraft:chests/stronghold_library",2);
        if (!data_.detail) return;
        fill(2,5,1,11,5,13,m_.wood);
        fill(4,5,3,9,5,11,m_.air);
        fill(2,1,2,2,6,2,m_.ladder[east_]);
        fill(11,6,1,11,7,1,m_.ladder[west_]);
        put(12,9,1,m_.air);
        chest(12,8,1,"minecraft:chests/stronghold_library",west_);
    }
    void gate() {
        door(5,1,0,2);
        for (int side : {1,9}) {
            fill(side,1,1,side,1,14,m_.brick);
            fill(side,1,2,side,1,5,m_.lava);
            for (int z=3; z<14; z+=2) fill(side,3,z,side,5,z,m_.bars);
        }
        weather(2,1,7,8,2,13);
        weather(3,1,5,7,1,6);
        fill(4,1,4,6,1,4,m_.stair_brick[forward_]);
        fill(4,2,5,6,2,5,m_.stair_brick[forward_]);
        fill(4,2,6,6,2,6,m_.brick);
        fill(4,2,9,6,2,11,m_.lava);
        bool complete = true;
        const auto rim = [&](int x,int z,unsigned facing) {
            const bool eye = random_.next_float() > .9f;
            complete &= eye;
            put(x,3,z,eye ? m_.set[facing] : m_.empty[facing]);
        };
        for (int x=4; x<=6; ++x) rim(x,8,forward_);
        for (int x=4; x<=6; ++x) rim(x,12,backward_);
        for (int z=9; z<=11; ++z) rim(3,z,east_);
        for (int z=9; z<=11; ++z) rim(7,z,west_);
        if (complete) fill(4,3,9,6,3,11,m_.portal);
        const auto cage = at(5,3,6);
        if (here(cage)) {
            gameplay::BlockEntity object{};
            object.kind = gameplay::BlockType::other;
            object.spawner.emplace(SpawnerMob::silverfish);
            if (!view_.install(cage,m_.cage,std::move(object))) bad("invalid silverfish spawner");
        }
    }
public:
    GalleryPlan(View& view, const Piece& piece, const Stone& materials, gameplay::RandomSequence& stream)
        : view_(view), piece_(piece), m_(materials), random_(stream), data_(*piece.stronghold),
          forward_(static_cast<unsigned>(piece.rotation)), backward_(forward_^2u),
          east_((forward_&1) ? 0 : 3), west_(east_^2u),
          width_(1+((forward_&1) ? piece.box.high.z-piece.box.low.z : piece.box.high.x-piece.box.low.x)),
          height_(1+piece.box.high.y-piece.box.low.y),
          length_(1+((forward_&1) ? piece.box.high.x-piece.box.low.x : piece.box.high.z-piece.box.low.z)) {}

    void build() {
        if (data_.room==link) {
            fill(0,0,0,4,4,length_-1,m_.brick);
            fill(1,1,0,3,3,length_-1,m_.air);
            return;
        }
        surround();
        switch (data_.room) {
        case hall: case cache: path(); break;
        case left: case right:
            door(2,1,0,data_.door);
            side((data_.room==left) == (forward_<2),2);
            break;
        case cells: prison(); break;
        case entrance: case spiral: case ramp: descent(); break;
        case court: square(); break;
        case fork: junction(); break;
        case library: stacks(); break;
        case gateway: gate(); break;
        default: bad("invalid stronghold room");
        }
    }
};
struct FlatWindow {
    ChunkPos source;
    std::span<const gameplay::BlockState> layers;
    int bottom;
    const features::Materials& palette;
    gameplay::StructureBirth& edits;
    unsigned budget{1u<<20};

    struct Cell { bool air; };
    Cell at(BlockPos pos) const {
        if (const auto it=edits.writes.find(pos); it!=edits.writes.end()) return {it->second.is_air()};
        const auto y = static_cast<std::size_t>(pos.y-bottom);
        return {y>=layers.size() || layers[y].is_air()};
    }
    bool stamp(BlockPos pos, Slot block) {
        if (chunk_of(pos)!=source || !budget) return false;
        --budget;
        edits.objects.erase(pos);
        edits.writes.insert_or_assign(pos,palette.states.at(block));
        return true;
    }
    bool install(BlockPos pos, Slot block, const gameplay::BlockEntity& box) {
        if (!stamp(pos,block)) return false;
        gameplay::StructureDevice device;
        if (box.spawner) device.mob = box.spawner->mob;
        else {
            device.table = box.loot.key;
            device.seed = box.loot.seed;
        }
        return device.fits(palette.states.at(block)) && edits.objects.emplace(pos,std::move(device)).second;
    }
};
} // namespace

FlatHolds flat_strongholds(const VersionBundle& version, std::uint64_t seed) {
    features::Program program{};
    program.release = version.schema.content_release;
    auto materials = Stone(program);
    return [seed,factors=draw::weights(seed),bottom=version.world.min_y,
            palette=std::move(program.materials),materials](ChunkPos pos,
            std::span<const gameplay::BlockState> layers,std::span<TrialSlice> parts,
            gameplay::StructureBirth& edits) {
        if (parts.empty()) return;
        order_slices(parts);
        auto random = draw::stream(seed,factors,pos.x,pos.z,4,parts.front().ordinal);
        FlatWindow view{pos,layers,bottom,palette,edits};
        for (const auto& part : parts) GalleryPlan(view,part.piece,materials,random).build();
    };
}

Terrain::Handle strongholds(const VersionBundle& version,Terrain::Handle ground,const BiomeMap& biomes,
                            std::uint64_t seed, TrialPlan plan) {
    return masonry_pass<Stone,4>(version,std::move(ground),biomes,seed,std::move(plan),
        [](Window& view,const Piece& piece,const Stone& materials,gameplay::RandomSequence& stream) {
            GalleryPlan(view,piece,materials,stream).build();
        });
}
} // namespace circuit::server::jigsaw
