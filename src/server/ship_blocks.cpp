// SPDX-License-Identifier: AGPL-3.0-only
#include "excavation_data.hpp"
#include "generation_guard.hpp"
#include "structure_igloo.hpp"
#include "portal_blocks.hpp"
#include "structure_json.hpp"
#include "terrain_noise.hpp"
#include <circuit/protocol/nbt.hpp>
#include <bit>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/rules.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <mutex>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using gameplay::BlockState;
using gameplay::DeferredLoot;
using gameplay::Terrain;
using structure_json::bad;
namespace registry = gameplay::registry;

using Edit = SurfaceEdit;
using Row = SurfaceEdits;
using Handle = std::shared_ptr<const Row>;
constexpr std::array sides{Direction::north, Direction::east, Direction::south, Direction::west};
constexpr std::array<std::string_view, 4> names{"north", "east", "south", "west"};

enum class Joint { fixed, fence, stairs };
Joint joint(BlockState state) {
    if (!state.is(gameplay::BlockType::other)) return Joint::fixed;
    const auto key = registry::block_of(state.registry_state());
    if (!key) bad("invalid ship material");
    const auto name = registry::game_name(*key);
    if (name.ends_with("_fence") || name == "iron_bars") return Joint::fence;
    if (name.ends_with("_stairs")) return Joint::stairs;
    return Joint::fixed;
}

BlockState join(Joint type, BlockState state, const std::array<BlockState, 4>& around) {
    if (type == Joint::stairs) return gameplay::stairs_with_neighbors(state, around);
    const auto key = registry::block_of(state.registry_state());
    auto properties = registry::properties(state.registry_state());
    for (auto& [name, value] : properties)
        for (std::size_t n = 0; n < sides.size(); ++n)
            if (name == names[n]) value = gameplay::connector_joins(state, around[n], sides[n]) ? "true" : "false";
    const auto raw = registry::state_of(*key, properties);
    if (!raw) bad("unrepresentable ship fence");
    return BlockState::registered(*raw);
}

Edit archaeology(BlockState state, BlockPos pos, bool cold) {
    gameplay::LevelRandom draw(std::bit_cast<std::int64_t>(terrain_position_seed(pos.x, pos.y, pos.z)));
    const auto seed = draw.next_long();
    auto object = std::make_shared<gameplay::BlockEntity>(
        buried(cold ? "minecraft:archaeology/ocean_ruin_cold" : "minecraft:archaeology/ocean_ruin_warm", seed));
    return {state, {}, std::move(object)};
}

class ShipBlocks {
    const Terrain::Handle base_;
    const ShipPlan plan_;
    const int bottom_;
    BlockState snow_{};
    std::array<BlockState, 2> brush_{};
    const std::uint64_t seed_;
    std::optional<PortalPaint> portals_;
    std::map<std::uint32_t, Terrain::MaterialId> slots_;
    struct Memo {
        ChunkPos pos;
        Handle row;
    };
    mutable std::mutex lock_;
    mutable std::array<Memo, 32> memo_{};

    std::size_t index(BlockPos p) const noexcept {
        return (p.y - bottom_) * 256 + (p.z & 15) * 16 + (p.x & 15);
    }
    BlockState at(const Terrain::Cells& cells, BlockPos p) const {
        return base_->palette()[cells.at(index(p))];
    }

    // Project the template against the terrain entering this step. Look
    // up the final state of a prior overlapping slice before immersing
    // the next one. Ship markers are omitted. Igloo markers carve air.
    Handle raw(ChunkPos pos, const Terrain::Cells* incoming) const {
        auto& slot = memo_[(static_cast<unsigned>(pos.x) ^ static_cast<unsigned>(pos.z) * 7u) & 31u];
        {
            const std::lock_guard guard(lock_);
            if (slot.row && slot.pos == pos) return slot.row;
        }
        auto edits = std::make_shared<Row>();
        const auto slices = plan_(pos);
        Terrain::Cells own;
        if (!slices.empty() && !incoming) {
            own = base_->column(pos);
            incoming = &own;
        }
        std::size_t budget = 1u << 20;
        auto remaining = std::span(slices);
        while (!remaining.empty()) {
            const auto& slice = remaining.front();
            if (slice.piece.element->portal) {
                std::size_t count = 1;
                while (count < remaining.size() && remaining[count].ordinal == slice.ordinal) ++count;
                portal_blocks(*portals_,seed_,pos,*base_,*incoming,remaining.first(count),*edits,budget);
                remaining = remaining.subspan(count);
                continue;
            }
            remaining = remaining.subspan(1);
            if (slice.reference_only) continue;
            const auto layer = slice.piece.element->ruin;
            const auto& hull = *slice.piece.element->hull;
            const auto& materials = hull.palettes.at(slice.palette);
            std::size_t next{};
            for (std::size_t i = 0; i < hull.cells.size(); ++i) {
                const auto& cell = hull.cells[i];
                const auto p = ship_cell(slice.piece, cell.offset);
                if (chunk_of(p) != pos || !base_->shape().contains_y(p.y)) continue;
                const auto old = edits->find(p);
                const auto prior = old == edits->end() ? at(*incoming, p) : old->second.state;
                const auto fluid = gameplay::fluid_state(prior);
                const auto wet = fluid && (fluid->first == "water" || fluid->first == "flowing_water");
                if (layer) {
                    if (cell.action == Hull::Action::chest) {
                        const auto table = layer.large ? "minecraft:chests/underwater_ruin_big"
                                                       : "minecraft:chests/underwater_ruin_small";
                        const auto box = gameplay::blocks::chest().with_flag(wet);
                        edits->insert_or_assign(p, Edit{box, {DeferredLoot::Table::named, slice.loot.at(next++), table}});
                        continue;
                    }
                    if (cell.action == Hull::Action::drowned) {
                        edits->insert_or_assign(p, Edit{wet ? gameplay::blocks::water_source() : BlockState{}, {}});
                        continue;
                    }
                    const auto decision = slice.ruin_cells.at(i);
                    if (decision == ShipSlice::RuinCell::skip) continue;
                    if (decision == ShipSlice::RuinCell::brush) {
                        edits->insert_or_assign(p, archaeology(brush_[layer.cold], p, layer.cold));
                        continue;
                    }
                }
                const auto orientation = static_cast<unsigned>(slice.piece.rotation) + (wet ? 4 : 0);
                const auto state = materials.at(cell.state).states.at(orientation);
                DeferredLoot loot;
                if (!cell.loot.empty()) loot = {DeferredLoot::Table::named, slice.loot.at(next++), cell.loot};
                edits->insert_or_assign(p, Edit{state, std::move(loot), cell.object});
            }
            if (next != slice.loot.size()) bad("unclaimed surface chest seed");
            if (slice.piece.element->igloo == IglooPart::roof) {
                const auto lid = igloo_cell(slice.piece, {3, 0, 5});
                const auto under = lid.relative(Direction::down);
                if (chunk_of(lid) != pos || !base_->shape().contains_y(lid.y) ||
                    !base_->shape().contains_y(under.y)) continue;
                const auto it = edits->find(under);
                const auto support = it != edits->end() ? it->second.state : at(*incoming, under);
                if (support.is_air()) continue;
                const auto raw = gameplay::physics::registry_state_of(support);
                const auto block = raw ? registry::block_of(*raw) : std::nullopt;
                if (block && registry::game_name(*block) == "ladder") continue;
                if (const auto other = edits->find(lid); other != edits->end() &&
                    (other->second.object || other->second.loot)) bad("igloo entrance covers a container");
                edits->insert_or_assign(lid, Edit{snow_, {}});
            }
        }
        if (edits->size() <= 4096) {
            const std::lock_guard guard(lock_);
            slot = {pos, edits};
        }
        return edits;
    }

public:
    ShipBlocks(const VersionBundle& version, Terrain::Handle base, ShipPlan plan,
               const Catalog& catalog, std::vector<BlockState>& palette, std::uint64_t seed)
        : base_(std::move(base)), plan_(std::move(plan)), bottom_(base_->shape().min_y), seed_(seed) {
        for (std::size_t i = 0; i < palette.size(); ++i)
            slots_.emplace(palette[i].raw(), static_cast<Terrain::MaterialId>(i));
        const auto add = [&](BlockState state) {
            if (slots_.contains(state.raw())) return;
            if (palette.size() >= Terrain::material_limit) bad("ship material palette exhausted");
            slots_.emplace(state.raw(), static_cast<Terrain::MaterialId>(palette.size()));
            palette.push_back(state);
        };
        for (const auto& [key, script] : catalog.scripts) if (script.ruin) {
            const bool cold = script.ruin->cold;
            const auto type = registry::find_block(version.schema.content_release,
                cold ? "minecraft:suspicious_gravel" : "minecraft:suspicious_sand");
            if (!type) bad("unavailable ocean ruin brushable block");
            const auto raw = registry::block(*type).default_state;
            if (registry::block_entity_type(raw) != "brushable_block") bad("unknown ocean ruin block entity");
            brush_[cold] = BlockState::registered(raw);
            add(brush_[cold]);
            add(gameplay::blocks::chest());
            add(gameplay::blocks::chest().with_flag(true));
            add(gameplay::blocks::water_source());
            add(BlockState{});
        }
        std::set<const Hull*> seen;
        std::set<std::uint32_t> joints;
        for (const auto& [key, script] : catalog.scripts) if (script.igloo) {
            const auto snow = registry::find_block(version.schema.content_release, "minecraft:snow_block");
            if (!snow) bad("missing snow block");
            const auto raw = registry::block(*snow).default_state;
            snow_ = gameplay::physics::modeled_state_of(raw).value_or(BlockState::registered(raw));
            add(snow_);
            add(BlockState{});
            break;
        }
        if (std::ranges::any_of(catalog.scripts,[](const auto& pair) { return bool(pair.second.portal); })) {
            portals_.emplace(version,catalog);
            portals_->visit([&](BlockState value) {
                add(value);
                if (joint(value) != Joint::fixed)
                    joints.emplace(*registry::block_of(value.registry_state()));
            });
        }
        for (const auto& [key, script] : catalog.scripts) if (script.sliced() && !script.portal)
            for (const auto& item : script.pool->entries) if (seen.emplace(item.hull.get()).second)
                for (const auto& variant : item.hull->palettes)
                    for (const auto& material : variant) if (!material.marker)
                        for (const auto state : material.states) {
                            add(state);
                            if (joint(state) != Joint::fixed)
                                joints.emplace(*registry::block_of(state.registry_state()));
                        }
        for (auto key : joints) {
            const auto info = registry::block(key);
            for (std::uint32_t i = 0; i < info.state_count; ++i)
                add(BlockState::registered(info.first_state + i));
        }
    }

    Terrain::Cells column(ChunkPos pos) const {
        auto cells = base_->column(pos);
        const auto row = raw(pos, &cells);
        // Read adjacent slices without recursively asking them to shape
        // their own neighbours. The window is at most five columns.
        struct Neighbour {
            Terrain::Cells cells;
            Handle row;
        };
        std::map<ChunkPos, Neighbour> neighbours;
        const auto beside = [&](BlockPos p) -> BlockState {
            if (!within_border(p)) return {};
            const auto side = chunk_of(p);
            if (side == pos) {
                const auto it = row->find(p);
                return it == row->end() ? at(cells, p) : it->second.state;
            }
            auto& neighbour = neighbours[side];
            if (!neighbour.row) {
                neighbour.cells = base_->column(side);
                neighbour.row = raw(side, &neighbour.cells);
            }
            const auto it = neighbour.row->find(p);
            return it == neighbour.row->end() ? at(neighbour.cells, p) : it->second.state;
        };
        for (const auto& [p, edit] : *row) {
            auto state = edit.state;
            if (const auto type = joint(state); type != Joint::fixed) {
                std::array<BlockState, 4> around{};
                for (std::size_t n = 0; n < sides.size(); ++n) around[n] = beside(p.relative(sides[n]));
                state = join(type, state, around);
            }
            cells.at(index(p)) = slots_.at(state.raw());
        }
        return cells;
    }

    void populate(ChunkPos pos, Terrain::BlockEntities& objects) const {
        const auto row = raw(pos, nullptr);
        for (const auto& [p, edit] : *row) {
            objects.erase(p);
            if (edit.object) {
                objects.emplace(p, *edit.object);
                continue;
            }
            if (!edit.loot) continue;
            gameplay::BlockEntity box{};
            box.kind = gameplay::BlockType::chest;
            box.slots.resize(27);
            box.loot = edit.loot;
            objects.emplace(p, std::move(box));
        }
    }
};
} // namespace

Terrain::Handle ships(const VersionBundle& version, const Catalog& catalog, Terrain::Handle ground, ShipPlan plan,
                      Terrain::InitialEntities actors, std::uint64_t seed) {
    std::vector<BlockState> palette(ground->palette().begin(), ground->palette().end());
    const auto layer = std::make_shared<ShipBlocks>(version, ground, std::move(plan), catalog, palette, seed);
    return guarded_features(version, std::move(ground), std::move(palette),
        [layer](ChunkPos pos) { return layer->column(pos); }, {},
        [layer](ChunkPos pos, Terrain::BlockEntities& boxes) { layer->populate(pos, boxes); },
        std::move(actors));
}
} // namespace circuit::server::jigsaw
