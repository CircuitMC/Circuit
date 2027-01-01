// SPDX-License-Identifier: AGPL-3.0-only
#include "explorer_chart.hpp"
#include "cart_motion.hpp"
#include <circuit/gameplay/bonus_chest.hpp>
#include <circuit/gameplay/reward_loot.hpp>
#include "boat.hpp"
#include "cake.hpp"
#include "leash.hpp"
#include "sensor.hpp"
#include <algorithm>
#include <cmath>

namespace circuit::gameplay::detail::cart {
using contracts::ErrorCode;
using Plan = contracts::Result<std::function<void()>>;

std::optional<contracts::ComponentPatch> display_name(const ItemStack& held, int protocol) {
    auto name = animal_item_name(held, protocol);
    if (!name && held.components.protocol() == protocol && !held.damage) {
        // A container component on a vehicle item does not supply cargo.
        // Preserve a supplied display name, and never install item cargo.
        const auto container = protocol == 769 ? 62U : 66U;
        auto plain = held;
        std::vector<contracts::ComponentPatch::Added> fields;
        for (const auto& field : held.components.added())
            if (field.type != container) fields.push_back(field);
        if (fields.size() == held.components.added().size() || !held.components.removed().empty()) return std::nullopt;
        plain.components = fields.empty() ? contracts::ComponentPatch{} :
            contracts::ComponentPatch::make(protocol, std::move(fields), {}, {});
        name = animal_item_name(plain, protocol);
    }
    return name;
}

bool from_item(Entity& body, const ItemStack& held, int protocol) {
    if (body.kind != EntityKind::minecart || !item(held.item)) return false;
    auto name = display_name(held, protocol);
    if (!name) return false;
    CartData data;
    if (held.item == items::hopper_minecart) data.type = CartType::hopper;
    else if (held.item == items::chest_minecart) data.type = CartType::chest;
    else if (held.item == items::furnace_minecart) {
        data.type = CartType::furnace;
        data.device = contracts::FurnaceCart{};
    } else if (held.item == items::tnt_minecart) {
        data.type = CartType::tnt;
        data.device = contracts::ExplosiveCart{};
    } else if (held.item == items::command_block_minecart) {
        data.type = CartType::command;
        data.device = contracts::CommandCart{contracts::CommandRecord(contracts::CommandMemory{})};
    } else if (name->empty()) return true;
    data.name = std::move(*name);
    data.slots.resize(CartData::capacity(data.type));
    if (!data.valid()) return false;
    body.minecart().load = CartRecord(std::move(data));
    return true;
}

Plan place(RuleContext& ctx, const contracts::PlayerUse& use, const ItemStack& held) {
    const auto rail = ctx.block(use.pos);
    const auto* actor = ctx.peek_player(use.player);
    const auto kind = held.item == items::command_block_minecart ? contracts::CartItem::command :
                      held.item == items::furnace_minecart ? contracts::CartItem::furnace :
                      held.item == items::tnt_minecart ? contracts::CartItem::tnt : contracts::CartItem::standard;
    if (use.cart_item != kind || !actor || !cake::active(ctx, use, *actor) || !rail.is(BlockType::rail) ||
        use.block_only() || use.launch_only || use.cooling) return std::unexpected(ErrorCode::not_usable);
    if (!(use.reach & 1)) return std::unexpected(ErrorCode::out_of_reach);
    const bool slope = rail.level() >= 2 && rail.level() <= 5;
    Entity e{EntityKind::minecart};
    e.position = {use.pos.x + .5, use.pos.y + (slope ? .5625 : .0625), use.pos.z + .5};
    if (improved(ctx)) align(ctx, e);
    if (!from_item(e, held, ctx.bundle().protocol) || !ctx.can_spawn_linked(1))
        return std::unexpected(ErrorCode::not_usable);
    return [&ctx, use, e] {
        record_spawn(ctx, ctx.spawn_entity(e), e);
        // Wool under the rail keeps the cart quiet (survival/vibrations).
        if (!vibration::dampens(ctx.block(use.pos.relative(contracts::Direction::down))))
            vibration::block(ctx, vibration::Event::entity_place, use.pos, use.player);
        if (use.survival) {
            auto& inv = ctx.player(use.player);
            auto& stack = inv.slots[use.slot];
            if (!--stack.count) stack = {};
            record_slot(ctx, inv, use.slot);
        }
    };
}

Plan summon(RuleContext& ctx, const contracts::SummonEntity& c) {
    if (ctx.bundle().rules->id != contracts::portal_rules || !c.cart || c.crystal || c.projectile ||
        c.fuse != 80 || c.fire || c.value || c.count != 1 || c.age || !c.cart->valid(c.type))
        return std::unexpected(ErrorCode::invalid_argument);
    CartData data;
    data.type = c.type == "minecraft:hopper_minecart" ? CartType::hopper :
                c.type == "minecraft:chest_minecart" ? CartType::chest :
                c.type == "minecraft:furnace_minecart" ? CartType::furnace :
                c.type == "minecraft:command_block_minecart" ? CartType::command :
                c.type == "minecraft:tnt_minecart" ? CartType::tnt : CartType::spawner;
    data.device = c.cart->device;
    if (const auto* program = std::get_if<contracts::CommandCart>(&data.device);
        program && !command_cell::valid_memory(*program->program, ctx.bundle().protocol))
        return std::unexpected(ErrorCode::invalid_argument);
    data.name = c.cart->name;
    data.disabled = c.cart->disabled;
    data.cage = c.cart->cage;
    data.slots = c.cart->slots;
    if (const auto& loot = c.cart->loot) {
        data.loot = {DeferredLoot::Table::named, loot->seed, loot->table};
        if (!can_open_vehicle(ctx.data(), data.loot)) return std::unexpected(ErrorCode::invalid_argument);
    }
    const auto mismatch = [&](const contracts::ComponentPatch& patch) {
        return !patch.empty() && patch.protocol() != ctx.bundle().protocol;
    };
    if (!data.valid() || mismatch(data.name)) return std::unexpected(ErrorCode::invalid_argument);
    for (const auto& slot : data.slots) if (mismatch(slot.components))
        return std::unexpected(ErrorCode::invalid_argument);
    if (!ctx.can_spawn_linked(1)) return std::unexpected(ErrorCode::not_usable);
    Entity e{EntityKind::minecart};
    e.position = c.position;
    e.velocity = c.velocity;
    e.minecart().load = CartRecord(std::move(data));
    return [&ctx, e] { record_spawn(ctx, ctx.spawn_entity(e), e); };
}

bool accessible(RuleContext& ctx, contracts::PlayerKey player, EntityId id, bool opening, bool creative,
                bool furnace) {
    if (ctx.bundle().rules->id != contracts::portal_rules || !id.value) return false;
    const auto present = ctx.presence_of(player);
    const auto* inv = ctx.peek_player(player);
    const auto* e = ctx.peek_entity(id);
    if (!present || !inv || !inv->avatar || !e) return false;
    // The historical minecart action only opens minecarts. Once a
    // container is open its clicks address either kind by runtime ID.
    if (e->kind != EntityKind::minecart && (e->kind != EntityKind::boat || opening || furnace)) return false;
    if (furnace ? e->minecart().load.type() != CartType::furnace : !inventory(*e)) return false;
    if (!opening && e->vehicle_load() && e->vehicle_load()->loot) return false;
    const auto& a = *inv->avatar;
    if (a.dimension != ctx.dimension() || a.position != present->position || a.living.dead ||
        a.living.health <= 0 || a.sleeping_at || a.awaiting_credits ||
        (!opening && (present->spectator || a.game_mode == 3 || creative != (a.game_mode == 1)))) return false;
    const auto p = e->position;
    const auto q = a.position;
    const auto square = [](double x) { return x*x; };
    if (!opening) return square(p.x-q.x) + square(p.y-q.y) + square(p.z-q.z) < 64.;
    const auto y = q.y + 1.62;
    const auto reach = a.game_mode == 1 ? 6. : 4.5;
    return square(std::max(0., std::abs(p.x-q.x) - .49)) +
           square(y - std::clamp(y, p.y, p.y + .7)) +
           square(std::max(0., std::abs(p.z-q.z) - .49)) <= square(reach);
}

Plan stoke(RuleContext& ctx, const contracts::PlayerCart& c) {
    if (c.attack || c.charge_ticks || c.hand > 1 || !accessible(ctx, c.player, c.target, true, false, true))
        return std::unexpected(ErrorCode::not_usable);
    const auto& inv = *ctx.peek_player(c.player);
    const auto& player = *inv.avatar;
    if (player.held > 8 || player.game_mode == 3 || ctx.presence_of(c.player)->spectator)
        return std::unexpected(ErrorCode::not_usable);
    const auto slot = c.hand ? contracts::offhand_slot :
        static_cast<std::uint8_t>(contracts::hotbar_first + player.held);
    const auto& held = inv.slots[slot];
    const auto& cart = *ctx.peek_entity(c.target);
    auto data = *cart.minecart().load;
    auto& drive = std::get<contracts::FurnaceCart>(data.device);
    const bool add = (held.item == items::coal || held.item == items::charcoal) && !held.empty() &&
                     drive.fuel <= 32000 - 3600;
    if (add) drive.fuel += 3600;
    // A full or already burning cart can also be redirected with an empty hand.
    if (drive.fuel > 0)
        drive = {.fuel = drive.fuel, .push_x = cart.position.x - player.position.x,
                 .push_z = cart.position.z - player.position.z, .burning = drive.burning};
    if (!drive.valid()) return std::unexpected(ErrorCode::invalid_argument);
    return [&ctx, c, slot, next = CartRecord(std::move(data)), spend = add && player.game_mode != 1] {
        ctx.entity(c.target)->minecart().load = next;
        if (spend) {
            auto& inventory = ctx.player(c.player);
            auto& stack = inventory.slots[slot];
            if (!--stack.count) stack = {};
            record_slot(ctx, inventory, slot);
        }
    };
}

namespace {
// Planning a hit or remove command must not advance the table, emit
// inventory events or dirty the owning column if the command fails.
CartRecord cargo(RuleContext& ctx, const Entity& e, bool commit) {
    const auto& record = e.vehicle_load();
    if (!record || !record->loot) return record;
    auto data = *record;
    LootCharts charts;
    RewardContext env;
    charts.bind(env, ctx, contracts::block_of(e.position));
    const auto known = [&]() -> const RewardTable* {
        if (!ctx.data()) return nullptr;
        const auto it = ctx.data()->reward_tables.find(data.loot.key);
        return it == ctx.data()->reward_tables.end() ? nullptr : it->second.get();
    }();
    if (data.loot.seed) data.slots = bonus_contents(ctx.data(), data.loot, data.slots.size(), &env);
    else if (known) {
        const auto& table = *known;
        const auto& key = table.sequence();
        RewardRandom draws{ctx.preview_level_random()};
        if (!key.empty()) draws.named = ctx.preview_random_sequence(key, table.sequence_hash()).value();
        data.slots = reward_contents(ctx.data(), data.loot, data.slots.size(), draws, &env);
        if (commit) {
            if (draws.named) ctx.random_sequence(key, table.sequence_hash()) = *draws.named;
            else if (draws.level.draws() != ctx.preview_level_random().draws())
                ctx.random_draws([&](LevelRandom& stream) { stream = draws.level; return true; });
        }
    }
    if (commit) charts.publish(ctx);
    data.loot = {};
    return CartRecord(std::move(data));
}
} // namespace

CartRecord unseal(RuleContext& ctx, const Entity& e) {
    const auto& before = e.vehicle_load();
    if (!before || !before->loot) return before;
    auto after = cargo(ctx, e, true);
    const auto cell = contracts::block_of(e.position);
    const auto id = e.id;
    ctx.entity(id)->vehicle_load() = after;
    for (std::size_t i = 0; i < after->slots.size(); ++i)
        if (!after->slots[i].empty()) changed(ctx, id, cell, i, {}, after->slots[i]);
    return after;
}

Plan open(RuleContext& ctx, contracts::PlayerKey player, EntityId id) {
    const auto* e = ctx.peek_entity(id);
    if (!e || !inventory(*e)) return std::unexpected(ErrorCode::not_usable);
    if (!e->vehicle_load()->loot) return [&ctx, player] { end_drag(ctx, player); };
    const auto here = ctx.presence_of(player);
    const auto* inv = ctx.peek_player(player);
    if (!here || here->spectator || !inv || !inv->avatar || inv->avatar->game_mode == 3 ||
        !can_open_vehicle(ctx.data(), e->vehicle_load()->loot)) return std::unexpected(ErrorCode::not_usable);
    return [&ctx, player, id] {
        end_drag(ctx, player);
        (void)unseal(ctx, *ctx.peek_entity(id));
    };
}

unsigned break_capacity(RuleContext& ctx, const Entity& body, bool keep_cart) {
    unsigned needed = keep_cart && ctx.game_rule("doEntityDrops") ? 1 : 0;
    if (body.leash() && ctx.game_rule("doEntityDrops")) ++needed;
    // A multi-target removal can consume the same world stream more
    // than once. Reserve the maximum possible split of every slot.
    if (const auto& load = body.vehicle_load(); load && load->loot && !load->loot.seed)
        return needed + static_cast<unsigned>(load->slots.size()) * 10U;
    if (const auto cart = cargo(ctx, body, false))
        for (const auto& slot : cart->slots)
            needed += (slot.count + 9U) / 10U;
    return needed;
}

bool can_break(RuleContext& ctx, const Entity& body, bool keep_cart) {
    if (const auto& load = body.vehicle_load(); load && load->loot && !can_open_vehicle(ctx.data(), load->loot))
        return false;
    const auto needed = break_capacity(ctx, body, keep_cart);
    return !needed || ctx.can_spawn_linked(needed);
}

void destroy(RuleContext& ctx, const Entity& target, bool keep_cart, RemovalReason reason) {
    // Adding cargo stacks may move entity storage. Retain the immutable
    // load and the identity rather than an address into that storage.
    const auto load = cargo(ctx, target, true);
    const auto hull = target.kind == EntityKind::boat ? boats::drop_item(target.boat()) : 0;
    const auto feet = target.position;
    const auto cell = contracts::block_of(feet);
    const auto id = target.id;
    if (target.leash()) leads::lose(ctx, id, ctx.game_rule("doEntityDrops"));
    if (load) drop_contents(ctx, cell, load->slots);
    ctx.record(TraceKind::entity_removed, cell, id.value, static_cast<std::uint64_t>(reason));
    ctx.remove_entity(id);
    // Both releases scatter the load even with doEntityDrops disabled.
    // The setting gates just the cart, a plain one for a broken spawner.
    if (!keep_cart || !ctx.game_rule("doEntityDrops")) return;
    ItemStack stack;
    stack.item = hull ? hull : load.type() == CartType::hopper ? items::hopper_minecart :
                 load.type() == CartType::chest ? items::chest_minecart :
                 load.type() == CartType::furnace ? items::furnace_minecart :
                 load.type() == CartType::tnt ? items::tnt_minecart : items::minecart;
    stack.count = 1;
    if (load) stack.components = load->name;
    const auto dx = ctx.random_double() * .2 - .1;
    const auto dz = ctx.random_double() * .2 - .1;
    spawn_dropped(ctx, cell, feet, {dx, .2, dz}, stack, 10);
}
} // namespace circuit::gameplay::detail::cart
