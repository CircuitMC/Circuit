// SPDX-License-Identifier: AGPL-3.0-only
#include "reinforcements.hpp"
#include <circuit/contracts/game_mode.hpp>
#include "criteria.hpp"
#include "animal_attacker.hpp"
#include "animal_environment.hpp"
#include "animal_resistance.hpp"
#include "creature_targets.hpp"
#include "player_internal.hpp"
#include "sensor.hpp"
#include "statistics.hpp"
#include "wither_rose.hpp"
#include "zombie_combat.hpp"
#include "world_operation.hpp"
#include <algorithm>
#include <circuit/gameplay/avatars.hpp>
#include <circuit/gameplay/player.hpp>
#include <circuit/gameplay/damage.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <algorithm>
#include <limits>
#include <optional>

// `damage`: the wound a named damage type would leave. The reply depends on
// whether the wound lands, so that is decided first.
namespace circuit::gameplay::operation {
using namespace contracts;
namespace {
// Official servers word a commanded fall like one from a height.
constexpr double named_fall = 6;

// Who answers for the wound, and where its push comes from.
struct Origin {
    player::LivingSource actor{};
    EntityId body{}; // of an actor that is not a player
    std::optional<Vec3> from{};
    std::string_view direct{"minecraft:player"}; // the kind that touches the victim
    bool dead_player{};
};

std::optional<Origin> origin(RuleContext& ctx, const DamageAction& op) {
    Origin result{{}, {}, op.at};
    const auto read = [&](const BoundActor& who, bool cause) {
        const CommandActorLevel scope(ctx, who.level);
        const auto* user = find_user(ctx, who);
        // A player on the death screen has no presence but can still be
        // the named source of /damage (progress/statistics).
        if (!user && !who.id.value && !op.cause && op.type == "minecraft:player_attack") {
            user = ctx.peek_player({who.high, who.low});
            if (!user || !user->avatar || user->avatar->dimension != who.level || !user->avatar->living.dead) return false;
            result.dead_player = true;
        }
        if (user) {
            if (cause) result.actor = player::LivingSource::player(user->player);
            else result.from = user->avatar->position;
            return true;
        }
        const auto* body = find_body(ctx, who);
        if (!body) return false;
        if (cause) {
            result.actor = player::LivingSource::mob(body->uuid, entity_kind_name(body->kind));
            result.body = body->id;
        } else {
            result.from = body->position;
            result.direct = entity_kind_name(body->kind);
        }
        return true;
    };
    if (op.direct && (!read(*op.direct, false) || !read(op.cause ? *op.cause : *op.direct, true))) return {};
    return result;
}

// A damage type of a pack, and its name for as long as the wound takes.
const GameData::PackDamage* pack_type(const RuleContext& ctx, std::string_view type) {
    if (!ctx.data()) return nullptr;
    const auto found = ctx.data()->pack_damage.find(type);
    return found == ctx.data()->pack_damage.end() ? nullptr : &found->second;
}
struct Named {
    RuleContext& ctx;
    Named(RuleContext& context, const GameData::PackDamage* type) : ctx(context) { if (type) ctx.pack_damage = type->id; }
    ~Named() { ctx.pack_damage = {}; }
    Named(const Named&) = delete;
    Named& operator=(const Named&) = delete;
};

// The number of a pack's type travels above that of the body.
void announce(RuleContext& ctx, Vec3 feet, Harm cause, const Origin& source, const GameData::PackDamage* own = nullptr) {
    ctx.record(TraceKind::command_wound, block_of(feet), static_cast<std::uint64_t>(cause) | source.body.value << 8 |
                   (own ? std::uint64_t{own->number} + 1 : 0) << 48,
               source.actor.id.high, source.actor.id.low);
}

// Players take more or less by the difficulty: always from these types,
// from the others when a creature that is not a player answers for them.
float scaled(RuleContext& ctx, float amount, Harm cause, const Origin& source, const GameData::PackDamage* own) {
    using Scaling = GameData::PackDamage::Scaling;
    if (own && own->scaling == Scaling::never) return amount;
    const auto type = player::damage_type(cause);
    const bool always = own ? own->scaling == Scaling::always : type == "minecraft:bad_respawn_point" || type == "minecraft:explosion" ||
                        type == "minecraft:player_explosion" || type == "minecraft:sonic_boom";
    if (!always && (source.actor.id == entity::Uuid{} || source.actor.human)) return amount;
    switch (ctx.difficulty()) {
    case 0: return 0;
    case 1: return std::min(amount / 2 + 1, amount);
    case 3: return std::min(amount, std::numeric_limits<float>::max() / 1.5f) * 1.5f;
    default: return amount;
    }
}

// Damage types that a raised shield lets through: the tag
// bypasses_shield, or the official one of either version without data.
bool passes_shields(const RuleContext& ctx, std::string_view type) {
    if (const auto* data = ctx.data(); data && data->damage_bypassing_shields)
        return std::ranges::binary_search(*data->damage_bypassing_shields, type);
    constexpr std::string_view both[]{
        "minecraft:cramming", "minecraft:dragon_breath", "minecraft:drown", "minecraft:ender_pearl",
        "minecraft:fall", "minecraft:falling_anvil", "minecraft:falling_stalactite", "minecraft:fly_into_wall",
        "minecraft:freeze", "minecraft:generic", "minecraft:generic_kill", "minecraft:in_wall",
        "minecraft:indirect_magic", "minecraft:magic", "minecraft:on_fire", "minecraft:out_of_world",
        "minecraft:outside_border", "minecraft:sonic_boom", "minecraft:stalagmite", "minecraft:starve", "minecraft:wither"};
    constexpr std::string_view later[]{
        "minecraft:cactus", "minecraft:campfire", "minecraft:dry_out", "minecraft:hot_floor", "minecraft:in_fire",
        "minecraft:lava", "minecraft:lightning_bolt", "minecraft:sweet_berry_bush"};
    return std::ranges::binary_search(both, type) || (ctx.bundle().protocol >= 772 && std::ranges::binary_search(later, type));
}

// A shield stops the wound completely. The command then answers that the
// player is invulnerable, although the shield wears.
Plan guarded(RuleContext& ctx, const DamageAction& op, PlayerKey key, Harm cause, float amount, std::uint8_t slot) {
    auto plan = refused(OperationFault::invulnerable);
    plan.always = true;
    plan.apply = [&ctx, level = op.target.level, key, cause, amount, slot] {
        const CommandActorLevel scope(ctx, level);
        auto& live = ctx.player(key);
        player::wear_guard(ctx, live, slot, amount);
        auto& body = live.avatar->living;
        const bool noticed = living::block(body) || ctx.bundle().rules->id != contracts::portal_rules;
        ctx.record(TraceKind::player_hurt, block_of(live.avatar->position), key.hi, key.lo,
                   static_cast<std::uint64_t>(cause) | hurt_event::blocked | (noticed ? 0 : hurt_event::unnoticed));
    };
    return plan;
}

Planned hurt_user(RuleContext& ctx, const DamageAction& op, const PlayerInventory& user) {
    const auto* own = pack_type(ctx, op.type);
    const auto cause = own ? std::optional(own->like) : player::harm_of(op.type);
    const Named named(ctx, own);
    const auto source = origin(ctx, op);
    if (!cause) return refused(OperationFault::unsupported);
    if (!source || user.avatar->living.dead || user.avatar->awaiting_credits) return refused(OperationFault::missing);
    const auto amount = scaled(ctx, op.amount, *cause, *source, own);
    if (source->from && !passes_shields(ctx, player::damage_type(ctx, *cause))) {
        // The shield comes before the short immunity after a wound.
        auto rested = *user.avatar;
        rested.living.hurt_cooldown = 0;
        if (const auto slot = player::guard_against(ctx, user, *source->from);
            slot && player::vulnerable(ctx, user, rested, *cause, amount))
            return guarded(ctx, op, user.player, *cause, amount, *slot);
    }
    if (!player::vulnerable(ctx, user, *user.avatar, *cause, amount)) return refused(OperationFault::invulnerable);
    Plan plan{true, 1};
    plan.apply = [&ctx, level = op.target.level, key = user.player, cause = *cause, amount, source = *source, own] {
        const CommandActorLevel scope(ctx, level);
        const Named named(ctx, own);
        auto& live = ctx.player(key);
        if (source.actor.id != entity::Uuid{} || own) announce(ctx, live.avatar->position, cause, source, own);
        player::hit(ctx, live, *live.avatar, cause, amount, false, cause == Harm::fall ? named_fall : 0, {}, {}, source.actor);
        live.profile.enter();
        if (!live.avatar->living.dead) return;
        if (source.dead_player && ctx.bundle().protocol == 769)
            statistics::defeat(ctx, ctx.player({source.actor.id.high, source.actor.id.low}), "minecraft:player", live.profile.command_name);
        player_death(ctx, key, *live.avatar);
        ctx.remove_dead_player(key);
    };
    return plan;
}

bool hurting(const Entity& body) {
    if (body.fish_family()) return body.fish().hurt_time;
    if (body.undead_family()) return body.undead().protected_hit();
    if (body.has_ground_body()) return body.hostile_mob().protected_hit();
    if (body.kind == EntityKind::endermite) return body.endermite().hurt_time;
    return body.animal().snow_contact.value_or(body.animal().injury.hurt_time);
}

float health(const Entity& body) {
    if (body.fish_family()) return body.fish().health;
    if (body.undead_family()) return body.undead().health;
    if (body.has_ground_body()) return body.hostile_mob().health;
    if (body.kind == EntityKind::endermite) return body.endermite().health;
    return body.animal_health();
}

// The rewards of a death depend on whether a player hurt the creature lately.
// The time and the player that go with it are renewed together, as if the
// player had hit it themselves (creatures/damage_by_player).
void remember_player(RuleContext& ctx, Entity& body, PlayerKey player) {
    if (body.fish_family()) body.fish().player_credit = player_credit_ticks;
    else if (body.undead_family()) body.undead().player_credit = player_credit_ticks;
    else if (body.has_ground_body()) body.hostile_mob().player_credit = player_credit_ticks;
    else if (body.kind == EntityKind::endermite) body.endermite().player_credit = player_credit_ticks;
    else body.animal().player_credit = player_credit_ticks;
    detail::remember_attacker(body, player, ctx.bundle());
}

// Recorded on both versions: these do not push, wherever they come from.
bool pushes(std::string_view type) {
    if (type.starts_with("minecraft:")) type.remove_prefix(10);
    constexpr std::string_view still[]{
        "bad_respawn_point", "cactus", "campfire", "cramming", "dragon_breath", "drown", "dry_out", "ender_pearl",
        "explosion", "fall", "fly_into_wall", "freeze", "generic", "generic_kill", "hot_floor", "in_fire", "in_wall",
        "lava", "lightning_bolt", "magic", "on_fire", "out_of_world", "outside_border", "player_explosion", "stalagmite",
        "starve", "sweet_berry_bush", "wither"};
    return std::ranges::find(still, type) == std::end(still);
}

// A wound with a known origin pushes its victim away from there.
void shove(Entity& body, Vec3 from) {
    const double resistance = detail::push_resistance(body);
    const auto v = body.velocity;
    const auto next = damage::knock({v.x, v.y, v.z}, .4f * (1. - resistance), body.position.x - from.x,
                                    body.position.z - from.z, body.on_ground);
    const Vec3 pushed{next.x, next.y, next.z};
    if (valid_velocity(pushed)) body.velocity = pushed;
}
} // namespace

Planned damage(RuleContext& ctx, const DamageAction& op) {
    const CommandActorLevel scope(ctx, op.target.level);
    const auto* body = find_body(ctx, op.target);
    const auto* user = find_user(ctx, op.target);
    if (!body && !user) return refused(OperationFault::missing);
    if (user) return hurt_user(ctx, op, *user);
    const auto source = origin(ctx, op);
    if (!source) return refused(OperationFault::missing);
    const auto* own = pack_type(ctx, op.type);
    const auto type = own ? player::damage_type(own->like) : std::string_view(op.type);
    const auto wound = animal::named_wound(type);
    // Recorded: an invulnerable thing of any kind takes none (commands/talk_flags).
    const auto bare = type.starts_with("minecraft:") ? type.substr(10) : type;
    const bool proof = body->kind == EntityKind::boat ? body->boat().fittings.invulnerable : body->extra(EntityExtras::invulnerable);
    if (proof && bare != "out_of_world" && bare != "generic_kill")
        return refused(OperationFault::invulnerable);
    if (!wound || !animal::woundable(*body)) return refused(OperationFault::unsupported);
    if (!animal::vulnerable(ctx, *body, *wound, op.amount)) return refused(OperationFault::invulnerable);
    // Only complete Resistance can leave a survivor that must remember
    // a command amount beyond the native raw impact field's range.
    if (op.amount > AnimalEffectProfile::maximum_hit &&
        (animal_species(body->kind) || body->kind == EntityKind::endermite) && detail::resistance_level(*body) >= 4)
        return refused(OperationFault::unsupported);
    Plan plan{true, 1};
    plan.apply = [&ctx, own, push = own ? own->pushes : pushes(op.type), level = op.target.level, id = body->id, wound = *wound, amount = op.amount, source = *source,
                  cause = player::harm_of(type).value_or(Harm::generic)] {
        const CommandActorLevel inside(ctx, level);
        const Named named(ctx, own);
        const auto* old = ctx.peek_entity(id);
        using namespace animal_arrow_event;
        if (environment(wound.source) == Environment::named || source.actor.id != entity::Uuid{} || own)
            announce(ctx, old->position, cause, source, own);
        const bool fresh = !hurting(*old);
        // The wound below makes one with a target call help.
        const bool calls = old->zombie_family() && source.actor.id != entity::Uuid{} && !old->undead().activity.hunting();
        const auto before = health(*old);
        const auto aim = detail::aim_of(*old);
        const auto feet = old->position;
        const auto victim = detail::criteria::describe(*old);
        if (source.actor.human) remember_player(ctx, *ctx.entity(id), {source.actor.id.high, source.actor.id.low});
        else if (const auto* culprit = source.body.value ? ctx.peek_entity(source.body) : nullptr)
            detail::roses::wounded(ctx, id, *culprit); // the wound is certain, and can be the last
        animal::wound(ctx, id, wound, amount);
        vibration::harmed(ctx, id, feet, {source.actor.id.high, source.actor.id.low});
        auto* live = ctx.entity(id);
        if (!live) return;
        if (const auto* culprit = source.body.value ? ctx.peek_entity(source.body) : nullptr)
            detail::targets::provoke(ctx, *live, *culprit);
        if (fresh && push && source.from) shove(*live, *source.from);
        const PlayerKey killer{source.actor.id.high, source.actor.id.low};
        if (calls && health(*live) < before) {
            const auto* human = source.actor.human ? ctx.peek_player(killer) : nullptr;
            const bool prey = human && !source.dead_player && (!human->avatar || survival_like(human->avatar->game_mode));
            detail::call_reinforcements(ctx, id, true, aim, prey ? killer : PlayerKey{});
            live = ctx.entity(id);
        }
        if (!source.actor.human || before <= 0) return;
        const bool lethal = health(*live) <= 0;
        if (source.dead_player) {
            // Only the per-species count grows on 772.
            if (lethal && ctx.bundle().protocol == 772)
                statistics::count(ctx, ctx.player(killer), statistics::killed, entity_kind_name(live->kind));
            else if (lethal) statistics::defeat(ctx, ctx.player(killer), entity_kind_name(live->kind), live->uuid.text());
            return;
        }
        if (!ctx.presence_of(killer)) return;
        const auto taken = std::max(0.f, before - health(*live));
        if (lethal) statistics::defeat(ctx, ctx.player(killer), entity_kind_name(live->kind), live->uuid.text());
        if (taken > 0 || lethal)
            ctx.attack_credit(killer, {.trigger = "minecraft:player_hurt_entity", .type = entity_kind_name(live->kind),
                                       .at = block_of(feet), .target = feet, .baby = victim.baby, .variant = victim.variant,
                                       .direct = source.direct, .damage = player::damage_type(ctx, cause),
                                       .dealt = amount, .taken = taken, .gear = victim.gear}, lethal);
    };
    return plan;
}
} // namespace circuit::gameplay::operation
