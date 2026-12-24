// SPDX-License-Identifier: AGPL-3.0-only
#include "portal_blocks.hpp"
#include "structure_json.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/rules.hpp>
#include <circuit/gameplay/decoration_random.hpp>
#include <bit>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using gameplay::BlockState;
using gameplay::DeferredLoot;
using gameplay::Terrain;
using gameplay::RandomSequence;
using structure_json::bad;
namespace draw = gameplay::decoration;
namespace registry = gameplay::registry;

bool water(BlockState value) {
    const auto fluid = gameplay::fluid_state(value);
    return fluid && (fluid->first == "water" || fluid->first == "flowing_water");
}

std::string_view name_of(BlockState value) {
    const auto raw = gameplay::physics::registry_state_of(value);
    const auto key = raw ? registry::block_of(*raw) : std::nullopt;
    if (!key) bad("invalid material under a ruined portal");
    return registry::game_name(*key);
}

bool protected_block(BlockState value) {
    const auto raw = gameplay::physics::registry_state_of(value);
    if (!raw || !registry::block_entity_type(*raw).empty()) return true;
    const auto name = name_of(value);
    return name == "bedrock" || name == "end_portal_frame" || name == "reinforced_deepslate" ||
           name == "barrier" || name == "structure_void";
}

double fraction(RandomSequence& source) {
    const auto hi = source.next_long() >> 38;
    const auto lo = source.next_long() >> 37;
    return static_cast<double>((hi << 27) + lo) * 0x1p-53;
}

// A portal can touch cells across the edge even when its saved piece
// does not. Compute the whole decoration against the preceding terrain
// layer. Clip only the final output, including duplicated rock drips.
class Window {
    const Terrain& ground_;
    ChunkPos target_;
    const Terrain::Cells& incoming_;
    std::map<ChunkPos,Terrain::Cells> neighbours_;
    SurfaceEdits edits_;
    std::size_t& budget_;

    const Terrain::Cells& column(ChunkPos key) {
        if (key == target_) return incoming_;
        auto [it,first] = neighbours_.try_emplace(key);
        if (first) {
            if (neighbours_.size() > 24) bad("portal outside the decoration window");
            it->second = ground_.column(key);
        }
        return it->second;
    }

public:
    Window(const Terrain& source, ChunkPos target, const Terrain::Cells& incoming, std::size_t& budget)
        : ground_(source), target_(target), incoming_(incoming), budget_(budget) {}

    void charge(std::size_t work) {
        if (work > budget_) bad("excessive portal decoration work");
        budget_ -= work;
    }
    bool valid(BlockPos p) const {
        return within_border(p) && ground_.shape().contains_y(p.y);
    }
    BlockState at(BlockPos p) {
        if (!valid(p)) return {};
        if (const auto it = edits_.find(p); it != edits_.end()) return it->second.state;
        const auto& values = column(chunk_of(p));
        const auto i = (p.y-ground_.shape().min_y)*256 + (p.z&15)*16 + (p.x&15);
        return ground_.palette()[values.at(i)];
    }
    int surface(int x, int z, bool ocean) {
        const auto& values = column({x >> 4,z >> 4});
        const auto shape = ground_.shape();
        const int cell = (z&15)*16 + (x&15);
        // Use the terrain before this step. Read no runtime blocks or
        // generated actors, even when a neighbour is already resident.
        for (int n = shape.height - 1; n >= 0; --n) {
            const auto value = ground_.palette()[values.at(n*256 + cell)];
            if (value.is_air()) continue;
            if (ocean) {
                const auto raw = gameplay::physics::registry_state_of(value);
                if (!raw || !registry::motion_blocking(*raw) || value.is(gameplay::BlockType::water) ||
                    gameplay::is_lava(value)) continue;
            }
            return shape.min_y + n;
        }
        return shape.min_y - 1;
    }
    void put(BlockPos p, BlockState value, DeferredLoot loot = {}) {
        if (!valid(p)) return;
        edits_.insert_or_assign(p,SurfaceEdit{value,std::move(loot)});
    }
    void flush(SurfaceEdits& output) {
        for (auto& [p,edit] : edits_) {
            if (chunk_of(p) != target_) continue;
            const auto older = output.find(p);
            if (older != output.end() && (older->second.loot || older->second.object))
                bad("a portal would destroy another generated object");
            output.insert_or_assign(p,std::move(edit));
        }
    }
};

struct Paint {
    Window& terrain;
    const PortalPaint& colors;
    const Piece& piece;
    RandomSequence& source;
    const PortalSetup& option;
    BlockState rock, magma;

    void template_cells() {
        const auto& asset = *piece.element->portal;
        terrain.charge(asset.cells.size());
        for (const auto& cell : asset.cells) {
            const auto p = portal_cell(piece,cell.offset);
            const auto current = terrain.at(p);
            if (protected_block(current)) continue;
            const auto& paint = asset.materials.at(cell.slot);
            if (!piece.portal.pocket && !cell.final_state && paint.states.front().is_air()) continue;
            const auto value = colors.paint(piece,cell,p,water(current));
            DeferredLoot loot;
            if (paint.chest) {
                const auto key = std::bit_cast<std::int64_t>(draw::long_word(source));
                if (key == 0) bad("unseeded generated portal chest");
                loot = {DeferredLoot::Table::named,key,"minecraft:chests/ruined_portal"};
            }
            terrain.put(p,value,std::move(loot));
        }
    }

    void leaves(BlockPos p) {
        if (source.next_float() >= .5f || terrain.at(p) != rock) return;
        const auto next = p.relative(Direction::up);
        if (terrain.at(next).is_air()) terrain.put(next,colors.get("jungle_leaves"));
    }
    void mineral(BlockPos p) {
        const bool hot = !piece.portal.cold && source.next_float() < .07f;
        if (!protected_block(terrain.at(p))) terrain.put(p, hot ? magma : rock);
    }
    void drip(BlockPos p) {
        for (int n = 1; n <= 9; ++n) {
            if (n > 1 && source.next_float() >= .5f) break;
            --p.y;
            mineral(p);
        }
    }
    void cover() {
        // The observed radii are Manhattan distances. A smaller piece
        // can lose outer rings, but a bounded draw of one still advances
        // the decoration stream of the centre column.
        constexpr double chance[]{1,1,1,1,1,1,1,.9,.9,.8,.7,.6,.4,.2};
        const auto center = portal_center(piece.box);
        const auto size = piece.element->portal->size;
        const auto shift = draw::draw(source,std::max(1,8-(size.x+size.z)/4));
        const auto mode = option.placement;
        const auto ocean = mode == PortalPlacement::ocean;
        const auto exposed = ocean || mode == PortalPlacement::surface;
        terrain.charge(29 * 29 * 10);
        for (int dx = -13; dx <= 13; ++dx) for (int dz = -13; dz <= 13; ++dz) {
            const auto ring = std::abs(dx) + std::abs(dz) + shift;
            if (ring >= std::size(chance) || fraction(source) >= chance[ring]) continue;
            auto p = center;
            p.x += dx;
            p.z += dz;
            if (!terrain.valid(p)) continue;
            const auto top = terrain.surface(p.x,p.z,ocean);
            p.y = exposed ? top : std::min(top,center.y);
            if (std::abs(p.y-center.y) > 3 || !terrain.valid(p)) continue;
            const auto prior = terrain.at(p);
            if (prior.is_air() || prior.is(gameplay::BlockType::obsidian) || protected_block(prior) ||
                (mode != PortalPlacement::nether && gameplay::is_lava(prior))) continue;
            mineral(p);
            if (option.overgrown) leaves(p);
            drip(p);
        }
        const auto& [a,b] = piece.box;
        for (int x = a.x+1; x < b.x; ++x) for (int z = a.z+1; z < b.z; ++z) {
            const BlockPos p{x,a.y,z};
            if (terrain.at(p) == rock) drip(p);
        }
    }
    void foliage() {
        if (!option.vines && !option.overgrown) return;
        constexpr Direction dir[]{Direction::north,Direction::east,Direction::south,Direction::west};
        constexpr std::string_view back[]{"south","west","north","east"};
        const auto& [lo,hi] = piece.box;
        terrain.charge((hi.x-lo.x+1)*(hi.y-lo.y+1)*(hi.z-lo.z+1));
        for (int z = lo.z; z <= hi.z; ++z) for (int y = lo.y; y <= hi.y; ++y)
            for (int x = lo.x; x <= hi.x; ++x) {
                const BlockPos p{x,y,z};
                const auto base = terrain.at(p);
                if (option.vines && !base.is_air() && name_of(base) != "vine") {
                    const auto turn = draw::draw(source,4);
                    const auto next = p.relative(dir[turn]);
                    const auto raw = gameplay::physics::registry_state_of(base);
                    if (raw && registry::face_covered(*raw,dir[turn]) && terrain.at(next).is_air())
                        terrain.put(next,colors.get(back[turn]));
                }
                if (option.overgrown) leaves(p);
            }
    }
};
} // namespace

void portal_blocks(const PortalPaint& colors, std::uint64_t seed, ChunkPos target,
                   const Terrain& ground, const Terrain::Cells& incoming,
                   std::span<const ShipSlice> group, SurfaceEdits& output, std::size_t& budget) {
    Window terrain(ground,target,incoming,budget);
    const auto factors = draw::weights(seed);
    std::optional<ChunkPos> previous;
    RandomSequence sequence;
    for (const auto& slice : group) {
        const auto center = chunk_of(portal_center(slice.piece.box));
        if (center != previous) {
            previous = center;
            sequence = draw::stream(seed,factors,center.x,center.z,4,slice.ordinal);
        }
        Paint paint{terrain,colors,slice.piece,sequence,*slice.piece.portal.setup,
                    colors.get("netherrack"),colors.get("magma_block")};
        paint.template_cells();
        paint.cover();
        paint.foliage();
    }
    terrain.flush(output);
}
} // namespace circuit::server::jigsaw
