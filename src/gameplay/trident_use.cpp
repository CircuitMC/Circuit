// SPDX-License-Identifier: AGPL-3.0-only
#include "internal.hpp"
#include "criteria.hpp"
#include "trident_use.hpp"
#include "entity_bearing.hpp"
#include <circuit/gameplay/shifted_shapes.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/survival.hpp>
#include <bit>
#include <cmath>
#include <numbers>
#include <circuit/gameplay/sky.hpp>
#include "item_wear.hpp"
#include "statistics.hpp"
#include "rain_contact.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/avatars.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/trident.hpp>
#include <algorithm>

namespace circuit::gameplay {
TridentUse trident_attributes(const contracts::ItemStack& held, const GameData* data) {
    TridentUse result;
    if (!data || held.item != items::trident || held.empty() || held.components.empty()) return result;
    const auto& ids = data->trident;
    if (data->enchantments_of) {
        const auto enchantments = data->enchantments_of(held.components, false);
        result.glint = !enchantments.empty();
        for (const auto& [id, level] : enchantments) {
            if (level <= 0) continue;
            const auto value = static_cast<std::uint8_t>(std::min(level, 255));
            if (id == ids.loyalty) result.loyalty = static_cast<std::uint8_t>(std::min(level, 127));
            if (id == ids.impaling) result.impaling = value;
            if (id == ids.riptide) result.riptide = value;
            if (id == ids.channeling) result.channeling = true;
        }
    }
    if (ids.glint_override) {
        for (const auto& field : held.components.added())
            if (field.type == *ids.glint_override && field.value.size() == 1)
                result.glint = field.value[0] != std::byte{};
    }
    return result;
}

std::optional<TridentUse> trident_use(const PlayerInventory& inv, std::uint8_t slot, const GameData* data) {
    if (slot < contracts::hotbar_first || slot > contracts::offhand_slot) return {};
    const auto& held = inv.slots[slot];
    if (held.empty() || held.item != items::trident || !items::valid_damage(held)) return {};
    const auto limit = item_wear::limit(held);
    if (limit && held.damage >= limit - 1) return {};
    if (!held.components.empty() && (!data || !data->enchantments_of)) return {};
    return trident_attributes(held, data);
}

bool trident_wet(const contracts::VersionBundle& bundle, contracts::DimensionId level, contracts::Vec3 feet,
                  player::Stance pose, bool raining, std::string_view biome, int sea_level,
                  const std::function<BlockState(contracts::BlockPos)>& block, const BiomeWeather* weather) {
    if (!contracts::within_border(feet) || feet.y < -4096 || feet.y > 4096 || !block) return false;
    const auto shape = bundle.shape(level);
    const auto read = [&](contracts::BlockPos cell) {
        if (!shape.contains_y(cell.y) || !contracts::within_border(cell)) return blocks::air();
        return block(cell);
    };
    const auto box = player::body(feet, pose).deflate(0.001);
    const auto low = contracts::block_of({box.min_x, box.min_y, box.min_z});
    const auto high = contracts::block_of({box.max_x, box.max_y, box.max_z});
    for (int y = low.y; y <= high.y; ++y)
        for (int z = low.z; z <= high.z; ++z)
            for (int x = low.x; x <= high.x; ++x) {
                const contracts::BlockPos at{x, y, z};
                const auto state = read(at);
                if (state.is_air() || state == BlockState::unloaded_sentinel()) continue;
                const auto height = fluid_height(state, read(at.relative(contracts::Direction::up)));
                if (height > 0 && y + static_cast<double>(height) >= box.min_y) return true;
            }
    return raining && player::exposed_to_rain(bundle, level, feet, pose, read, biome, sea_level, weather);
}

namespace detail {
namespace {
contracts::Result<std::function<void()>> spin(RuleContext& ctx, const contracts::PlayerTrident& action,
                                              const PlayerAvatar& a, ItemStack weapon, player::Stance pose,
                                              std::uint8_t level) {
    const bool raining = ctx.sky().raining;
    const auto biome = raining ? ctx.biome_at(contracts::block_of(a.position)) : std::string_view{};
    if (!trident_wet(ctx.bundle(), ctx.dimension(), a.position, pose, raining, biome,
                     ctx.overworld_sea_level(), [&](BlockPos cell) { return ctx.block(cell); }, ctx.overworld_weather(biome)))
        return std::unexpected(contracts::ErrorCode::not_usable);
    const auto body = player::body(a.position, pose);
    auto landing = a.position;
    if (a.on_ground) {
        const physics::ShapeAt shapes = [&](BlockPos cell) -> std::span<const registry::Box> {
            if (!ctx.world().contains_y(cell.y) || !contracts::within_border(cell)) return {};
            return physics::collision_boxes(ctx.block(cell), cell, ctx.bundle());
        };
        landing.y += physics::collide(body, {0, 1.1999999284744263, 0}, shapes).y;
        if (!entity_level(ctx, landing.y)) return std::unexpected(contracts::ErrorCode::out_of_bounds);
    }
    constexpr auto radians = std::numbers::pi_v<float> / 180.f;
    const float yaw = action.yaw * radians, pitch = action.pitch * radians;
    const float x = -table_sin(yaw) * table_cos(pitch);
    const float y = -table_sin(pitch);
    const float z = table_cos(yaw) * table_cos(pitch);
    const float scale = .75f * (1 + level) / std::sqrt(x * x + y * y + z * z);
    // The initiating player predicts their own boost. The server reports
    // a separate motion to observers, including pre-existing vertical drag.
    const auto sink = a.vertical_motion != 0 ? a.vertical_motion :
                      water_at(ctx, body).inside ? -.005 : -.08 * .98f;
    const Vec3 velocity{x * scale, y * scale + sink, z * scale};
    return [&ctx, action, landing, weapon, level, velocity] {
        auto& inventory = ctx.player(action.player);
        auto& avatar = *inventory.avatar;
        statistics::item(ctx, inventory, statistics::used, items::trident);
        if (inventory.slots[action.slot] != weapon) {
            criteria::worn(ctx, action.player, inventory.slots[action.slot], weapon);
            inventory.slots[action.slot] = weapon;
            record_slot(ctx, inventory, action.slot);
        }
        avatar.spin_motion = velocity;
        avatar.spin_ticks = 20;
        avatar.spin_slot = action.slot;
        avatar.spin_weapon = weapon;
        if (avatar.position != landing) {
            avatar.position = landing;
            avatar.on_ground = false;
            ctx.relocate_player(action.player, landing);
        }
        const auto cell = contracts::block_of(landing);
        ctx.record(TraceKind::trident_spin_sound, cell, action.player.hi, action.player.lo, level);
        ctx.record(TraceKind::player_impulse, cell, contracts::double_bits(velocity.x),
                   contracts::double_bits(velocity.y), contracts::double_bits(velocity.z));
    };
}
// Clip in the same axis order as ordinary movement. Separate sweeps keep
// the cell search linear even on a high-level diagonal launch.
Vec3 spin_path(RuleContext& ctx, const physics::Aabb& box, Vec3 impulse) {
    const physics::ShapeAt shapes = [&](BlockPos cell) -> std::span<const registry::Box> {
        if (!ctx.world().contains_y(cell.y) || !contracts::within_border(cell)) return {};
        return physics::collision_boxes(ctx.block(cell), cell, ctx.bundle());
    };
    auto path = physics::collide(box, {0, impulse.y, 0}, shapes);
    const auto clip_x = [&] { path.x = physics::collide(box.move(path), {impulse.x, 0, 0}, shapes).x; };
    const auto clip_z = [&] { path.z = physics::collide(box.move(path), {0, 0, impulse.z}, shapes).z; };
    if (std::abs(impulse.x) < std::abs(impulse.z)) {
        clip_z();
        clip_x();
    } else {
        clip_x();
        clip_z();
    }
    return path;
}
} // namespace

void spin_step(RuleContext& ctx, PlayerInventory& inv, const player::TickState& pose, std::uint64_t admission) {
    auto& a = *inv.avatar;
    if (!a.spin_ticks) return;
    const auto launch = a.spin_motion;
    a.spin_motion = {};
    if (!a.living.dead && a.game_mode != 3 && !a.sleeping_at && !a.awaiting_credits) {
        // The launch width is a float. Its rounding is observable both
        // at the far face of a target and at a wall before the target.
        const auto stance = player::body(a.position, pose.pose.id());
        const auto box = physics::box_at(a.position, .6f, stance.max_y - stance.min_y);
        const auto path = launch != Vec3{} ? spin_path(ctx, box, launch) : Vec3{};
        const bool wall = path.x != launch.x || path.z != launch.z;
        const Vec3 end{a.position.x + path.x, a.position.y + path.y, a.position.z + path.z};
        auto area = box.expand_towards(path.x, path.y, path.z);
        if (pose.movement && pose.movement->level == a.dimension && pose.movement->to == a.position) {
            const auto start = physics::box_at(pose.movement->from, .6f, stance.max_y - stance.min_y);
            area = {std::min(area.min_x, start.min_x), std::min(area.min_y, start.min_y), std::min(area.min_z, start.min_z),
                    std::max(area.max_x, start.max_x), std::max(area.max_y, start.max_y), std::max(area.max_z, start.max_z)};
        }
        const bool landed = launch.y < 0 && path.y > launch.y;
        if (!spin_attack(ctx, inv, area, end, landed, admission) && !wall && --a.spin_ticks) return;
    }
    a.spin_ticks = a.spin_slot = 0;
    a.spin_weapon = {};
}

contracts::Result<std::function<void()>> plan_spin_tick(
    RuleContext& ctx, contracts::PlayerKey key, const AvatarPoses* poses, std::uint64_t admission) {
    const auto* inv = ctx.peek_player(key);
    const auto presence = ctx.presence_of(key);
    if (!poses || !inv || !inv->avatar || !inv->avatar->spin_ticks || !presence || presence->spectator ||
        inv->avatar->position != presence->position || inv->avatar->dimension != ctx.dimension())
        return std::unexpected(contracts::ErrorCode::not_usable);
    return [&ctx, key, poses, admission] {
        auto& player = ctx.player(key);
        spin_step(ctx, player, poses->get(key), admission);
        if (player.avatar->living.dead) ctx.remove_dead_player(key);
    };
}

contracts::Result<std::function<void()>> plan_trident(
    RuleContext& ctx, const contracts::PlayerTrident& action, const AvatarPoses* poses) {
    using contracts::ErrorCode;
    if (!poses || action.ticks < 10) return std::unexpected(ErrorCode::not_usable);
    const auto* inv = ctx.peek_player(action.player);
    const auto presence = ctx.presence_of(action.player);
    if (!inv || !inv->avatar || !presence || presence->spectator) return std::unexpected(ErrorCode::not_usable);
    const auto& a = *inv->avatar;
    const bool creative = a.game_mode == 1;
    if (a.living.dead || a.living.health <= 0 || a.awaiting_credits || a.sleeping_at || a.dimension != ctx.dimension() ||
        a.position != presence->position || a.held > 8 || a.held != presence->held || (!creative && !survival_like(a.game_mode)) ||
        (action.slot != contracts::offhand_slot && action.slot != contracts::hotbar_first + a.held))
        return std::unexpected(ErrorCode::not_usable);
    const auto use = trident_use(*inv, action.slot, ctx.data());
    if (!use || !item_wear::fits(inv->slots[action.slot], ctx.bundle().protocol))
        return std::unexpected(ErrorCode::not_usable);
    auto hand = inv->slots[action.slot];
    if (!creative && item_wear::limit(hand) && !spares_durability(hand, ctx.data(), action.stream))
        item_wear::one(hand);
    const auto pose = poses->get(action.player).pose.id();
    if (use->riptide) return spin(ctx, action, a, hand, pose, use->riptide);
    auto at = a.position;
    at.y += player::tall(pose == 3 ? 0.4f : pose == 5 ? 1.27f : 1.62f, pose);
    at.y -= 0.1f;
    if (!contracts::within_border(at) || !entity_level(ctx, at.y)) return std::unexpected(ErrorCode::out_of_bounds);
    if (!ctx.chunk_generation(contracts::chunk_of(contracts::block_of(at)))) return std::unexpected(ErrorCode::unloaded_chunk);
    if (!ctx.final_ids() || !ctx.can_spawn_linked(1)) return std::unexpected(ErrorCode::not_usable);
    LevelRandom random(std::bit_cast<std::int64_t>(action.stream));
    Entity spear(EntityKind::trident);
    auto& t = spear.trident();
    t.owner = action.player;
    t.pickup = creative ? 2 : 1;
    t.fire = ctx.bundle().protocol == 769 ? -1 : 0;
    t.projectile = hand;
    // A normally nonstackable weapon may carry a max_stack_size override.
    // Only the later release splits off a single item before launch.
    if (ctx.bundle().protocol == 772) t.projectile.count = 1;
    if (!creative) {
        hand.count -= t.projectile.count;
        if (!hand.count) hand = {};
    }
    spear.position = at;
    const auto v = projectile_velocity(random, action.yaw, action.pitch, 2.5f);
    t.yaw = arrow_angle(v.z, v.x);
    t.pitch = arrow_angle(std::hypot(v.x, v.z), v.y);
    const auto dv = a.recent_motion;
    spear.velocity = {v.x + dv.x, v.y + (a.on_ground ? 0 : dv.y), v.z + dv.z};
    if (!valid_velocity(spear.velocity)) return std::unexpected(ErrorCode::out_of_bounds);
    keep_random(spear, random);
    return [&ctx, action, hand, creative, spear, origin = a.position] {
        const auto id = ctx.spawn_entity(spear);
        record_spawn(ctx, id, spear);
        projectile_sound(ctx, TraceKind::trident_throw_sound, id, origin, 1.f);
        auto& inventory = ctx.player(action.player);
        statistics::item(ctx, inventory, statistics::used, items::trident);
        if (!creative) {
            criteria::worn(ctx, action.player, inventory.slots[action.slot], spear.trident().projectile);
            inventory.slots[action.slot] = hand;
            record_slot(ctx, inventory, action.slot);
        }
    };
}
} // namespace detail
} // namespace circuit::gameplay
