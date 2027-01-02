// SPDX-License-Identifier: AGPL-3.0-only
#include "fishing.hpp"
#include "entity_bearing.hpp"
#include "fishing_loot.hpp"
#include "internal.hpp"
#include "criteria.hpp"
#include "statistics.hpp"
#include "item_wear.hpp"
#include "sensor.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/living.hpp>
#include <circuit/gameplay/rules.hpp>
#include <circuit/gameplay/sky.hpp>
#include <circuit/gameplay/survival.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace circuit::gameplay::detail {
// Fixed livestock can carry motion without having taken damage. Keep the same
// sparse representation used for a glancing projectile or an imported NoAI mob.
bool hook_motion(Entity& e, Vec3 velocity) {
    if (!valid_velocity(velocity)) return false;
    e.velocity = velocity;
    if (animal_species(e.kind)) {
        auto& body = e.animal();
        if (body.fixed_profile()) {
            if (body.snow_contact && !*body.snow_contact && velocity == Vec3{}) body.snow_contact.reset();
            if (body.timers.no_ai && body.activity.origin == animal::BreedOrigin::stationary) {
                auto traits = e.animal_traits();
                traits.held_motion = !body.no_gravity || e.fall_distance || velocity != Vec3{};
                if (!e.set_animal_traits(traits)) return false;
            } else if (!body.fixed_motion() && velocity != Vec3{}) body.snow_contact = 0;
        }
    }
    return !entity_payload_fault(e);
}

namespace {
using contracts::ErrorCode;
using contracts::PlayerFishing;
using Plan = contracts::Result<std::function<void()>>;

double squared(Vec3 d) noexcept { return d.x * d.x + d.y * d.y + d.z * d.z; }
Vec3 delta(Vec3 to, Vec3 from) noexcept { return {to.x - from.x, to.y - from.y, to.z - from.z}; }

float sound_pitch(LevelRandom& stream) noexcept {
    return .4f / (.8f + stream.next_float() * .4f);
}

Plan cast(RuleContext& ctx, const PlayerFishing& action, Vec3 feet, double eye, const ItemStack& rod) {
    LevelRandom random(std::bit_cast<std::int64_t>(action.stream));
    const float sound = sound_pitch(random);
    Entity body(EntityKind::fishing_bobber);
    auto& line = body.fishing();
    line.owner = action.player;
    if (const auto* data = ctx.data(); data && data->enchantments_of) {
        for (const auto& [id, n] : data->enchantments_of(rod.components, false)) {
            const auto strength = static_cast<std::uint8_t>(std::clamp(n, 0, 255));
            if (data->fishing.lure == id) line.lure = strength;
            if (data->fishing.luck == id) line.luck = strength;
        }
    }
    // Frozen casts at the cardinal headings put the line 0.3 blocks
    // forward at eye height. The pitch trials plateau at a 5:1 slope.
    constexpr auto rad = std::numbers::pi_v<float> / 180.f;
    const float yaw = -action.yaw * rad - std::numbers::pi_v<float>, pitch = action.pitch * rad;
    const double x = -table_sin(yaw), z = -table_cos(yaw);
    const double dy = std::clamp(-static_cast<double>(table_sin(pitch)) /
                                std::max(1e-7, static_cast<double>(table_cos(pitch))), -5., 5.);
    const auto speed = .5 + .6 / std::sqrt(x * x + dy * dy + z * z);
    const auto axis = [&](double d) {
        const auto a = random.next_double();
        return d * (speed + (a - random.next_double()) * .0103365);
    };
    body.position = {feet.x + x * .3, feet.y + eye, feet.z + z * .3};
    body.velocity = {axis(x), axis(dy), axis(z)};
    const auto& v = body.velocity;
    line.yaw = arrow_angle(v.z, v.x);
    line.pitch = arrow_angle(std::hypot(v.x, v.z), v.y);
    keep_random(body, random);
    if (!contracts::within_border(body.position) || !entity_level(ctx, body.position.y))
        return std::unexpected(ErrorCode::out_of_bounds);
    if (!ctx.chunk_generation(contracts::chunk_of(contracts::block_of(body.position))))
        return std::unexpected(ErrorCode::unloaded_chunk);
    if (!ctx.final_ids() || !ctx.can_spawn_linked(1)) return std::unexpected(ErrorCode::not_usable);
    return [&ctx, body = std::move(body), feet, sound] {
        const auto id = ctx.spawn_entity(body);
        projectile_sound(ctx, TraceKind::fishing_cast, id, feet, sound);
        record_spawn(ctx, id, body);
        vibration::player_event(ctx, vibration::Event::projectile_shoot, body.position, body.fishing().owner);
        statistics::item(ctx, ctx.player(body.fishing().owner), statistics::used, items::fishing_rod);
    };
}

std::int32_t luck(const PlayerAvatar& a) noexcept {
    const auto strength = [&](std::string_view name) -> int {
        const auto amp = living::amplifier(a.living, *effects::id(name));
        return amp ? 1 + *amp : 0;
    };
    return strength("luck") - strength("unluck");
}

struct Catch {
    ItemStack item{};
    Vec3 motion{}, xp{};
    int experience{};
};

Plan reel(RuleContext& ctx, const PlayerFishing& action, const PlayerAvatar& a, ItemStack rod, const Entity& body) {
    const auto& line = body.fishing();
    const auto id = body.id;
    const auto feet = a.position;
    const auto at = body.position;
    const auto d = delta(feet, at);
    LevelRandom stream(std::bit_cast<std::int64_t>(action.stream));
    const float sound = sound_pitch(stream);
    int wear = 0;
    Catch caught;
    EntityId pulled{};
    contracts::PlayerKey victim{};
    if (line.target.value) {
        if (const auto* other = ctx.peek_entity(line.target); other && fishing_target(*other) &&
            ctx.chunk_generation(contracts::chunk_of(contracts::block_of(other->position)))) {
            pulled = other->id;
            wear = other->kind == EntityKind::item ? 3 : 5;
            caught.motion = {other->velocity.x + .1 * d.x, other->velocity.y + .1 * d.y, other->velocity.z + .1 * d.z};
            auto probe = *other;
            if (!hook_motion(probe, caught.motion)) return std::unexpected(ErrorCode::not_usable);
        }
    } else if (line.target_player != contracts::PlayerKey{}) {
        const auto presence = ctx.presence_of(line.target_player);
        const auto* inv = ctx.peek_player(line.target_player);
        if (presence && !presence->spectator && inv && inv->avatar && inv->avatar->dimension == ctx.dimension() &&
            !inv->avatar->living.dead && inv->avatar->living.health > 0) {
            victim = line.target_player;
            wear = 5;
        }
    } else if (line.nibble) {
        const auto* data = ctx.data();
        if (!data || data->fishing.pools.empty()) return std::unexpected(ErrorCode::not_usable);
        auto random = own_random(body);
        const auto roll = fishing_loot(*data, random, line.luck + luck(a), line.open_water,
                                       ctx.biome_at(contracts::block_of(at)));
        if (roll) {
            caught.item = *roll;
            caught.motion = {.1 * d.x, .1 * d.y + .08 * std::sqrt(std::sqrt(squared(d))), .1 * d.z};
            caught.xp = {feet.x, feet.y + .5, feet.z + .5};
            caught.experience = 1 + random.next_int(6);
            if (!contracts::within_border(caught.xp) || !entity_level(ctx, caught.xp.y) ||
                !ctx.chunk_generation(contracts::chunk_of(contracts::block_of(caught.xp))) ||
                !ctx.final_ids() || !ctx.can_spawn_linked(2)) return std::unexpected(ErrorCode::not_usable);
        }
        wear = 1;
    }
    if (body.on_ground) wear = 2;
    const auto original = rod;
    if (a.game_mode != 1 && item_wear::limit(rod)) {
        for (int i = 0; i < wear && !rod.empty(); ++i)
            if (!spares_durability(rod, ctx.data(), std::bit_cast<std::uint64_t>(stream.next_long())))
                item_wear::one(rod);
    }
    return [&ctx, action, id, at, feet, pulled, victim, caught, rod, changed = rod != original, sound] {
        if (pulled.value || victim != contracts::PlayerKey{}) {
            if (pulled.value && !hook_motion(*ctx.entity(pulled), caught.motion))
                throw std::logic_error("fishing target changed after validation");
            // The victim client applies the pull locally on status 31.
            ctx.record(TraceKind::fishing_pull, contracts::block_of(at), id.value, victim.hi, victim.lo);
        }
        if (!caught.item.empty()) {
            const auto fish = caught.item.item;
            if (fish == items::cod || fish == items::salmon || fish == items::pufferfish || fish == items::tropical_fish)
                statistics::award(ctx, ctx.player(action.player), "minecraft:fish_caught");
            ctx.credit(action.player, {"minecraft:fishing_rod_hooked", {}, contracts::block_of(at), caught.item});
            spawn_dropped(ctx, contracts::block_of(at), at, caught.motion, caught.item, 0);
            // Unlike a bottle, one catch gives a single unsplit orb.
            Entity orb{EntityKind::experience_orb};
            orb.position = caught.xp;
            orb.orb().experience = caught.experience;
            const auto spawned = ctx.spawn_entity(orb);
            auto* reward = ctx.entity(spawned);
            launch_orb(*reward, ctx.bundle().rules->orbs);
            record_spawn(ctx, spawned, *reward);
        }
        discard_line(ctx, id, at);
        if (changed) {
            auto& inv = ctx.player(action.player);
            criteria::worn(ctx, action.player, inv.slots[action.slot], rod);
            inv.slots[action.slot] = rod;
            if (rod.empty()) statistics::item(ctx, inv, statistics::broken, items::fishing_rod);
            if (rod.empty())
                ctx.record(TraceKind::player_bow_broken, contracts::block_of(feet),
                           action.player.hi, action.player.lo, action.slot);
        }
        projectile_sound(ctx, TraceKind::fishing_reel, id, feet, sound);
        if (pulled.value) {
            const auto cell = contracts::block_of(ctx.entity(pulled)->position);
            ctx.record(TraceKind::fishing_pull_entity, cell, id.value, pulled.value, 0);
            ctx.record(TraceKind::fishing_impulse, cell, contracts::double_bits(caught.motion.x),
                       contracts::double_bits(caught.motion.y), contracts::double_bits(caught.motion.z));
        }
        if (changed) record_slot(ctx, ctx.player(action.player), action.slot);
    };
}
} // namespace

bool line_held(const PlayerInventory& inv, const Vec3& hook) noexcept {
    if (!inv.avatar || inv.avatar->held > 8 || inv.avatar->living.dead || inv.avatar->living.health <= 0) return false;
    const auto rod = [&](int index) {
        const auto& stack = inv.slots[index];
        return !stack.empty() && stack.item == items::fishing_rod;
    };
    return (rod(contracts::hotbar_first + inv.avatar->held) || rod(contracts::offhand_slot)) &&
           squared(delta(inv.avatar->position, hook)) <= 1024;
}

void discard_line(RuleContext& ctx, EntityId id, Vec3 at) {
    ctx.record(TraceKind::entity_removed, contracts::block_of(at), id.value,
               static_cast<std::uint64_t>(RemovalReason::despawned));
    ctx.remove_entity(id);
}

Plan plan_fishing(RuleContext& ctx, const PlayerFishing& action, const AvatarPoses* poses) {
    if (ctx.bundle().rules->id != contracts::portal_rules || !poses)
        return std::unexpected(ErrorCode::not_usable);
    const auto* inv = ctx.peek_player(action.player);
    const auto presence = ctx.presence_of(action.player);
    if (!inv || !inv->avatar || !presence || presence->spectator) return std::unexpected(ErrorCode::not_usable);
    const auto& a = *inv->avatar;
    if (a.living.dead || a.living.health <= 0 || a.awaiting_credits || a.sleeping_at ||
        a.dimension != ctx.dimension() || a.position != presence->position || a.held > 8 || a.held != presence->held ||
        (!survival_like(a.game_mode) && a.game_mode != 1) ||
        (action.slot != contracts::hotbar_first + a.held && action.slot != contracts::offhand_slot) ||
        !(std::abs(action.yaw) <= 360 && std::abs(action.pitch) <= 90)) return std::unexpected(ErrorCode::not_usable);
    const auto& rod = inv->slots[action.slot];
    if (rod.item != items::fishing_rod || !item_wear::fits(rod, ctx.bundle().protocol))
        return std::unexpected(ErrorCode::not_usable);
    const auto id = ctx.fishing_line(action.player);
    if (!id.value) {
        const auto pose = poses->get(action.player).pose.id();
        return cast(ctx, action, a.position, player::tall(pose == 3 ? .4f : pose == 5 ? 1.27f : 1.62f, pose), rod);
    }
    const auto* body = ctx.peek_entity(id);
    if (!body || body->kind != EntityKind::fishing_bobber || body->fishing().owner != action.player)
        return std::unexpected(ErrorCode::not_usable);
    if (!line_held(*inv, body->position))
        return [&ctx, id, at = body->position] { discard_line(ctx, id, at); };
    return reel(ctx, action, a, rod, *body);
}
} // namespace circuit::gameplay::detail
