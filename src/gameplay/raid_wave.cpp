// SPDX-License-Identifier: AGPL-3.0-only
#include "raid_wave.hpp"
#include "mount.hpp"
#include "creeper.hpp"
#include "internal.hpp"
#include "patrol_captain.hpp"
#include "village_range.hpp"
#include "monster_habitat.hpp"
#include <circuit/gameplay/light.hpp>
#include <algorithm>
#include <cmath>
#include <numbers>

namespace circuit::gameplay::detail::raids {
using namespace contracts;

std::vector<Entry> roster(RuleContext& ctx, const Raid& r) {
    using enum EntityKind;
    // Bases exclude riders. The optional last wave repeats the final
    // normal group, with a separate trial for a further ravager.
    constexpr int axes[]{0,0,2,0,1,4,2,5}, bows[]{0,4,3,3,4,4,4,2};
    constexpr int magic[]{0,0,0,0,0,1,1,2}, potions[]{0,0,0,0,3,0,0,1};
    const int wave = std::min<int>(r.waves, r.groups + 1);
    if (wave < 1 || wave > 7 || r.groups >= r.limit()) return {};
    const auto mode = ctx.difficulty();
    const auto extra = [&]() {
        if (mode == 1 && ctx.random_int(2) == 0) return 0;
        return ctx.random_int(mode == 3 ? 3 : 2);
    };
    std::vector<Entry> result;
    const auto add = [&](EntityKind kind, int n) { result.insert(result.end(), n, {kind}); };
    add(vindicator, axes[wave] + (mode == 1 && wave == 1 ? 0 : extra()));
    add(evoker, magic[wave]);
    add(pillager, bows[wave] + extra());
    add(witch, potions[wave] + (wave > 2 && wave != 4 && mode != 1 ? ctx.random_int(2) : 0));
    if (wave == 3) add(ravager, 1);
    if (wave == 5) {
        add(ravager, 1);
        result.push_back({pillager, true});
    }
    if (wave == 7) {
        add(ravager, 1);
        result.push_back({evoker, true});
        add(ravager, 1);
        result.push_back({vindicator, true});
    }
    if (r.groups == r.waves && mode != 1 && ctx.random_int(2)) add(ravager, 1);
    return result;
}
namespace {

std::optional<BlockPos> choose(RuleContext& ctx, const Raid& r, int attempts) {
    const auto p = r.center;
    const auto radius = 96. * r.cooldown / 300.;
    for (int i = 0; i < attempts; ++i) {
        const auto angle = ctx.random_float() * 2. * std::numbers::pi;
        auto q = p;
        q.x += static_cast<int>(std::floor(std::cos(angle)*radius)) + ctx.random_int(5);
        q.z += static_cast<int>(std::floor(std::sin(angle)*radius)) + ctx.random_int(5);
        if (!within_border(q) || !ctx.runs_entities(chunk_of(q))) continue;
        const auto top = ctx.column_top(q.x, q.z);
        if (!top) continue;
        q.y = *top;
        while (q.y >= ctx.world().min_y && !motion_blocking_no_leaves(ctx.block(q))) --q.y;
        ++q.y;
        if (!ctx.world().contains_y(q.y+2) || q.y <= ctx.world().min_y ||
            std::abs(double(q.y)-p.y) >= 96. || (r.cooldown > 40 && village::nearby(ctx, q))) continue;
        if (spawning::monster_floor(ctx.block(q.relative(Direction::down)), ctx.bundle().schema.content_release) ||
            village::site_name(ctx.block(q)) == "snow") return q;
    }
    return {};
}

void weapons(RuleContext& ctx, const Raid& r, Entity& actor) {
    const auto* data = ctx.data();
    if (!data || !data->enchanted || (actor.kind != EntityKind::pillager &&
        actor.kind != EntityKind::vindicator)) return;
    constexpr float chance[]{0,0,.1f,.25f,.5f,.75f};
    if (ctx.random_float() >= chance[r.omen]) return;
    std::vector<std::pair<std::string, std::int32_t>> list;
    if (actor.kind == EntityKind::vindicator) list.emplace_back("minecraft:sharpness", r.groups > 5 ? 2 : 1);
    else {
        if (r.groups >= 4) list.emplace_back("minecraft:quick_charge", r.groups > 5 ? 2 : 1);
        if (r.groups > 5) list.emplace_back("minecraft:multishot", 1);
    }
    if (!list.empty())
        if (auto components = data->enchanted(list))
            actor.mob().edit_equipped().profile.gear[0].components = std::move(*components);
}

void launch(RuleContext& ctx, Raid& r) {
    const auto at = *r.spawn;
    const auto wave = roster(ctx, r);
    if (wave.empty() || !ctx.can_spawn_linked(static_cast<unsigned>(wave.size()))) {
        r.cooldown = 1;
        return;
    }
    ++r.groups;
    r.post = 0;
    r.spawn.reset();
    r.total = 0;
    r.started = true;
    bool captain{};
    EntityId mount{};
    for (const auto entry : wave) {
        Entity e{entry.kind};
        e.position = entry.riding ? mounts::jockey_seat(*ctx.peek_entity(mount)) : Vec3{at.x+.5, double(at.y), at.z+.5};
        prepare_hostile_mob(ctx, e);
        if (e.kind == EntityKind::witch) e.mob().edit_witch().can_join_raid = true;
        else {
            auto& a = std::get<RaiderData>(e.mob().edit_equipped().profile.data);
            a.raid = r.id;
            a.wave = r.groups;
            if (!captain && !entry.riding && lead_patrol(e, ctx.data())) {
                captain = true;
                a.patrolling = true;
            }
            weapons(ctx, r, e);
        }
        const auto id = ctx.spawn_entity(e);
        const auto& actor = *ctx.peek_entity(id);
        const PlayerKey uuid{actor.uuid.high, actor.uuid.low};
        r.members.push_back({uuid, actor.mob().health, r.groups});
        r.total += actor.mob().health;
        if (actor.kind == EntityKind::ravager) mount = id;
        if (entry.riding) {
            ctx.entity(mount)->mob().edit_equipped().jockey = id;
            ctx.bind_vehicle(id, mount);
        }
        record_spawn(ctx, id, actor);
    }
    ctx.record(TraceKind::raid_horn, at, r.id, r.groups, r.members.size());
}
} // namespace

void attempt(RuleContext& ctx, Raid& raid) {
    if (raid.spawn && !ctx.runs_entities(chunk_of(*raid.spawn))) raid.spawn.reset();
    if (raid.cooldown) {
        if (!raid.spawn && raid.cooldown % 5 == 0) raid.spawn = choose(ctx, raid, 8);
        if (--raid.cooldown) return;
    }
    if (!raid.spawn) raid.spawn = choose(ctx, raid, 20);
    if (raid.spawn) launch(ctx, raid);
    else {
        raid.status = RaidStatus::stopped;
        ctx.record(TraceKind::raid_stop, raid.center, raid.id, raid.omen, raid.groups);
    }
}
} // namespace circuit::gameplay::detail::raids
