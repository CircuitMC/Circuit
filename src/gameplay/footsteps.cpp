// SPDX-License-Identifier: AGPL-3.0-only
#include "footsteps.hpp"
#include "internal.hpp"
#include "item_wear.hpp"
#include "player_internal.hpp"
#include <bit>
#include <stdexcept>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/player.hpp>
#include <circuit/gameplay/vibration.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::gameplay::detail::footsteps {
using namespace contracts;
namespace {
struct Boots {
    std::uint8_t frost{};
    double radius{};
    std::uint8_t soul{};
    const enchantments::SoulSpeed* trail{};
};

Boots effects(const GameData* data, const ItemStack& item) {
    Boots applied;
    if (!data || !data->enchantments_of || item.empty() || item.components.empty()) return applied;
    for (const auto& [key, level] : data->enchantments_of(item.components, false)) {
        if (level <= 0 || level > 255) continue;
        const auto it = data->enchantment_effects.find(key);
        if (it == data->enchantment_effects.end() ||
            !(it->second.slots & enchantments::slot_bit(equipment::Slot::feet))) continue;
        if (it->second.soul) {
            applied.soul = static_cast<std::uint8_t>(level);
            applied.trail = &*it->second.soul;
        }
        if (it->second.ice_radius) {
            const auto r = it->second.ice_radius->at(level);
            if (std::isfinite(r) && r > 0 && r <= 16) {
                applied.frost = static_cast<std::uint8_t>(level);
                applied.radius = r;
            }
        }
    }
    return applied;
}

void freeze(RuleContext& ctx, Vec3 feet, entity::Uuid owner, double radius) {
    auto center = block_of(feet).relative(Direction::down);
    if (!in_world(ctx.world(), center) || !in_world(ctx.world(), center.relative(Direction::up))) return;
    const auto ice = registry::find_block(ctx.bundle().schema.content_release, "frosted_ice");
    if (!ice) return;
    const auto state = BlockState::registered(registry::block(*ice).default_state);
    const auto r = static_cast<int>(std::ceil(radius));
    const auto people = ctx.presences();
    // The disk uses actual horizontal coordinates, including the
    // fractional part, and the center of each candidate water block.
    for (int dz = -r; dz <= r; ++dz) for (int dx = -r; dx <= r; ++dx) {
        const BlockPos at{center.x + dx, center.y, center.z + dz};
        const auto x = at.x + .5 - feet.x, z = at.z + .5 - feet.z;
        if (x*x + z*z >= radius*radius || !within_border(at) || !ctx.chunk_generation(chunk_of(at))) continue;
        if (ctx.block(at) != blocks::water_source() || !ctx.block(at.relative(Direction::up)).is_air()) continue;
        const physics::Aabb cell{double(at.x), double(at.y), double(at.z), at.x+1., at.y+1., at.z+1.};
        if (std::ranges::any_of(people, [&](const auto& p) {
                return !p.spectator && player::body(p.position, ctx.player_pose(p.player)).intersects(cell);
            })) continue;
        const auto others = entities_intersecting(ctx, cell);
        if (std::ranges::any_of(others, [&](auto id) {
                const auto* e = ctx.peek_entity(id);
                return e && (e->has_ground_body() || e->undead_family() || animal_species(e->kind) || e->fish_family() ||
                             e->is_vehicle() || e->kind == EntityKind::endermite) && entity_box(*e).intersects(cell);
            })) continue;
        // Ordinary placement schedules the ageing tick and notifies neighbors.
        if (set_block(ctx, at, state))
            vibration::offer(ctx, {vibration::Event::block_place, {at.x+.5, at.y+.5, at.z+.5}, owner});
    }
}

bool soul_ground(RuleContext& ctx, Vec3 feet, const enchantments::SoulSpeed& trail) {
    const auto p = block_of(Vec3{feet.x, feet.y-.500001, feet.z});
    if (!in_world(ctx.world(),p)) return false;
    const auto state = ctx.block(p);
    if (!state.is(BlockType::other)) return false;
    const auto key = registry::block_of(state.registry_state());
    if (!key) return false;
    const auto name = registry::game_name(*key);
    return std::ranges::any_of(trail.surfaces, [&](std::string_view block) {
        if (block.starts_with("minecraft:")) block.remove_prefix(10);
        return block == name;
    });
}

struct Step {
    FootstepState state;
    bool changed{}, walking{}, ice{};
};

Step sample(RuleContext& ctx, const FootstepState& last, Boots boots, Vec3 pos, bool grounded, bool excluded, bool flying) {
    Step now;
    if (!boots.frost && !boots.soul) return now;
    now.state = {block_of(pos), boots.frost, boots.soul};
    const bool moved = now.state.cell != last.cell;
    now.ice = boots.frost && grounded && !excluded && (moved || last.frost != boots.frost);
    if (!boots.trail || excluded || flying) return now;
    now.changed = moved || last.soul != boots.soul;
    now.walking = soul_ground(ctx, pos, *boots.trail);
    now.state.traction = now.changed ? now.walking || (last.traction && last.soul == boots.soul && !grounded)
                                    : last.traction;
    return now;
}

struct Cue {
    float x{}, z{}, pitch{};
};
Cue cue(LevelRandom& random, const enchantments::SoulSpeed& trail, float width) {
    Cue out{(random.next_float()-.5f)*width, (random.next_float()-.5f)*width};
    if (random.next_float() < trail.sound_chance) out.pitch = .6f + .4f * random.next_float();
    return out;
}

void publish(RuleContext& ctx, Vec3 pos, Vec3 velocity, Cue effect, bool human) {
    const auto at = block_of(pos);
    const auto pair = [](float a, float b) {
        return std::uint64_t(std::bit_cast<std::uint32_t>(a)) |
               (std::uint64_t(std::bit_cast<std::uint32_t>(b)) << 32);
    };
    // The two horizontal offsets are relative to the foot cell. The sign
    // bit on the sound pitch distinguishes the player sound category.
    ctx.record(TraceKind::soul_step, at, pair(float(pos.x-at.x)+effect.x, float(pos.z-at.z)+effect.z),
               pair(float(velocity.x)*-.2f, float(velocity.z)*-.2f),
               pair(float(pos.y-at.y), human ? -effect.pitch : effect.pitch));
}

bool moving(const Step& state, Vec3 velocity, bool grounded, std::uint64_t tick, Boots gear) {
    return state.walking && grounded && gear.trail && gear.trail->interval &&
           tick % gear.trail->interval == 0 && velocity.x*velocity.x + velocity.z*velocity.z >= 1.e-10;
}

constexpr auto feet_index = static_cast<std::size_t>(equipment::Slot::feet);
const ItemStack& shoe(const Entity& e) {
    return e.undead_family() ? e.undead().loadout.get().equipment[feet_index] :
                               e.mob().equipped().profile.gear[feet_index];
}

void damage(RuleContext& ctx, Entity& e) {
    const auto lost = player::wear(ctx, shoe(e), 1);
    if (!lost) return;
    if (e.undead_family()) {
        auto copy = e.undead().loadout.get();
        if (item_wear::apply(copy.equipment[feet_index], lost) && !e.undead().loadout.set(std::move(copy)))
            throw std::logic_error("invalid worn boots");
    } else {
        auto& boots = e.mob().edit_equipped().profile.gear[feet_index];
        static_cast<void>(item_wear::apply(boots, lost));
    }
    if (shoe(e).empty()) e.footsteps = {};
}
} // namespace

float speed_bonus(const RuleContext& ctx, const Entity& e) {
    if (!e.footsteps.traction || (!e.undead_family() && !equipped_kind(e.kind))) return 0.f;
    const auto boots = effects(ctx.data(), shoe(e));
    return boots.trail ? boots.trail->speed.amount.at(boots.soul) : 0.f;
}

void player_step(RuleContext& ctx, PlayerInventory& inv, PlayerAvatar& p) {
    const auto gear = p.game_mode == 3 ? Boots{} : effects(ctx.data(), inv.slots[8]);
    if (!gear.soul && !gear.frost && !p.footsteps.active()) return;
    const auto step = sample(ctx, p.footsteps, gear, p.position, p.on_ground, p.vehicle.value || p.sleeping_at, inv.profile.flying);
    p.footsteps = step.state;
    if (step.ice) freeze(ctx, p.position, {inv.player.hi, inv.player.lo}, gear.radius);
    if (!gear.trail) return;
    if (step.changed && step.walking && p.on_ground && ctx.random_float() < gear.trail->damage_chance) {
        player::damage_slot(ctx, inv, 8, 1);
        if (inv.slots[8].empty()) { p.footsteps = {}; return; }
    }
    if (moving(step, p.recent_motion, p.on_ground, p.living.ticks_alive, gear)) {
        const auto effect = ctx.random_draws([&](LevelRandom& random) { return cue(random, *gear.trail, .6f); });
        publish(ctx, p.position, p.recent_motion, effect, true);
    }
}

void mob_step(RuleContext& ctx, EntityId id) {
    const auto* e = ctx.peek_entity(id);
    if (!e || e->returns || e->last_tick == ctx.now() || (!e->undead_family() && !equipped_kind(e->kind))) return;
    const auto gear = effects(ctx.data(), shoe(*e));
    if (!gear.soul && !gear.frost && !e->footsteps.active()) return;
    const auto pos = e->position;
    const auto owner = e->uuid;
    const auto step = sample(ctx, e->footsteps, gear, pos, e->on_ground, ctx.vehicle_of(id).value != 0, false);
    const auto wear = step.changed && step.walking && e->on_ground;
    const auto active = moving(step, e->velocity, e->on_ground, e->tick_count, gear);
    if (!wear && !active && e->footsteps == step.state) return;
    auto& actor = *ctx.entity(id);
    actor.footsteps = step.state;
    if (gear.trail && (wear || active)) {
        auto random = own_random(actor);
        if (wear && random.next_float() < gear.trail->damage_chance) damage(ctx, actor);
        if (active && !shoe(actor).empty()) {
            const auto box = entity_box(actor);
            publish(ctx, pos, actor.velocity, cue(random, *gear.trail, float(box.max_x-box.min_x)), false);
        }
        keep_random(actor, random);
    }
    if (step.ice) freeze(ctx, pos, owner, gear.radius);
}
} // namespace circuit::gameplay::detail::footsteps
