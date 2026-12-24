// SPDX-License-Identifier: AGPL-3.0-only
#include "mount.hpp"
#include "creeper.hpp"
#include "internal.hpp"
#include "regional_difficulty.hpp"
#include "zombie.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/reward_loot.hpp>
#include <algorithm>
#include <array>

namespace circuit::gameplay::detail::mounts {
using namespace contracts;
namespace {
float difficulty(RuleContext& ctx, Vec3 at) {
    return regional_difficulty(ctx.difficulty(), ctx.sky().day_time, ctx.inhabited_time(chunk_of(block_of(at))));
}

Entity horse(RuleContext& ctx, Vec3 feet, bool armed) {
    Entity e{EntityKind::skeleton_horse};
    e.position = feet;
    e.last_tick = ctx.now();
    auto& m = e.mob();
    m.persistent = !armed;
    if (!armed) prepare_hostile_mob(ctx, e);
    else keep_random(e, LevelRandom{ctx.random_draws([](auto& r) { return r.next_long(); })});
    auto& h = std::get<MountData>(m.edit_equipped().profile.data);
    h.trap = armed;
    h.tame = !armed;
    return e;
}

Entity archer(RuleContext& ctx, Vec3 at, float special) {
    Entity rider{EntityKind::skeleton};
    rider.position = at;
    rider.last_tick = ctx.now();
    prepare_undead(ctx, rider);
    auto& m = rider.skeleton();
    m.persistent = true;
    auto load = m.loadout.get();
    load.equipment[5] = {items::iron_helmet, 1};
    if (ctx.bundle().protocol == 769) load.drop_chances.fill(.085f);
    else load.drop_chances[5] = .085f;
    if (const auto* data = ctx.data(); data && !data->table_enchantments.empty() && data->with_enchantments) {
        RewardRandom random{own_random(rider)};
        for (auto slot : {0, 5}) {
            const int level = 5 + static_cast<int>(special * random.next_int(18));
            if (!enchant_reward(*data, random, load.equipment[slot], level, data->table_enchantments))
                throw std::logic_error("cannot enchant a skeleton horseman's gear");
        }
        keep_random(rider, random.level);
    }
    if (!m.loadout.set(std::move(load))) throw std::logic_error("invalid skeleton horseman");
    return rider;
}

bool near(RuleContext& ctx, Vec3 p) {
    const auto sq = [](double x) { return x*x; };
    for (const auto& who : ctx.presences()) {
        if (who.spectator) continue;
        const auto a = who.position;
        if (sq(a.x - p.x) + sq(a.y - p.y) + sq(a.z - p.z) >= 100.) continue;
        const auto* inv = ctx.peek_player(who.player);
        if (inv && inv->avatar && !inv->avatar->living.dead && inv->avatar->game_mode != 3 &&
            !inv->avatar->awaiting_credits && inv->avatar->dimension == ctx.dimension()) return true;
    }
    return false;
}
} // namespace

// Java skeleton horse traps (Minecraft Wiki, Skeleton Horse). The
// weather caller has already excluded rods and command/channeling bolts.
bool storm_trap(RuleContext& ctx, Vec3 feet) {
    if (ctx.bundle().rules->id != portal_rules || !ctx.difficulty() || !ctx.game_rule("doMobSpawning") ||
        ctx.biome_at(block_of(feet)) == "minecraft:mushroom_fields" ||
        !ctx.final_ids() || !ctx.can_spawn_linked(2) || !ctx.chunk_generation(chunk_of(block_of(feet))) ||
        ctx.random_double() >= .01 * difficulty(ctx, feet)) return false;
    const auto body = horse(ctx, feet, true);
    const auto id = ctx.spawn_entity(body);
    record_spawn(ctx, id, body);
    return true;
}

void spring_trap(RuleContext& ctx, EntityId id) {
    const auto* original = ctx.peek_entity(id);
    if (!original || original->kind != EntityKind::skeleton_horse || original->returns ||
        original->mob().no_ai || !original->mob().health || original->jockey().value ||
        passengers(*original)[0] != PlayerKey{} || ctx.vehicle_of(id).value ||
        !std::get<MountData>(original->mob().equipped().profile.data).trap) return;
    const auto feet = original->position;
    const auto seat = jockey_seat(*original);
    if (!near(ctx, feet) || !ctx.world().contains_position_y(seat.y) ||
        !ctx.final_ids() || !ctx.can_spawn_linked(8)) return;

    // Construct all seven living additions before disarming the trap.
    const auto special = std::clamp((difficulty(ctx, feet) - 2.f) * .5f, 0.f, 1.f);
    std::array<Entity, 3> mounts;
    std::array<Entity, 4> riders;
    auto random = own_random(*original);
    const auto offset = [&] {
        const auto first = random.next_double();
        return (first - random.next_double()) * 1.1485;
    };
    for (unsigned i = 0; i < riders.size(); ++i) {
        if (i) {
            auto& extra = mounts[i - 1];
            extra = horse(ctx, feet, false);
            extra.mob().spawn_guard = 50;
            extra.velocity = {offset(), 0., offset()};
        }
        riders[i] = archer(ctx, seat, special);
        // The first archer rides an already ticking horse. Its initial
        // passenger turn precedes the first turns of the new horses.
        riders[i].skeleton().spawn_guard = i ? 50 : 49;
        if (!i) {
            riders[i].tick_count = 1;
            riders[i].skeleton().cooled = ctx.bundle().protocol == 769;
            riders[i].velocity.y = -.08 * .98f;
        }
    }
    auto& base = *ctx.entity(id);
    auto& p = base.mob().edit_equipped().profile;
    auto& h = std::get<MountData>(p.data);
    h.trap = false;
    h.tame = true;
    p.age = 0;
    keep_random(base, random);
    const auto bolt = spawn_lightning(ctx, feet, true, true);
    for (unsigned i = 0; i < riders.size(); ++i) {
        auto carrier = id;
        if (i) {
            carrier = ctx.spawn_entity(mounts[i - 1]);
            record_spawn(ctx, carrier, mounts[i - 1]);
        }
        const auto rider = ctx.spawn_entity(riders[i]);
        record_spawn(ctx, rider, riders[i]);
        ctx.entity(carrier)->mob().edit_equipped().jockey = rider;
        ctx.bind_vehicle(rider, carrier);
        ctx.record(TraceKind::horse_trap, block_of(feet), carrier.value, rider.value, bolt.value);
    }
}
} // namespace circuit::gameplay::detail::mounts
