// SPDX-License-Identifier: AGPL-3.0-only
#include "internal.hpp"
#include "criteria.hpp"
#include "firework.hpp"
#include "entity_bearing.hpp"
#include "item_wear.hpp"
#include "sensor.hpp"
#include "statistics.hpp"
#include <circuit/contracts/commands.hpp>
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/avatars.hpp>
#include <circuit/gameplay/bow.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/sky.hpp>
#include <circuit/gameplay/survival.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>
#include <utility>

namespace circuit::gameplay {
namespace {
struct Crossbow {
    CrossbowUse use;
    std::optional<std::uint8_t> source;
    std::vector<ItemStack> shots;
    std::uint8_t multishot{}, piercing{}, power{}, punch{};
    bool flame{};
};

// A held rocket outranks inventory arrows. Rockets in the backpack do
// not qualify. Once neither hand qualifies, normal arrow order applies.
std::optional<std::uint8_t> ammunition(const PlayerInventory& inv) {
    const auto usable = [&](std::uint8_t slot) {
        const auto& stack = inv.slots[slot];
        return !stack.empty() && (stack.item == items::firework_rocket || stack.item == items::arrow ||
                                  stack.item == items::spectral_arrow || stack.item == items::tipped_arrow);
    };
    if (usable(contracts::offhand_slot)) return contracts::offhand_slot;
    if (inv.avatar && inv.avatar->held < 9) {
        const auto hand = static_cast<std::uint8_t>(contracts::hotbar_first + inv.avatar->held);
        if (usable(hand)) return hand;
    }
    return bow_ammunition(inv);
}

std::optional<Crossbow> inspect(const PlayerInventory& inv, std::uint8_t slot, bool creative, const GameData* data) {
    if (slot < contracts::hotbar_first || slot > contracts::offhand_slot) return {};
    const auto& held = inv.slots[slot];
    if (held.empty() || held.item != items::crossbow || !data || !data->charged_projectiles_of ||
        !data->with_charged_projectiles) return {};
    auto loaded = data->charged_projectiles_of(held.components);
    if (!loaded) return {};

    Crossbow state;
    if (data->enchantments_of && !held.components.empty()) {
        for (const auto& [id, level] : data->enchantments_of(held.components, false)) {
            if (level <= 0) continue;
            const auto value = static_cast<std::uint8_t>(std::min(level, 255));
            if (id == data->crossbow.quick_charge) state.use.quick_charge = value;
            if (id == data->crossbow.multishot) state.multishot = value;
            if (id == data->crossbow.piercing) state.piercing = value;
            if (id == data->bow.power) state.power = value;
            if (id == data->bow.punch) state.punch = value;
            if (id == data->bow.flame) state.flame = true;
        }
    }
    state.use.charged = !loaded->empty();
    if (state.use.charged) {
        state.shots = std::move(*loaded);
    } else {
        state.source = ammunition(inv);
        if (!state.source && !creative) return {};
        state.use.ticks = static_cast<std::uint16_t>(std::max(1, 25 - 5 * state.use.quick_charge));
    }
    return state;
}
} // namespace

std::optional<CrossbowUse> crossbow_use(const PlayerInventory& inv, std::uint8_t slot, bool creative, const GameData* data) {
    if (const auto state = inspect(inv, slot, creative, data)) return state->use;
    return {};
}

namespace detail {
namespace {
using contracts::ErrorCode;
using contracts::PlayerCrossbow;
using Plan = contracts::Result<std::function<void()>>;

Plan load(RuleContext& ctx, const PlayerCrossbow& action, const PlayerInventory& inv, const Crossbow& state,
          bool creative) {
    if (action.ticks < state.use.ticks) return std::unexpected(ErrorCode::not_usable);
    const auto& data = *ctx.data();
    auto arrow = state.source ? inv.slots[*state.source] : ItemStack{items::arrow, 1};
    if (!item_wear::fits(arrow, ctx.bundle().protocol)) return std::unexpected(ErrorCode::not_usable);
    arrow.count = 1;
    const auto count = 1u + 2u * state.multishot;
    std::vector<ItemStack> ammo;
    ammo.reserve(count);
    if (!creative) ammo.push_back(arrow);
    if (ammo.size() < count) {
        if (!data.with_intangible_projectile) return std::unexpected(ErrorCode::not_usable);
        auto extra = data.with_intangible_projectile(arrow);
        if (!extra) return std::unexpected(ErrorCode::not_usable);
        ammo.resize(count, *extra);
    }
    auto patch = data.with_charged_projectiles(inv.slots[action.slot].components, ammo);
    if (!patch) return std::unexpected(ErrorCode::not_usable);
    LevelRandom random(std::bit_cast<std::int64_t>(action.stream));
    const float pitch = 1.f / (1.f + 0.5f * random.next_float()) + 0.2f;
    return [&ctx, action, patch = std::move(*patch), slot = state.source, creative, pitch] {
        auto& player = ctx.player(action.player);
        if (!creative) {
            auto& stack = player.slots[*slot];
            if (!--stack.count) stack = {};
            record_slot(ctx, player, *slot);
        }
        player.slots[action.slot].components = patch;
        record_slot(ctx, player, action.slot);
        const auto audio = std::uint64_t{std::bit_cast<std::uint32_t>(pitch)} << 32;
        ctx.record(TraceKind::crossbow_loaded, contracts::block_of(player.avatar->position),
                   action.player.hi, action.player.lo, audio | action.slot);
        vibration::player_event(ctx, vibration::Event::item_interact_finish, player.avatar->position, action.player);
    };
}

// Traverse symmetric pairs from the middle outwards. With an odd count
// the first projectile is central. Even lists begin half a step off axis.
float lateral_angle(std::size_t index, std::size_t total, std::uint8_t multishot) {
    if (!multishot || total <= 1) return 0;
    const float step = 20.f * multishot / static_cast<float>(total - 1);
    const auto distance = (index + 1 - (total % 2 == 0)) / 2;
    const float offset = (static_cast<float>(distance) + (total % 2 == 0 ? .5f : 0.f)) * step;
    return index % 2 ? -offset : offset;
}

Vec3 direction(LevelRandom& random, const PlayerCrossbow& action, float offset, float speed) {
    constexpr float rad = std::numbers::pi_v<float> / 180.f;
    const float yaw = action.yaw * rad, pitch = action.pitch * rad;
    // Rotate the look vector around the shooter's local up axis. A yaw
    // adjustment alone would close the fan when looking straight up.
    const float side = std::sin(offset * rad), forward = std::cos(offset * rad);
    const double x = side * table_cos(yaw) - forward * table_sin(yaw) * table_cos(pitch);
    const double y = -forward * table_sin(pitch);
    const double z = side * table_sin(yaw) + forward * table_cos(yaw) * table_cos(pitch);
    const double norm = std::sqrt(x * x + y * y + z * z);
    const auto component = [&](double value) {
        const double first = random.next_double();
        return (value / norm + (first - random.next_double()) * .0172275) * speed;
    };
    return {component(x), component(y), component(z)};
}

struct Projectile {
    Entity entity;
    float pitch;
};

Plan fire(RuleContext& ctx, const PlayerCrossbow& action, const PlayerInventory& inv, const Crossbow& state,
          bool creative, Vec3 eye) {
    const auto& data = *ctx.data();
    auto weapon = inv.slots[action.slot];
    auto clear = data.with_charged_projectiles(weapon.components, {});
    if (!clear) return std::unexpected(ErrorCode::not_usable);
    weapon.components = std::move(*clear);
    const auto origin = inv.avatar->position;
    LevelRandom stream(std::bit_cast<std::int64_t>(action.stream));
    std::vector<Projectile> salvo;
    salvo.reserve(state.shots.size());
    const auto speed = std::ranges::any_of(state.shots, [](const auto& stack) {
        return stack.item == items::firework_rocket;
    }) ? 1.6f : 3.15f;
    for (const auto& loaded : state.shots) {
        if (weapon.empty()) break;
        auto ammo = loaded;
        if (ammo.empty()) return std::unexpected(ErrorCode::not_usable);
        const auto angle = lateral_angle(salvo.size(), state.shots.size(), state.multishot);
        LevelRandom random(stream.next_long());
        const bool rocket = ammo.item == items::firework_rocket;
        auto at = eye;
        // A mixed volley uses two independently rounded float offsets.
        at.y -= rocket ? .15f : .1f;
        if (!entity_level(ctx, at.y)) return std::unexpected(ErrorCode::out_of_bounds);
        Entity entity(EntityKind::arrow);
        if (rocket) {
            const auto stars = rocket_payload(ctx, ammo);
            if (!stars) return std::unexpected(ErrorCode::not_usable);
            const auto v = direction(random, action, angle, speed);
            entity = make_rocket(action.player, at, v, true, ammo, *stars, random);
        } else {
            ammo.count = 1;
            if (!item_wear::fits(ammo, ctx.bundle().protocol)) return std::unexpected(ErrorCode::not_usable);
            entity.position = at;
            entity.velocity = direction(random, action, angle, speed);
            const auto v = entity.velocity;
            auto& shot = entity.arrow().shot.emplace();
            shot.owner = action.player;
            shot.creative_only = data.intangible_projectile_of && data.intangible_projectile_of(ammo.components);
            shot.critical = true;
            shot.yaw = arrow_angle(v.z, v.x);
            shot.pitch = arrow_angle(std::hypot(v.x, v.z), v.y);
            shot.pierce = state.piercing;
            shot.power = state.power;
            shot.punch = state.punch;
            if (state.flame) entity.arrow().fire = 2000;
            shot.has_origin = true;
            shot.weapon = weapon;
            if (ammo.item != items::arrow || !ammo.components.empty()) shot.projectile = std::move(ammo);
            keep_random(entity, random);
        }
        const float pitch = salvo.empty() ? 1.f : 1.f / (1.f + .5f * stream.next_float()) + .2f;
        salvo.push_back({std::move(entity), pitch});
        if (!creative && item_wear::limit(weapon)) {
            for (int point = 0; point < (rocket ? 3 : 1) && !weapon.empty(); ++point) {
                if (!spares_durability(weapon, &data, std::bit_cast<std::uint64_t>(stream.next_long())))
                    item_wear::one(weapon);
            }
        }
    }

    if (!ctx.final_ids() || !ctx.can_spawn_linked(static_cast<unsigned>(salvo.size())))
        return std::unexpected(ErrorCode::not_usable);
    return [&ctx, action, origin, salvo = std::move(salvo), weapon = std::move(weapon)] {
        for (const auto& shot : salvo) {
            const auto id = ctx.spawn_entity(shot.entity);
            projectile_sound(ctx, TraceKind::crossbow_shot_sound, id, origin, shot.pitch);
            record_spawn(ctx, id, shot.entity);
        }
        auto& player = ctx.player(action.player);
        statistics::item(ctx, player, statistics::used, items::crossbow);
        if (weapon.empty()) statistics::item(ctx, player, statistics::broken, items::crossbow);
        ctx.credit(action.player, {"minecraft:shot_crossbow", {}, {}, player.slots[action.slot]});
        criteria::worn(ctx, action.player, player.slots[action.slot], weapon);
        player.slots[action.slot] = weapon;
        record_slot(ctx, player, action.slot);
        if (weapon.empty())
            ctx.record(TraceKind::player_bow_broken, contracts::block_of(origin), action.player.hi, action.player.lo, action.slot);
    };
}
} // namespace

Plan plan_crossbow(RuleContext& ctx, const PlayerCrossbow& action, const AvatarPoses* poses) {
    const auto* inv = ctx.peek_player(action.player);
    const auto presence = ctx.presence_of(action.player);
    if (!inv || !inv->avatar || !poses || !presence || presence->spectator) return std::unexpected(ErrorCode::not_usable);
    const auto& a = *inv->avatar;
    const bool creative = a.game_mode == 1;
    if (a.living.dead || a.living.health <= 0 || a.awaiting_credits || a.sleeping_at || a.dimension != ctx.dimension() ||
        a.position != presence->position || a.held > 8 || a.held != presence->held || (!creative && !survival_like(a.game_mode)) ||
        (action.slot != contracts::offhand_slot && action.slot != contracts::hotbar_first + a.held))
        return std::unexpected(ErrorCode::not_usable);
    const auto state = inspect(*inv, action.slot, creative, ctx.data());
    if (!state || state->use.charged != (action.ticks == 0)) return std::unexpected(ErrorCode::not_usable);
    if (action.ticks) return load(ctx, action, *inv, *state, creative);

    const auto pose = poses->get(action.player).pose.id();
    auto at = a.position;
    at.y += player::tall(pose == 3 ? 0.4f : pose == 5 ? 1.27f : 1.62f, pose);
    if (!contracts::within_border(at)) return std::unexpected(ErrorCode::out_of_bounds);
    if (!ctx.chunk_generation(contracts::chunk_of(contracts::block_of(at)))) return std::unexpected(ErrorCode::unloaded_chunk);
    return fire(ctx, action, *inv, *state, creative, at);
}

} // namespace detail
} // namespace circuit::gameplay
