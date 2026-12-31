// SPDX-License-Identifier: AGPL-3.0-only
#include "cake.hpp"
#include "statistics.hpp"
#include "sensor.hpp"
#include "internal.hpp"
#include "growth.hpp"
#include "block_items.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <string>

namespace circuit::gameplay::detail::cake {
namespace {
using contracts::CakeUse;
using contracts::CakeUseEvent;
using contracts::ErrorCode;
using contracts::ItemStack;
using contracts::PlayerUse;

std::string_view name_of(BlockState s) {
    if (!s.is(BlockType::other)) return {};
    const auto block = registry::block_of(s.registry_state());
    return block ? registry::game_name(*block) : std::string_view{};
}

bool candle(std::string_view name) { return name == "candle" || name.ends_with("_candle"); }
bool topped(std::string_view name) { return name == "candle_cake" || name.ends_with("_candle_cake"); }

std::string property(BlockState s, std::string_view key) {
    for (const auto& [k, value] : registry::properties(s.registry_state()))
        if (k == key) return value;
    throw std::logic_error("missing cake or candle property");
}
BlockState change(BlockState s, std::string_view key, std::string value) {
    auto properties = registry::properties(s.registry_state());
    for (auto& [k, v] : properties)
        if (k == key) v = std::move(value);
    return BlockState::registered(registry::state_of(*registry::block_of(s.registry_state()), properties).value());
}
BlockState initial(RuleContext& ctx, std::string_view name) {
    const auto block = registry::find_block(ctx.bundle().schema.content_release, name).value();
    return BlockState::registered(registry::block(block).default_state);
}
int count(BlockState s) { return property(s, "candles").front() - '0'; }

void receipt(RuleContext& ctx, const PlayerUse& use, BlockPos pos, CakeUse action) {
    ctx.record(TraceKind::cake_use, pos, use.player.hi, use.player.lo, CakeUseEvent{action, use.slot}.payload());
}
} // namespace

bool active(RuleContext& ctx, const PlayerUse& use, const PlayerInventory& inv) {
    if (!inv.avatar || inv.player != use.player) return false;
    const auto& a = *inv.avatar;
    const auto present = ctx.presence_of(use.player);
    return present && !present->spectator && !a.living.dead && a.living.health > 0 && !a.sleeping_at &&
           !a.awaiting_credits && a.dimension == ctx.dimension() && a.position == present->position &&
           a.held <= 8 && a.held == present->held && a.game_mode <= 2 && use.survival == circuit::survival_like(a.game_mode) &&
           (use.slot == contracts::offhand_slot || use.slot == contracts::hotbar_first + a.held);
}

bool placeable(std::uint32_t block) {
    const auto name = registry::game_name(block);
    return name == "cake" || candle(name);
}

bool stacks(std::uint32_t block, BlockState here, const PlayerUse& use) {
    if (use.sneaking || !here.is(BlockType::other) || registry::block_of(here.registry_state()) != block) return false;
    return candle(registry::game_name(block)) && count(here) < 4;
}

bool supported(RuleContext& ctx, BlockPos pos, BlockState s) {
    const auto below = physics::registry_state_of(ctx.block(pos.relative(Direction::down)));
    if (!below) return false;
    // Cakes stand on a solid material. A candle needs a central support
    // for placement, but can stay in place if that support disappears.
    return candle(name_of(s)) ? registry::supports_middle(*below, Direction::up, ctx.bundle().schema.content_release)
                              : registry::solid(*below);
}

BlockState placed(BlockState initial, BlockState here) {
    if (!candle(name_of(initial))) return initial;
    if (name_of(here) == name_of(initial)) return change(here, "candles", std::to_string(count(here) + 1));
    return block_items::in_water(here) ? change(initial, "waterlogged", "true") : initial;
}

void placement(RuleContext& ctx, const PlayerUse& use, BlockPos at, BlockState s) {
    receipt(ctx, use, at, name_of(s) == "cake" ? CakeUse::place_cake : CakeUse::place_candle);
}

std::optional<std::uint8_t> signal(BlockState s) {
    const auto name = name_of(s);
    if (topped(name)) return 14;
    if (name != "cake") return {};
    return static_cast<std::uint8_t>(14 - 2 * (property(s, "bites").front() - '0'));
}

std::optional<ItemStack> candles(BlockState s) {
    auto name = name_of(s);
    const bool single = topped(name);
    if (single) name.remove_suffix(5);
    if (!candle(name)) return {};
    const auto item = items::by_name("minecraft:" + std::string(name));
    if (!item) return {};
    return ItemStack{*item, static_cast<std::uint8_t>(single ? 1 : count(s))};
}

std::optional<Plan> interact(RuleContext& ctx, const PlayerUse& use, const PlayerInventory& inv, BlockState s) {
    const auto name = name_of(s);
    const bool wick = topped(name);
    const bool wax = candle(name);
    if (name != "cake" && !wick && !wax) return {};
    if (!active(ctx, use, inv)) return std::unexpected(ErrorCode::not_usable);
    if (!(use.reach & 1)) return std::unexpected(ErrorCode::out_of_reach);
    const auto& a = *inv.avatar;
    const auto& held = inv.slots[use.slot];
    if (use.sneaking && (!inv.slots[contracts::hotbar_first + a.held].empty() || !inv.slots[contracts::offhand_slot].empty()))
        return {};
    // A click directly on a candle cake above the half-block line hits
    // its flame. At exactly one half the same click takes a slice.
    if ((wick ? use.cursor_y > .5f : wax && a.game_mode != 2) &&
        held.empty() && property(s, "lit") == "true") {
        return [&ctx, use, next = change(s, "lit", "false")] {
            receipt(ctx, use, use.pos, CakeUse::extinguish);
            set_block(ctx, use.pos, next);
        };
    }
    if (wax || (wick && fire_item(held.item))) return {};
    if (!wick && !held.empty() && property(s, "bites") == "0") {
        const auto* info = items::info(held.item);
        if (info && (info->name == "minecraft:candle" || info->name.ends_with("_candle"))) {
            const auto next = initial(ctx, std::string(info->name) + "_cake");
            return [&ctx, use, next] {
                receipt(ctx, use, use.pos, CakeUse::add_candle);
                vibration::block(ctx, vibration::Event::block_change, use.pos, use.player);
                if (use.survival) {
                    auto& inv = ctx.player(use.player);
                    auto& hand = inv.slots[use.slot];
                    if (!--hand.count) hand = {};
                    record_slot(ctx, inv, use.slot);
                }
                set_block(ctx, use.pos, next);
            };
        }
    }
    if (use.slot == contracts::offhand_slot || (a.game_mode != 1 && a.food >= 20)) return {};
    const auto drop = wick && ctx.game_rule("doTileDrops") ? candles(s) : std::nullopt;
    if (drop && (!ctx.final_ids() || !ctx.can_spawn_linked(1))) return std::unexpected(ErrorCode::not_usable);
    const int bites = wick ? 0 : property(s, "bites").front() - '0';
    const auto next = bites == 6 ? blocks::air() : change(wick ? initial(ctx, "cake") : s, "bites", std::to_string(bites + 1));
    return [&ctx, use, next, drop] {
        auto& avatar = *ctx.player(use.player).avatar;
        avatar.food = static_cast<std::uint8_t>(std::min(20, avatar.food + 2));
        avatar.saturation = std::min(static_cast<float>(avatar.food), avatar.saturation + .4f);
        statistics::award(ctx, ctx.player(use.player), "minecraft:eat_cake_slice");
        receipt(ctx, use, use.pos, CakeUse::bite);
        vibration::block(ctx, vibration::Event::eat, use.pos, use.player);
        if (next.is_air()) vibration::block(ctx, vibration::Event::block_destroy, use.pos, use.player);
        if (drop) pop_resource(ctx, use.pos, *drop);
        set_block(ctx, use.pos, next);
    };
}
} // namespace circuit::gameplay::detail::cake
