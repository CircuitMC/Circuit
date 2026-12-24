// SPDX-License-Identifier: AGPL-3.0-only
#include "raid.hpp"
#include "internal.hpp"
#include "statistics.hpp"
#include "village_range.hpp"
#include <circuit/gameplay/living.hpp>
#include <algorithm>
#include <cmath>
#include <limits>

namespace circuit::gameplay::detail::raids {
using namespace contracts;
namespace {

const Entity* lookup(RuleContext& ctx, PlayerKey key) {
    const auto* e = ctx.find_leash_holder({key.hi, key.lo});
    return e && (raider(e->kind) || e->kind == EntityKind::witch) ? e : nullptr;
}

void finish(RuleContext& ctx, Raid& r, RaidStatus outcome) {
    r.status = outcome;
    r.spawn.reset();
    const auto event = outcome == RaidStatus::victory ? TraceKind::raid_victory :
                       outcome == RaidStatus::loss ? TraceKind::raid_loss : TraceKind::raid_stop;
    ctx.record(event, r.center, r.id, r.omen, r.groups);
    if (outcome == RaidStatus::victory) {
        for (auto hero : r.heroes) {
            const auto here = ctx.presence_of(hero);
            if (!here || here->spectator) continue;
            const auto* inv = ctx.peek_player(hero);
            if (!inv || !inv->avatar || inv->avatar->living.dead || inv->avatar->game_mode == 3) continue;
            auto& life = ctx.player(hero).avatar->living;
            if (living::give(life, 31, {std::max(0, r.omen - 1), 48000, false, false, true}))
                ctx.record(TraceKind::raid_hero, block_of(here->position), hero.hi, hero.lo, r.omen);
            statistics::award(ctx, ctx.player(hero), "minecraft:raid_win");
            ctx.credit(hero, {.trigger = "minecraft:hero_of_the_village"});
        }
    }
}

void release(RuleContext& ctx, Raid& r) {
    for (const auto& m : r.members)
        if (const auto* e = lookup(ctx, m.uuid)) leave(*ctx.entity(e->id));
    r.members.clear();
}

bool update_members(RuleContext& ctx, Raid& r) {
    bool deaths{};
    const auto p = r.center;
    const bool sweep = r.ticks % 20 == 0;
    std::erase_if(r.members, [&](RaidMember& m) {
        const auto* e = lookup(ctx, m.uuid);
        if (!e) {
            if (sweep) r.total = std::max(0.f, r.total - m.health);
            return sweep;
        }
        m.health = e->mob().health;
        if (m.health <= 0.f) { deaths = true; return true; }
        if (!sweep) return false;
        const auto pos = block_of(e->position);
        if (std::hypot(double(pos.x)-p.x, double(pos.y)-p.y, double(pos.z)-p.z) < 112.) return false;
        r.total = std::max(0.f, r.total - m.health);
        leave(*ctx.entity(e->id));
        return true;
    });
    return deaths;
}

bool relocate(RuleContext& ctx, Raid& r) {
    const auto sites = village::occupied(ctx, r.center, 47);
    double nearest = std::numeric_limits<double>::infinity();
    auto next = r.center;
    for (auto poi : sites) {
        if (village::inside(r.center, poi)) return true;
        if (!village::inside(r.center, poi, 2)) continue;
        auto mid = chunk_of(poi);
        const BlockPos p{mid.x*16+8, chunk_of({poi.y,0,0}).x*16+8, mid.z*16+8};
        const auto d = std::hypot(double(p.x)-r.center.x, double(p.y)-r.center.y, double(p.z)-r.center.z);
        if (d < nearest) { nearest = d; next = p; }
    }
    if (!std::isfinite(nearest)) return false;
    r.center = next;
    r.spawn.reset();
    return true;
}

void recruit(RuleContext& ctx, Raid& r) {
    if (!r.started || r.members.empty() || r.ticks % 20) return;
    const auto p = r.center;
    auto& level = *raids::level(ctx);
    for (auto id : ctx.entities_in_cells({p.x-96,p.y-96,p.z-96}, {p.x+96,p.y+96,p.z+96})) {
        const auto* e = ctx.peek_entity(id);
        if (!e || (!raider(e->kind) && e->kind != EntityKind::witch) || e->mob().health <= 0.f ||
            e->mob().activity.idle_ticks > 600 || e->uuid == entity::Uuid{} || r.members.size() >= 65535) continue;
        if (raider(e->kind)) {
            const auto& role = std::get<RaiderData>(e->mob().equipped().profile.data);
            if (!role.can_join || role.raid) continue;
        } else if (!e->mob().witch().can_join_raid) continue;
        const auto pos = block_of(e->position);
        if (at(level, pos) != &r || joined(ctx, *e) || !ctx.runs_entities(chunk_of(pos))) continue;
        const auto key = PlayerKey{e->uuid.high, e->uuid.low};
        r.members.push_back({key, e->mob().health, r.groups});
        r.total += e->mob().health;
        if (raider(e->kind)) {
            auto& role = std::get<RaiderData>(ctx.entity(id)->mob().edit_equipped().profile.data);
            role.raid = r.id;
            role.wave = r.groups;
        }
    }
}
void advance(RuleContext& ctx, Raid& r) {
    if (r.status != RaidStatus::ongoing) {
        if (r.status != RaidStatus::stopped && ++r.celebration >= 600) finish(ctx, r, RaidStatus::stopped);
        return;
    }
    r.active = ctx.chunk_generation(chunk_of(r.center)).has_value();
    if (!r.active) return;
    if (r.ticks >= 47999) return finish(ctx, r, RaidStatus::stopped);
    ++r.ticks;
    if (!relocate(ctx, r)) return finish(ctx, r, r.started ? RaidStatus::loss : RaidStatus::stopped);
    const bool was_empty = r.members.empty();
    const auto deaths = update_members(ctx, r);
    recruit(ctx, r);
    if (!r.members.empty()) return;
    if (r.groups < r.limit()) {
        if (!r.cooldown && (was_empty || deaths) && r.started) {
            r.cooldown = 300;
            return;
        }
        attempt(ctx, r);
    } else if (r.post >= 40) finish(ctx, r, RaidStatus::victory);
    else ++r.post;
}
} // namespace

EntityId spawn_saved(RuleContext& ctx, Entity body) {
    Raid* raid{};
    std::uint8_t wave{};
    if (raider(body.kind)) {
        const auto& role = std::get<RaiderData>(body.mob().equipped().profile.data);
        auto* l = level(ctx);
        if (l && role.raid && role.wave > 0 && body.mob().health > 0.f) {
            const auto found = std::ranges::find(l->events, role.raid, &Raid::id);
            if (found != l->events.end() && found->status != RaidStatus::stopped && role.wave <= found->groups &&
                found->members.size() < 65535) {
                raid = &*found;
                wave = static_cast<std::uint8_t>(role.wave);
            }
        }
        if (role.raid && !raid) std::get<RaiderData>(body.mob().edit_equipped().profile.data).raid = 0;
    }
    const auto id = ctx.spawn_entity(body);
    detail::record_spawn(ctx, id, body);
    if (raid) {
        const auto* live = ctx.peek_entity(id);
        // The list knows its members by their identity.
        if (live->uuid == entity::Uuid{}) std::get<RaiderData>(ctx.entity(id)->mob().edit_equipped().profile.data).raid = 0;
        else raid->members.push_back({{live->uuid.high, live->uuid.low}, live->mob().health, wave});
    }
    return id;
}

void tick(RuleContext& ctx, const std::map<contracts::PlayerKey, Presence>* present) {
    auto* state = ctx.raid_state();
    if (!state) return;
    auto* l = level(ctx);
    if (l && !l->empty()) {
        l->clock = l->clock == INT32_MAX ? INT32_MIN : l->clock + 1;
        const bool stop = !ctx.difficulty() || ctx.game_rule("disableRaids");
        for (auto& r : l->events) {
            if (stop && r.status != RaidStatus::stopped) finish(ctx, r, RaidStatus::stopped);
            else advance(ctx, r);
            if (r.status == RaidStatus::stopped) release(ctx, r);
        }
        std::erase_if(l->events, [](const Raid& r) { return r.status == RaidStatus::stopped; });
    }
    if (!l && state->marks.empty()) return;
    const auto check = [&](const Presence& p) {
        const auto* inv = ctx.peek_player(p.player);
        if (!inv || !inv->avatar) return;
        if (!state->marks.empty() || living::amplifier(inv->avatar->living, 30))
            omens(ctx, *state, l, p);
    };
    // The two executors already own a key-ordered map. Avoid a copy
    // and allocation per dimension in the usual no-omen case.
    if (present) {
        for (const auto& entry : *present) check(entry.second);
    } else for (const auto& p : ctx.presences()) check(p);
}
} // namespace circuit::gameplay::detail::raids
