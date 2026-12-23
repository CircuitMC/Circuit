// SPDX-License-Identifier: AGPL-3.0-only
#include "portal_paint.hpp"
#include "structure_json.hpp"
#include "terrain_noise.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/physics.hpp>
#include <bit>
#include <set>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using structure_json::bad;
using gameplay::BlockState;
namespace registry = gameplay::registry;

BlockState state(std::string_view release, std::string_view name, std::span<const registry::Property> fields = {}) {
    const auto id = registry::find_block(release,name);
    const auto raw = id ? registry::state_of(*id, fields) : std::nullopt;
    if (!raw) bad("missing portal material variant " + std::string(name));
    const auto value = gameplay::physics::modeled_state_of(*raw).value_or(BlockState::registered(*raw));
    if (gameplay::physics::registry_state_of(value) != raw) bad("unrepresentable portal material");
    return value;
}

std::string_view dark(std::string_view name) {
    if (name == "stone") return "polished_blackstone";
    if (name == "cracked_stone_bricks") return "cracked_polished_blackstone_bricks";
    if (name == "chiseled_stone_bricks") return "chiseled_polished_blackstone";
    if (name == "mossy_stone_bricks" || name == "stone_bricks") return "polished_blackstone_bricks";
    if (name == "stone_brick_stairs" || name == "mossy_stone_brick_stairs") return "polished_blackstone_brick_stairs";
    if (name == "stone_brick_wall" || name == "mossy_stone_brick_wall") return "polished_blackstone_brick_wall";
    if (name == "stone_brick_slab" || name == "mossy_stone_brick_slab") return "polished_blackstone_brick_slab";
    if (name == "iron_bars") return "chain";
    if (name == "smooth_stone_slab" || name == "stone_slab") return "polished_blackstone_slab";
    return {};
}
} // namespace

void PortalPaint::record(State value) {
    const auto raw = gameplay::physics::registry_state_of(value);
    const auto key = raw ? registry::block_of(*raw) : std::nullopt;
    if (!key) bad("unmapped portal output");
    const auto kind = registry::game_name(*key);
    if (!kinds_.emplace(value.raw(),kind).second) return;
    auto props = registry::properties(*raw);
    for (auto& [field,v] : props) {
        if (field != "waterlogged" || v == "true") continue;
        v = "true";
        const auto next = state(release_,kind,props);
        wet_.emplace(value.raw(),next);
        kinds_.emplace(next.raw(),kind);
        break;
    }
}

void PortalPaint::outputs(State value) {
    record(value);
    const auto name = kinds_.at(value.raw());
    if (const auto key = dark(name); !key.empty()) {
        auto props = registry::properties(*gameplay::physics::registry_state_of(value));
        if (key == "chain") props.clear();
        const auto converted = state(release_,key,props);
        record(converted);
        black_.emplace(value.raw(),converted);
    }
    if (name == "stone_brick_stairs" || name == "stone_brick_slab" || name == "stone_brick_wall") {
        const auto props = registry::properties(*gameplay::physics::registry_state_of(value));
        const auto converted = state(release_,"mossy_" + std::string(name),props);
        outputs(converted);
        moss_.emplace(value.raw(),converted);
    }
}

PortalPaint::State PortalPaint::make(std::string_view name) {
    const auto result = state(release_,name);
    outputs(result);
    named_.emplace(name,result);
    return result;
}

PortalPaint::State PortalPaint::get(std::string_view name) const {
    const auto it = named_.find(name);
    if (it == named_.end()) bad("unknown portal variant");
    return it->second;
}

PortalPaint::PortalPaint(const VersionBundle& version, const Catalog& catalog)
    : release_(version.schema.content_release) {
    for (const auto name : {"air","crying_obsidian","netherrack","magma_block","cracked_stone_bricks",
                            "mossy_stone_bricks","stone_brick_slab","mossy_stone_brick_slab","stone_slab","smooth_stone_slab"})
        make(name);
    constexpr const char* sides[]{"north","east","south","west"};
    for (std::size_t green = 0; green < stairs_.size(); ++green) {
        for (unsigned i = 0; i < 8; ++i) {
            const auto name = green ? "mossy_stone_brick_stairs" : "stone_brick_stairs";
            const registry::Property attributes[]{{"facing",sides[i&3]}, {"half",i<4 ? "top" : "bottom"}};
            const auto stair = state(release_,name,attributes);
            outputs(stair);
            stairs_[green][i] = stair;
        }
    }
    if (std::ranges::any_of(catalog.scripts,[](const auto& pair) {
            return pair.second.portal && std::ranges::any_of(pair.second.portal->choices,&PortalSetup::overgrown);
        })) {
        const registry::Property persistent[]{{"persistent","true"}};
        const auto leaves = state(release_,"jungle_leaves",persistent);
        record(leaves);
        named_.emplace("jungle_leaves",leaves);
    }
    if (std::ranges::any_of(catalog.scripts,[](const auto& pair) {
            return pair.second.portal && std::ranges::any_of(pair.second.portal->choices,&PortalSetup::vines);
        })) {
        for (const auto side : sides) {
            const registry::Property attached[]{{side,"true"}};
            const auto vine = state(release_,"vine",attached);
            record(vine);
            named_.emplace(side,vine);
        }
    }
    std::set<const PortalPattern*> seen;
    for (const auto& [id,script] : catalog.scripts) if (script.portal)
        for (const auto& entry : script.pool->entries) if (seen.insert(entry.portal.get()).second)
            for (const auto& paint : entry.portal->materials)
                for (const auto value : paint.states) outputs(value);
}

void PortalPaint::visit(const std::function<void(State)>& add) const {
    for (const auto& [key,name] : kinds_) add(*State::decode(key));
}

PortalPaint::State PortalPaint::paint(const Piece& piece, const PortalPattern::Cell& cell,
                                     BlockPos at, bool wet) const {
    const auto& material = piece.element->portal->materials.at(cell.slot);
    const auto& setup = *piece.portal.setup;
    const auto turn = static_cast<unsigned>(piece.rotation);
    auto value = material.states[turn + (piece.portal.mirror ? 4 : 0)];
    const auto name = kinds_.at(value.raw());
    const auto key = std::bit_cast<std::int64_t>(terrain_position_seed(at.x,at.y,at.z));
    gameplay::LevelRandom random(key);
    const auto odds = random.next_float();
    if (name == "gold_block" && odds < .3f) value = get("air");
    else if (name == "lava") {
        if (piece.portal.cold) value = get("netherrack");
        else if (setup.placement == PortalPlacement::ocean || odds < .2f) value = get("magma_block");
    } else if (name == "netherrack" && !piece.portal.cold && odds < .07f) value = get("magma_block");
    else if (name == "obsidian" && odds < .15f) value = get("crying_obsidian");
    else if (name == "stone" || name == "stone_bricks" || name == "chiseled_stone_bricks") {
        if (odds < .5f) {
            const auto stair = [&](unsigned green) {
                auto dir = static_cast<unsigned>(random.next_int(4));
                if (piece.portal.mirror && (dir & 1)) dir = 4 - dir;
                const auto half = static_cast<unsigned>(random.next_int(2));
                return stairs_[green][((dir + turn) & 3) + 4 * half];
            };
            const auto dry = stair(0);
            const auto moss = stair(1);
            const bool green = random.next_float() < setup.moss;
            if (random.next_int(2)) value = green ? moss : dry;
            else value = get(green ? "mossy_stone_bricks" : "cracked_stone_bricks");
        }
    } else if (name == "stone_brick_stairs" && odds < .5f) {
        const bool green = random.next_float() < setup.moss;
        if (random.next_int(2)) value = get(green ? "mossy_stone_brick_slab" : "stone_brick_slab");
        else value = green ? moss_.at(value.raw()) : get("stone_slab");
    } else if (name.ends_with("_slab") && odds < setup.moss) value = get("mossy_stone_brick_slab");
    else if (name == "stone_brick_wall" && odds < setup.moss) value = moss_.at(value.raw());
    if (setup.blackstone)
        if (const auto it = black_.find(value.raw()); it != black_.end()) value = it->second;
    if (wet)
        if (const auto it = wet_.find(value.raw()); it != wet_.end()) value = it->second;
    return value;
}
} // namespace circuit::server::jigsaw
