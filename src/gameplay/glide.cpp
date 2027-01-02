// SPDX-License-Identifier: AGPL-3.0-only
#include "glide.hpp"
#include "internal.hpp"
#include "item_wear.hpp"
#include "player_internal.hpp"
#include "sensor.hpp"
#include <circuit/gameplay/shifted_shapes.hpp>
#include <circuit/contracts/equippable.hpp>
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/glide.hpp>
#include <circuit/gameplay/sky.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace circuit::gameplay {

bool usable_glider(const contracts::ItemStack& stack, equipment::Slot slot, int protocol) noexcept {
    if (stack.empty() || (protocol != 769 && protocol != 772)) return false;
    const auto& patch = stack.components;
    if (!patch.empty() && patch.protocol() != protocol) return false;
    // Both pinned component registries place the glider unit at 30.
    constexpr std::uint16_t unit = 30;
    if (std::ranges::find(patch.removed(), unit) != patch.removed().end()) return false;
    bool glider = stack.item == items::elytra;
    for (const auto& part : patch.added()) if (part.type == unit) {
        if (!part.value.empty()) return false;
        glider = true;
    }
    if (!glider || contracts::removes_equippable(patch) || !item_wear::fits(stack, protocol)) return false;
    const auto maximum = item_wear::limit(stack);
    if (maximum && stack.damage + 1 >= maximum) return false;
    // A wearer restriction or disabled swapping affects equipping the
    // stack. Neither prevents using a glider already in the right slot.
    if (contracts::has_equippable(patch)) {
        const auto gear = contracts::equippable(patch);
        if (!gear) return false;
        using enum contracts::EquipSlot;
        constexpr std::array slots{mainhand, offhand, feet, legs, chest, head};
        const auto index = static_cast<std::size_t>(slot);
        return index < slots.size() && slots[index] == gear->slot;
    }
    const auto* piece = equipment::wearable(stack.item);
    return piece && piece->slot == slot;
}

contracts::Vec3 glide_motion(contracts::Vec3 m, float yaw, float pitch, bool slow_falling) noexcept {
    constexpr auto radians = std::numbers::pi_v<float> / 180.f;
    const float turn = yaw * radians, tilt = pitch * radians;
    const auto cosine = table_cos(tilt);
    const double x = -table_sin(turn) * cosine, z = table_cos(turn) * cosine;
    const double horizontal = std::sqrt(x * x + z * z);
    const double speed = std::sqrt(m.x * m.x + m.z * m.z);
    const double lift = std::cos(static_cast<double>(tilt));
    const double gravity = slow_falling && m.y <= 0 ? .01 : .08;
    m.y += gravity * (.75 * lift * lift - 1.);
    if (horizontal > 0) {
        // Recover part of a descent, trade forward speed for a climb,
        // then steer towards the view direction using the incoming speed.
        if (m.y < 0) {
            const double gain = -.1 * m.y * lift * lift;
            m.x += x * gain / horizontal;
            m.y += gain;
            m.z += z * gain / horizontal;
        }
        if (pitch < 0) {
            const double cost = -.04 * speed * std::sin(static_cast<double>(tilt));
            m.x -= x * cost / horizontal;
            m.y += 3.2 * cost;
            m.z -= z * cost / horizontal;
        }
        m.x += .1 * (x * speed / horizontal - m.x);
        m.z += .1 * (z * speed / horizontal - m.z);
    }
    return {m.x * .99f, m.y * .98f, m.z * .99f};
}

namespace detail {
namespace {
struct Gliders {
    std::array<std::uint8_t, equipment::slot_count> slots{};
    std::int32_t count{};
};

Gliders worn(RuleContext& ctx, const PlayerInventory& inv, const PlayerAvatar& p) {
    Gliders out;
    if (p.on_ground || p.awaiting_credits || p.sleeping_at || p.living.dead || p.game_mode == 3 || p.held > 8)
        return out;
    static const auto levitation = effects::id("levitation").value();
    if (living::amplifier(p.living, levitation)) return out;
    for (std::size_t i = 0; i < equipment::slot_count; ++i) {
        const auto slot = static_cast<equipment::Slot>(i);
        const auto index = equipment::inventory_slot(slot, p.held);
        if (usable_glider(inv.slots[index], slot, ctx.bundle().protocol)) out.slots[out.count++] = index;
    }
    return out;
}
} // namespace

void request_glide(RuleContext& ctx, PlayerInventory& inv, PlayerAvatar& p, player::Pose pose) {
    if (!p.glide && worn(ctx, inv, p).count && !water_at(ctx, player::body(p.position, pose.id())).inside) {
        p.glide.emplace().motion.y = p.vertical_motion;
    } else {
        p.glide.reset();
    }
    ctx.record(contracts::TraceKind::player_glide, contracts::block_of(p.position), inv.player.hi, inv.player.lo,
               p.glide.has_value());
}

void glide_turn(RuleContext& ctx, PlayerInventory& inv, PlayerAvatar& p) {
    const auto gear = worn(ctx, inv, p);
    if (!gear.count) {
        p.glide.reset();
        return;
    }
    auto& flight = *p.glide;
    if (++flight.wear_ticks == 20) {
        flight.wear_ticks = 0;
        if (survival_like(p.game_mode)) {
            const auto index = gear.count == 1 ? 0 : ctx.random_int(gear.count);
            player::damage_slot(ctx, inv, gear.slots[index], 1);
        }
    }
    if (flight.wear_ticks % 10 == 0) vibration::player_event(ctx, vibration::Event::elytra_glide, p.position, inv.player);
    static const auto slow = effects::id("slow_falling").value();
    // The server tests this turn's predicted sweep for an impact, while
    // the next accepted position packet still determines the actual feet.
    const auto incoming = flight.motion;
    auto next = glide_motion(incoming, p.yaw, p.pitch, living::amplifier(p.living, slow).has_value());
    const physics::ShapeAt shapes = [&](BlockPos cell) -> std::span<const registry::Box> {
        if (!ctx.world().contains_y(cell.y) || !contracts::within_border(cell)) return {};
        return physics::collision_boxes(ctx.block(cell), cell, ctx.bundle());
    };
    const auto clipped = physics::collide(player::body(p.position, 1), next, shapes);
    const bool wall = clipped.x != next.x || clipped.z != next.z;
    if (clipped.x != next.x) next.x = 0;
    if (clipped.z != next.z) next.z = 0;
    if (clipped.y != next.y) next.y = 0;
    flight.motion = next;
    p.vertical_motion = std::clamp(next.y, -4., 0.);
    if (next.y > -.5) p.fall_distance = std::min(p.fall_distance, 1.);
    if (wall) {
        const auto speed = [](Vec3 v) { return std::sqrt(v.x * v.x + v.z * v.z); };
        const double lost = speed(incoming) - speed(next);
        const float amount = static_cast<float>(10. * lost - 3.);
        if (amount > 0) player::hit(ctx, inv, p, Harm::fly_into_wall, amount);
    }
}
} // namespace detail
} // namespace circuit::gameplay
