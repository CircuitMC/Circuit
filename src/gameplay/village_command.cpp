// SPDX-License-Identifier: AGPL-3.0-only
#include "trader.hpp"
#include "village_command.hpp"
#include "village_trade.hpp"
#include "statistics.hpp"
#include <circuit/gameplay/living.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/animal_contact.hpp>
#include <algorithm>
#include <stdexcept>
#include "creeper.hpp"
#include "zombie.hpp"
#include "internal.hpp"

namespace circuit::gameplay::detail {
using contracts::ErrorCode;
contracts::VillagerType village_type(std::string_view biome) noexcept {
    using enum contracts::VillagerType;
    if (biome.starts_with("minecraft:")) biome.remove_prefix(10);
    if (biome == "desert" || biome.ends_with("badlands")) return desert;
    if (biome.ends_with("jungle")) return jungle;
    if (biome.starts_with("savanna") || biome == "windswept_savanna") return savanna;
    if (biome.starts_with("snowy_") || biome.starts_with("frozen_") || biome == "ice_spikes" ||
        biome == "jagged_peaks" || biome == "grove") return snow;
    if (biome.ends_with("swamp")) return swamp;
    if (biome.ends_with("taiga") || biome == "windswept_forest" ||
        biome == "windswept_hills" || biome == "windswept_gravelly_hills") return taiga;
    return plains;
}

void prepare_resident(RuleContext& ctx, Entity& body, bool choose_type, bool choose_job) {
    auto& state = body.edit_resident();
    auto& data = state.profile.data;
    if (choose_type) data.type = village_type(ctx.biome_at(contracts::block_of(body.position)));
    if (body.kind == EntityKind::zombie_villager) {
        state.speed_attribute = true;
        if (choose_job) {
            auto random = body.seeded ? own_random(body) :
                LevelRandom(ctx.random_draws([](auto& source) { return source.next_long(); }));
            data.job = static_cast<contracts::Profession>(random.next_int(std::size(contracts::professions)));
            keep_random(body, random);
        }
    }
}

VillagePlan plan_resident(RuleContext& ctx, const contracts::SpawnResident& c) {
    if (!c.valid() || !valid_velocity(c.velocity) || ctx.bundle().rules->id != contracts::portal_rules)
        return std::unexpected(ErrorCode::invalid_argument);
    if (!entity_level(ctx, c.position.y)) return std::unexpected(ErrorCode::out_of_bounds);
    if (!ctx.chunk_generation(contracts::chunk_of(contracts::block_of(c.position))))
        return std::unexpected(ErrorCode::unloaded_chunk);
    if (!ctx.final_ids() || !ctx.can_spawn_linked(1)) return std::unexpected(ErrorCode::not_usable);
    const auto kind = c.infected ? EntityKind::zombie_villager : EntityKind::villager;
    Entity actor{kind};
    actor.position = c.position;
    actor.velocity = c.velocity;
    const auto appearance = [&](auto& m) {
        m.yaw = m.head_yaw = c.yaw;
        m.pitch = c.pitch;
        m.health = c.health;
        m.activity.arrow_fire = c.fire;
        m.no_ai = c.no_ai;
        m.no_gravity = c.no_gravity;
        m.persistent = c.persistent;
        m.left_handed = c.left_handed;
        m.silent = c.silent;
        m.glowing = c.glowing;
        m.invulnerable = c.invulnerable;
    };
    auto& state = actor.edit_resident();
    state.profile = c.profile;
    const auto& h = c.history;
    state.inventory = h.inventory;
    state.gossips = h.gossips;
    state.home = h.home;
    state.work = h.work;
    state.meeting = h.meeting;
    state.potential_job = h.potential_job;
    state.last_work = h.last_work;
    state.last_slept = h.last_slept;
    state.last_woken = h.last_woken;
    state.restock = h.restock;
    state.decay = h.decay;
    state.restocks = h.restocks;
    state.empty_offers = c.empty_offers;
    if (c.infected) {
        auto& z = actor.zombie();
        appearance(z);
        const auto tags = EntityTags::make(c.tags);
        if (!tags || !actor.set_projectile_tags(*tags)) return std::unexpected(ErrorCode::invalid_argument);
        z.baby = c.baby;
        z.can_pick_up_loot = c.can_pick_up;
        z.can_break_doors = c.can_break_doors;
        state.curing = c.curing;
        state.healer = c.healer;
        if (c.curing > 0) {
            LivingState list;
            living::give(list, effects::id("strength").value(), {0, c.curing});
            if (!actor.set_splash_effects(std::move(list.effects))) return std::unexpected(ErrorCode::invalid_argument);
        }
        state.speed_attribute = true;
    } else {
        auto& m = actor.mob();
        appearance(m);
        const auto tags = EntityTags::make(c.tags);
        if (!tags) return std::unexpected(ErrorCode::invalid_argument);
        m.tags = *tags;
        state.can_pick_up = c.natural || c.can_pick_up;
        state.age = c.age;
        state.forced_age = c.forced_age;
        state.food = c.food;
    }
    if (!actor.set_animal_name(c.name, c.name_visible) || !actor.supports_animal_name(ctx.bundle()) ||
        !actor.supports_village(ctx.bundle()) || entity_payload_fault(actor))
        return std::unexpected(ErrorCode::invalid_argument);
    return [&ctx, actor = std::move(actor), natural = c.natural, random_job = c.random_job] {
        auto e = actor;
        if (natural) {
            if (e.kind == EntityKind::villager) prepare_hostile_mob(ctx, e);
            else prepare_undead(ctx, e);
        } else if (random_job) prepare_resident(ctx, e, false, true);
        if (e.kind == EntityKind::villager && e.resident().profile.offers.empty() && !e.resident().empty_offers)
            village::quote_level(ctx, e);
        record_spawn(ctx, ctx.spawn_entity(e), e);
    };
}

VillagePlan plan_visit(RuleContext& ctx, const contracts::PlayerVisit& c) {
    using contracts::TraceKind;
    const auto* actor = ctx.peek_entity(c.target);
    const auto* customer = ctx.peek_player(c.player);
    if (!customer || !customer->avatar || !actor || (!actor->village_family() && !actor->merchant_actor()) || customer->viewing ||
        customer->merchant.read().open())
        return std::unexpected(ErrorCode::not_usable);
    const auto& a = *customer->avatar;
    const auto slot = static_cast<std::uint8_t>(c.hand ? contracts::offhand_slot : contracts::hotbar_first + a.held);
    const auto& held = customer->slots[slot];
    if (spawn_egg_kind(held.item) == actor->kind)
        return plan_spawn_offspring(ctx, c.player, slot, *actor);
    if (actor->kind == EntityKind::zombie_villager) {
        if (!(actor->zombie().health > 0.f) || actor->resident().curing >= 0 || held.item != items::golden_apple ||
            !held.count) return std::unexpected(ErrorCode::not_usable);
        LivingState list;
        list.effects = actor->animal_effects();
        const auto weak = effects::id("weakness");
        const auto strong = effects::id("strength");
        if (!weak || !strong) return std::unexpected(ErrorCode::not_usable);
        // Showing the apple counts even without Weakness. Only starting
        // the cure consumes it (progress/interaction_items).
        if (!std::erase_if(list.effects, [&](const auto& effect) { return effect.id == *weak; })) return [] {};
        auto next = *actor;
        auto random = own_random(next);
        const int duration = 3600 + random.next_int(2401);
        keep_random(next, random);
        auto& status = next.edit_resident();
        status.curing = duration;
        status.healer = c.player;
        living::give(list, *strong, {0, duration});
        if (!next.set_splash_effects(std::move(list.effects)) || entity_payload_fault(next))
            return std::unexpected(ErrorCode::unsupported);
        return [&ctx, c, slot, next = std::move(next), creative = a.game_mode == 1] {
            *ctx.entity(c.target) = next;
            ctx.record(TraceKind::resident_status, contracts::block_of(next.position), c.target.value, 16);
            if (!creative) {
                auto& inv = ctx.player(c.player);
                auto& apple = inv.slots[slot];
                if (!--apple.count) apple = {};
                record_slot(ctx, inv, slot);
            }
        };
    }
    if (!(actor->mob().health > 0.f) || actor->resident().sleeping)
        return std::unexpected(ErrorCode::not_usable);
    for (const auto& visitor : ctx.presences()) {
        const auto* other = ctx.peek_player(visitor.player);
        if (other && other->merchant.read().target == c.target)
            return std::unexpected(ErrorCode::not_usable);
    }
    auto next = *actor;
    auto& state = next.edit_resident();
    if (next.kind == EntityKind::wandering_trader) trader::stock(ctx,next);
    else if (!state.empty_offers && state.profile.offers.empty()) village::quote_level(ctx, next);
    const bool refuse = state.age < 0 || state.profile.offers.empty();
    if (refuse) state.refusal = 40;
    auto random = own_random(next);
    const auto high = random.next_float();
    const auto pitch = (high - random.next_float()) * .2f + (state.age < 0 ? 1.5f : 1.f);
    keep_random(next, random);
    return [&ctx, c, next = std::move(next), pitch, refuse] {
        *ctx.entity(c.target) = next;
        if (refuse) {
            // An unemployed adult still counts as a conversation (progress/statistics).
            if (next.kind == EntityKind::villager && next.resident().age >= 0 &&
                next.resident().profile.data.job == contracts::Profession::none)
                statistics::award(ctx, ctx.player(c.player), "minecraft:talked_to_villager");
            if (!next.mob().silent) projectile_sound(ctx, TraceKind::villager_talk, c.target, next.position, -pitch);
            return;
        }
        auto& inv = ctx.player(c.player);
        end_drag(ctx, c.player);
        auto& session = inv.merchant.edit();
        session.target = c.target;
        const bool resident = next.kind == EntityKind::villager;
        session.standing = resident ? village::reputation(next.resident(), c.player) : 0;
        const auto hero = living::amplifier(inv.avatar->living, 31);
        session.hero = resident && hero ? static_cast<std::uint16_t>(std::clamp<int>(*hero, 0, 255) + 1) : 0;
        statistics::award(ctx, inv, "minecraft:talked_to_villager");
        ctx.record(TraceKind::merchant_open, contracts::block_of(next.position), c.player.hi, c.player.lo, c.target.value);
    };
}
} // namespace circuit::gameplay::detail
