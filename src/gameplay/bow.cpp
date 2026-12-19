// SPDX-License-Identifier: AGPL-3.0-only
#include "internal.hpp"
#include "entity_bearing.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/avatars.hpp>
#include <circuit/gameplay/bow.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/sky.hpp>
#include <circuit/gameplay/survival.hpp>
#include <circuit/gameplay/throwable.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>
#include <utility>
#include <circuit/contracts/commands.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/world_types.hpp>

namespace circuit::gameplay {

std::optional<std::uint8_t> bow_ammunition(const PlayerInventory& inv) {
    const auto arrow = [&](std::uint8_t slot) {
        const auto& stack = inv.slots[slot];
        return !stack.empty() && (stack.item == items::arrow || stack.item == items::tipped_arrow || stack.item == items::spectral_arrow);
    };
    if (arrow(contracts::offhand_slot)) return contracts::offhand_slot;
    if (inv.avatar && inv.avatar->held < 9) {
        const auto hand = static_cast<std::uint8_t>(contracts::hotbar_first + inv.avatar->held);
        if (arrow(hand)) return hand;
    }
    for (auto i = contracts::hotbar_first; i < contracts::offhand_slot; ++i)
        if (arrow(i)) return i;
    for (std::uint8_t i = 9; i < contracts::hotbar_first; ++i)
        if (arrow(i)) return i;
    return {};
}

namespace {
struct Ammunition {
    std::optional<std::uint8_t> slot;
    bool intangible{};
};

// Resolve once per admission or release. Recheck the hand and the stack
// on release, since earlier commands in this tick may have changed both.
std::optional<Ammunition> resolve_ammo(const PlayerInventory& inv, std::uint8_t slot, bool creative, const GameData* data) {
    if (slot < contracts::hotbar_first || slot > contracts::offhand_slot) return {};
    const auto& bow = inv.slots[slot];
    if (bow.empty() || bow.item != items::bow) return {};
    const auto ammo = bow_ammunition(inv);
    if (!ammo) {
        if (creative) return Ammunition{};
        return {};
    }
    const auto& arrow = inv.slots[*ammo];
    if (arrow.damage) return {};
    if (arrow.item == items::arrow && arrow.components.empty()) return Ammunition{ammo};
    if (data && data->arrow_effects_of)
        if (const auto result = data->arrow_effects_of(arrow)) return Ammunition{ammo, result->intangible};
    return {};
}
} // namespace

bool can_draw_bow(const PlayerInventory& inv, std::uint8_t slot, bool creative, const GameData* data) {
    return resolve_ammo(inv, slot, creative, data).has_value();
}

bool in_arrow_pickup_range(contracts::Vec3 feet, std::int32_t pose, contracts::Vec3 arrow) noexcept {
    // The dimensions are rounded to single precision before expanding.
    // This is observable even for a standing player at a distance of 1.55.
    const auto width = pose == 2 ? 0.2f : 0.6f;
    const auto height = pose == 2 ? 0.2f : pose == 3 ? 0.6f : pose == 5 ? 1.5f : 1.8f;
    const auto reach = physics::box_at(feet, width, height).inflate(1.0, 0.5, 1.0);
    return reach.intersects(physics::box_at(arrow, 0.5, 0.5));
}

namespace detail {
namespace {
void projectile_sound(RuleContext& ctx, TraceKind kind, EntityId id, Vec3 at, float pitch) {
    const auto eighths = [](double d) { return static_cast<std::uint32_t>(static_cast<std::int32_t>(8 * d)); };
    const auto pair = [](std::uint32_t a, std::uint32_t b) { return (static_cast<std::uint64_t>(a) << 32) | b; };
    ctx.record(kind, contracts::block_of(at), id.value, pair(eighths(at.x), eighths(at.z)),
               pair(eighths(at.y), std::bit_cast<std::uint32_t>(pitch)));
}

struct BowEffects {
    bool infinity{}, flame{};
    std::uint8_t power{}, punch{};
};

BowEffects bow_effects(const GameData* data, const ItemStack& held) {
    BowEffects result;
    if (!data || !data->enchantments_of || held.components.empty()) return result;
    for (const auto& [id, level] : data->enchantments_of(held.components, false)) {
        if (level <= 0) continue;
        const auto value = static_cast<std::uint8_t>(std::min(level, 255));
        if (id == data->bow.infinity) result.infinity = true;
        if (id == data->bow.flame) result.flame = true;
        if (id == data->bow.punch) result.punch = value;
        if (id == data->bow.power) result.power = value;
    }
    return result;
}

// Each shot has its own recorded stream. A cancelled draw or an unusable
// release must not advance the world's or another entity's random stream.
Vec3 projectile_velocity(LevelRandom& random, float horizontal, float vertical, float speed, float lift = 0.f) {
    constexpr auto radians = std::numbers::pi_v<float> / 180.f;
    const auto spread = [&] {
        const auto first = random.next_double();
        return (first - random.next_double()) * 0.0172275;
    };
    const auto yaw = horizontal * radians, pitch = vertical * radians;
    // Bottle lift changes only the vertical component. The horizontal
    // projection still uses the player's unmodified pitch.
    const double dx = -table_sin(yaw) * table_cos(pitch);
    const double dy = -table_sin((vertical - lift) * radians);
    const double dz = table_cos(yaw) * table_cos(pitch);
    const double length = std::sqrt(dx * dx + dy * dy + dz * dz);
    return {(dx / length + spread()) * speed, (dy / length + spread()) * speed, (dz / length + spread()) * speed};
}

Entity launch(const contracts::PlayerBow& bow, Vec3 at, float charge, bool creative_only, BowEffects effects) {
    LevelRandom random(std::bit_cast<std::int64_t>(bow.stream));
    Entity arrow(EntityKind::arrow);
    arrow.position = at;
    arrow.velocity = projectile_velocity(random, bow.yaw, bow.pitch, 3.0f * charge);
    const auto v = arrow.velocity;
    auto& shot = arrow.arrow().shot.emplace();
    shot.owner = bow.player;
    shot.creative_only = creative_only;
    shot.critical = charge == 1.0f;
    shot.yaw = arrow_angle(v.z, v.x);
    shot.pitch = arrow_angle(std::hypot(v.x, v.z), v.y);
    shot.power = effects.power;
    shot.punch = effects.punch;
    if (effects.flame) arrow.arrow().fire = 2000;
    keep_random(arrow, random);
    return arrow;
}
} // namespace

void arrow_impact_sound(RuleContext& ctx, const Entity& arrow, Vec3 at) {
    if (!arrow.arrow().shot) return;
    auto audio = own_random(arrow);
    const float pitch = 1.2f / (0.9f + audio.next_float() * 0.2f);
    projectile_sound(ctx, TraceKind::arrow_hit_sound, arrow.id, at, pitch);
}

namespace {
struct ThrowSpec {
    EntityKind entity;
    TraceKind sound;
    std::uint16_t plain;
    float speed = 1.5f, lift = 0.f;
};

consteval ThrowSpec throw_spec(contracts::ThrownItem what) {
    using enum contracts::ThrownItem;
    switch (what) {
    case snowball: return {EntityKind::snowball, TraceKind::snowball_throw_sound, items::snowball};
    case egg: return {EntityKind::egg, TraceKind::egg_throw_sound, items::egg};
    case bottle: return {EntityKind::experience_bottle, TraceKind::bottle_throw_sound, items::experience_bottle, .7f, 20.f};
    case pearl: return {EntityKind::ender_pearl, TraceKind::pearl_throw_sound, items::ender_pearl};
    case splash: return {EntityKind::splash, TraceKind::splash_throw_sound, items::splash_potion, .5f, 20.f};
    }
    std::unreachable();
}

template<contracts::ThrownItem Kind>
SnowballThrow& set_throw(Entity& ball) {
    using enum contracts::ThrownItem;
    if constexpr (Kind == snowball) return ball.snowball().thrown.emplace();
    if constexpr (Kind == egg) return ball.egg().thrown.emplace();
    if constexpr (Kind == bottle) return ball.experience_bottle().thrown.emplace();
    if constexpr (Kind == pearl) return ball.ender_pearl().thrown.emplace();
    if constexpr (Kind == splash) return ball.splash().thrown.emplace();
}
} // namespace

template<contracts::ThrownItem Kind>
static contracts::Result<std::function<void()>> plan_throw(RuleContext& ctx, const contracts::PlayerThrow<Kind>& use,
                                                           const AvatarPoses* poses) {
    constexpr auto spec = throw_spec(Kind);
    constexpr auto sound = spec.sound;
    using contracts::ErrorCode;
    const auto* inv = ctx.peek_player(use.player);
    const auto presence = ctx.presence_of(use.player);
    if (!inv || !inv->avatar || !poses || !presence || presence->spectator) return std::unexpected(ErrorCode::not_usable);
    const auto& a = *inv->avatar;
    const bool creative = a.game_mode == 1;
    if (a.living.dead || a.living.health <= 0 || a.awaiting_credits || a.sleeping_at || a.dimension != ctx.dimension() ||
        a.position != presence->position || a.held > 8 || a.held != presence->held || (!creative && !survival_like(a.game_mode)) ||
        (use.slot != contracts::offhand_slot && use.slot != contracts::hotbar_first + a.held))
        return std::unexpected(ErrorCode::not_usable);
    const auto& stack = inv->slots[use.slot];
    constexpr auto plain = spec.plain;
    if constexpr (Kind == contracts::ThrownItem::egg) {
        if (!throwable_egg(stack.item, ctx.bundle().protocol))
            return std::unexpected(ErrorCode::not_usable);
    } else if (stack.item != plain) {
        return std::unexpected(ErrorCode::not_usable);
    }
    if (stack.empty() || stack.damage ||
        (!stack.components.empty() && stack.components.protocol() != ctx.bundle().protocol))
        return std::unexpected(ErrorCode::not_usable);
    if constexpr (Kind == contracts::ThrownItem::splash) {
        const auto* data = ctx.data();
        if (!data || !data->splash_effects_of || !data->splash_effects_of(stack))
            return std::unexpected(ErrorCode::not_usable);
    }
    const auto pose = poses->get(use.player).pose.id();
    auto at = a.position;
    at.y += pose == 3 ? 0.4f : pose == 5 ? 1.27f : 1.62f;
    at.y -= 0.1f;
    if (!contracts::within_border(at) || !ctx.world().contains_position_y(at.y)) return std::unexpected(ErrorCode::out_of_bounds);
    if (!ctx.chunk_generation(contracts::chunk_of(contracts::block_of(at)))) return std::unexpected(ErrorCode::unloaded_chunk);
    if (!ctx.final_ids() || !ctx.can_spawn_linked(1)) return std::unexpected(ErrorCode::not_usable);

    LevelRandom random(std::bit_cast<std::int64_t>(use.stream));
    Entity ball(spec.entity);
    ball.position = at;
    ball.velocity = projectile_velocity(random, use.yaw, use.pitch, spec.speed, spec.lift);
    const auto v = ball.velocity;
    auto& thrown = set_throw<Kind>(ball);
    thrown.owner = use.player;
    thrown.yaw = arrow_angle(v.z, v.x);
    thrown.pitch = arrow_angle(std::hypot(v.x, v.z), v.y);
    if (Kind == contracts::ThrownItem::splash || stack.item != plain || !stack.components.empty()) {
        thrown.projectile = stack;
        thrown.projectile.count = 1;
    }
    const float pitch = 0.4f / (random.next_float() * 0.4f + 0.8f);
    keep_random(ball, random);
    return [&ctx, use, origin = a.position, creative, pitch, ball = std::move(ball)] {
        const auto id = ctx.spawn_entity(ball);
        // Both observers hear the throw before the projectile appears.
        projectile_sound(ctx, sound, id, origin, pitch);
        record_spawn(ctx, id, ball);
        if (!creative) {
            auto& inventory = ctx.player(use.player);
            auto& hand = inventory.slots[use.slot];
            if (--hand.count == 0) hand = {};
            record_slot(ctx, inventory, use.slot);
        }
    };
}

contracts::Result<std::function<void()>> plan_snowball(RuleContext& ctx, const contracts::PlayerSnowball& use,
                                                       const AvatarPoses* poses) {
    return plan_throw(ctx, use, poses);
}

contracts::Result<std::function<void()>> plan_pearl(RuleContext& ctx, const contracts::PlayerPearl& use,
                                                    const AvatarPoses* poses) {
    return plan_throw(ctx, use, poses);
}

contracts::Result<std::function<void()>> plan_splash(RuleContext& ctx, const contracts::PlayerSplash& use,
                                                    const AvatarPoses* poses) {
    return plan_throw(ctx, use, poses);
}

contracts::Result<std::function<void()>> plan_bottle(RuleContext& ctx, const contracts::PlayerBottle& use,
                                                     const AvatarPoses* poses) {
    return plan_throw(ctx, use, poses);
}

contracts::Result<std::function<void()>> plan_egg(RuleContext& ctx, const contracts::PlayerEgg& use,
                                                  const AvatarPoses* poses) {
    return plan_throw(ctx, use, poses);
}

contracts::Result<std::function<void()>> plan_bow(RuleContext& ctx, const contracts::PlayerBow& bow, const AvatarPoses* poses) {
    using contracts::ErrorCode;
    const auto* inv = ctx.peek_player(bow.player);
    const auto presence = ctx.presence_of(bow.player);
    if (!inv || !inv->avatar || !poses || !presence || presence->spectator) return std::unexpected(ErrorCode::not_usable);
    const auto& a = *inv->avatar;
    const bool creative = a.game_mode == 1;
    if (a.living.dead || a.living.health <= 0 || a.awaiting_credits || a.sleeping_at || a.dimension != ctx.dimension() ||
        a.position != presence->position || a.held > 8 || a.held != presence->held || (!creative && !survival_like(a.game_mode)) ||
        (bow.slot != contracts::offhand_slot && bow.slot != contracts::hotbar_first + a.held))
        return std::unexpected(ErrorCode::not_usable);
    const auto resolved = resolve_ammo(*inv, bow.slot, creative, ctx.data());
    if (!resolved) return std::unexpected(ErrorCode::not_usable);
    const float t = std::min<unsigned>(bow.ticks, 20) / 20.0f;
    const float charge = (t * t + 2.0f * t) / 3.0f;
    if (charge < 0.1f) return std::unexpected(ErrorCode::not_usable);

    const auto pose = poses->get(bow.player).pose.id();
    auto at = a.position;
    at.y += pose == 3 ? 0.4f : pose == 5 ? 1.27f : 1.62f;
    at.y -= 0.1f;
    if (!contracts::within_border(at) || !ctx.world().contains_position_y(at.y)) return std::unexpected(ErrorCode::out_of_bounds);
    if (!ctx.chunk_generation(contracts::chunk_of(contracts::block_of(at)))) return std::unexpected(ErrorCode::unloaded_chunk);
    const auto& held = inv->slots[bow.slot];
    const auto effects = bow_effects(ctx.data(), held);
    // The preferred stack determines both the impact and the returned item.
    // A creative shot still uses its type, even though it costs nothing.
    auto ammo = resolved->slot;
    ItemStack projectile;
    if (ammo) {
        const auto& selected = inv->slots[*ammo];
        if (!selected.components.empty() && selected.components.protocol() != ctx.bundle().protocol)
            return std::unexpected(ErrorCode::not_usable);
        if (selected.item != items::arrow || !selected.components.empty()) {
            projectile = selected;
            projectile.count = 1;
        }
        if (creative || (effects.infinity && selected.item == items::arrow)) ammo.reset();
    }
    const bool restricted = !ammo || resolved->intangible;
    // Both schemas assign type 4 to the unbreakable marker. The optional
    // 769 tooltip flag does not affect durability.
    const bool durable = std::ranges::any_of(held.components.added(), [](const auto& entry) { return entry.type == 4; });
    const bool wear = !creative && !durable && items::max_damage(held) > 0 && !spares_durability(held, ctx.data(), bow.stream);
    auto arrow = launch(bow, at, charge, restricted, effects);
    arrow.arrow().shot->projectile = std::move(projectile);
    auto audio = own_random(arrow);
    const float pitch = 1.0f / (1.2f + audio.next_float() * 0.4f) + charge * 0.5f;
    keep_random(arrow, audio);
    return [&ctx, bow, ammo, wear, arrow, origin = a.position, pitch] {
        const auto id = ctx.spawn_entity(arrow);
        record_spawn(ctx, id, arrow);
        auto& inventory = ctx.player(bow.player);
        if (wear) {
            auto& hand = inventory.slots[bow.slot];
            if (static_cast<int>(hand.damage) + 1 >= items::max_damage(hand)) hand = {};
            else ++hand.damage;
            record_slot(ctx, inventory, bow.slot);
            if (hand.empty()) ctx.record(TraceKind::player_bow_broken, contracts::block_of(origin), bow.player.hi, bow.player.lo, bow.slot);
        }
        if (ammo) {
            auto& stack = inventory.slots[*ammo];
            if (--stack.count == 0) stack = {};
            record_slot(ctx, inventory, *ammo);
        }
        projectile_sound(ctx, TraceKind::arrow_shot_sound, id, origin, pitch);
    };
}

contracts::Result<std::function<void()>> plan_arrow_pickup(RuleContext& ctx, const contracts::PickUp& c, const Entity& entity) {
    using contracts::ErrorCode;
    const auto& arrow = entity.arrow();
    if (!arrow.shot || ctx.bundle().rules->id != contracts::portal_rules) return std::unexpected(ErrorCode::unknown_entity);
    const auto* player = ctx.peek_player(c.player);
    if (!player || !player->avatar || !arrow.in_ground || arrow.shot->shake || (arrow.shot->creative_only && !c.creative))
        return std::unexpected(ErrorCode::not_usable);
    const auto& a = *player->avatar;
    const auto p = entity.position;
    const auto presence = ctx.presence_of(c.player);
    if (!presence || presence->spectator || a.awaiting_credits || a.living.health <= 0 ||
        a.position != presence->position || a.held != presence->held || a.dimension != ctx.dimension() ||
        !in_arrow_pickup_range(a.position, a.sleeping_at ? 2 : ctx.player_pose(c.player), p))
        return std::unexpected(ErrorCode::not_usable);
    const bool give = !arrow.shot->creative_only;
    const auto& saved = arrow.shot->projectile;
    const auto ammo = saved.empty() ? ItemStack{items::arrow, 1} : saved;
    if (give && !c.creative && !player_has_room(*player, ammo, c.selected)) return std::unexpected(ErrorCode::occupied);
    return [&ctx, c, give, ammo, p] {
        if (give) add_to_player(ctx, ctx.player(c.player), ammo, c.selected);
        ctx.record(TraceKind::entity_removed, contracts::block_of(p), c.entity.value, static_cast<std::uint64_t>(RemovalReason::picked_up));
        ctx.remove_entity(c.entity);
    };
}
} // namespace detail

} // namespace circuit::gameplay
