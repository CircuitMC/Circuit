// SPDX-License-Identifier: AGPL-3.0-only
#include "block_tools.hpp"
#include "internal.hpp"
#include "criteria.hpp"
#include "item_wear.hpp"
#include "sensor.hpp"
#include "statistics.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/survival.hpp>
#include <algorithm>
#include <string>
#include <string_view>

namespace circuit::gameplay::detail {
namespace {
using contracts::ToolUse;

std::optional<ToolChange> wood(const contracts::VersionBundle& bundle, BlockState state, std::string_view name) {
    if (name.starts_with("stripped_")) return {};
    if (!name.ends_with("_log") && !name.ends_with("_wood") && !name.ends_with("_stem") &&
        !name.ends_with("_hyphae") && name != "bamboo_block") return {};
    const auto stripped = registry::find_block(bundle.schema.content_release, "stripped_" + std::string(name));
    if (!stripped) return {};
    const auto next = registry::state_of(*stripped, registry::properties(state.registry_state()));
    if (!next) return {};
    return ToolChange{BlockState::registered(*next), ToolUse::strip};
}

std::optional<ToolChange> extinguish(BlockState state) {
    const auto id = state.registry_state();
    auto properties = registry::properties(id);
    for (auto& [key, value] : properties) {
        if (key != "lit" || value != "true") continue;
        value = "false";
        const auto next = registry::state_of(*registry::block_of(id), properties);
        if (next) return ToolChange{BlockState::registered(*next), ToolUse::extinguish};
    }
    return {};
}

// Hanging roots leave the clicked face. The other coordinates vary
// within its middle half. Item position is measured at the bottom.
void roots(RuleContext& ctx, BlockPos pos, Direction face) {
    if (!ctx.game_rule("doTileDrops")) return;
    const auto side = contracts::offset(face);
    const auto position = [&](int axis) {
        return axis ? .5 + .625 * axis : .25 + .5 * ctx.random_double();
    };
    const auto speed = [&](int axis) {
        return axis ? .1 * axis : ctx.random_double() * .2 - .1;
    };
    Entity item;
    item.position = {pos.x + position(side.dx), pos.y + position(side.dy) - .125, pos.z + position(side.dz)};
    item.velocity = {speed(side.dx), side.dy ? .1 + .1 * side.dy : .1 * ctx.random_double(), speed(side.dz)};
    item.item().stack = {items::hanging_roots, 1};
    item.item().pickup_delay = 10;
    record_spawn(ctx, ctx.spawn_entity(item), item);
}

bool wears(const contracts::PlayerUse& use, const ItemStack& stack, const GameData* data) {
    if (use.spared || !item_wear::limit(stack)) return false;
    return !use.wear_stream || !spares_durability(stack, data, *use.wear_stream);
}
} // namespace

std::optional<ToolChange> block_tool(RuleContext& ctx, const contracts::PlayerUse& use,
                                     const PlayerInventory& inv, BlockState state) {
    const auto& held = inv.slots[use.slot];
    if (held.empty()) return {};
    const auto* info = items::info(held.item);
    if (!info) return {};
    if (held.item == items::honeycomb) return copper_tool(ctx.bundle(), state, true);
    const auto tool = info->name;
    const bool hoe = tool.ends_with("_hoe");
    const bool shovel = tool.ends_with("_shovel");
    const bool axe = tool.ends_with("_axe");
    if (!(hoe || shovel || axe)) return {};
    if (axe) {
        if (use.slot != contracts::offhand_slot && !use.sneaking &&
            inv.slots[contracts::offhand_slot].item == items::shield) return {};
        if (auto change = copper_tool(ctx.bundle(), state, false)) return change;
    }
    if (!state.is(BlockType::other)) return {};
    const auto id = registry::block_of(state.registry_state());
    if (!id) return {};
    const auto name = registry::game_name(*id);
    if (axe) return wood(ctx.bundle(), state, name);
    const auto soil = [&](std::string_view target, bool drops = false) -> std::optional<ToolChange> {
        const auto block = registry::find_block(ctx.bundle().schema.content_release, target);
        if (!block) return {};
        return ToolChange{BlockState::registered(registry::block(*block).default_state),
                          hoe ? ToolUse::till : ToolUse::flatten, drops};
    };
    if (hoe && name == "rooted_dirt") return soil("dirt", true);
    if (use.face == Direction::down) return {};
    if (shovel && (name == "campfire" || name == "soul_campfire")) return extinguish(state);
    const auto above = use.pos.relative(Direction::up);
    if (ctx.world().contains_y(above.y) && !ctx.block(above).is_air()) return {};
    if (hoe) {
        if (name == "coarse_dirt") return soil("dirt");
        if (name == "dirt" || name == "grass_block" || name == "dirt_path") return soil("farmland");
    } else if (name == "dirt" || name == "grass_block" || name == "rooted_dirt" || name == "coarse_dirt" ||
               name == "podzol" || name == "mycelium") {
        return soil("dirt_path");
    }
    return {};
}

void use_block_tool(RuleContext& ctx, const contracts::PlayerUse& use, ToolChange change) {
    auto& inv = ctx.player(use.player);
    auto& stack = inv.slots[use.slot];
    const bool consume = change.action == ToolUse::wax_on;
    const bool damage = use.survival && !consume && wears(use, stack, ctx.data());
    const bool broken = damage && stack.damage >= items::max_damage(stack) - 1;
    const contracts::ToolUseEvent event{change.action, use.slot, broken};
    ctx.record(TraceKind::tool_use, use.pos, use.player.hi, use.player.lo, event.payload());
    // progress/statistics covers these changes independently of mining.
    if (use.survival && (consume || change.action == ToolUse::strip || change.action == ToolUse::till ||
                         change.action == ToolUse::flatten))
        statistics::item(ctx, inv, statistics::used, stack.item);
    if (use.survival && (consume || damage)) {
        if (consume) {
            if (--stack.count == 0) stack = {};
            record_slot(ctx, inv, use.slot);
        } else criteria::wear_slot(ctx, inv, use.slot);
    }
    set_block(ctx, use.pos, change.state);
    vibration::block(ctx, vibration::Event::block_change, use.pos, use.player);
    if (change.drops_roots) roots(ctx, use.pos, use.face);
}

} // namespace circuit::gameplay::detail
