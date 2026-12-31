// SPDX-License-Identifier: AGPL-3.0-only
#include "hive.hpp"
#include "bees.hpp"
#include <circuit/gameplay/game_data.hpp>
#include "internal.hpp"
#include <circuit/gameplay/campfire.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/hive_resident.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::gameplay::detail::hives {
using namespace contracts;
using wildlife::Bee;
bool smoked(BlockPos p, const std::function<std::optional<BlockState>(BlockPos)>& read, std::string_view release) {
    bool covered = false;
    for (int depth = 1; depth <= 5; ++depth) {
        p = p.relative(Direction::down);
        const auto state = read(p);
        if (!state || state->is_unloaded()) return false;
        if (is_campfire(*state)) {
            for (const auto& [key, value] : registry::properties(state->registry_state()))
                if (key == "lit" && value == "true") return true;
        }
        if (covered) return false;
        // Smoke rises past a carpet, not past a slab, a fence or a hopper.
        for (const auto& b : physics::collision_boxes(*state, release))
            if (b.max_y - b.min_y > .0625 && b.min_x < .625 && b.max_x > .375 && b.min_z < .625 && b.max_z > .375) covered = true;
    }
    return false;
}

namespace {
bool night_or_rain(RuleContext& ctx) {
    return ctx.dimension() == DimensionId::overworld && (ctx.sky().raining || ctx.sky().darken >= 4);
}

bool wants_home(RuleContext& ctx, const Bee& b) {
    return !b.stay_out && !b.stung && !b.anger &&
           (b.nectar || b.pollination > 3600 || night_or_rain(ctx));
}

Vec3 center(BlockPos p) { return {p.x + .5, p.y + .5, p.z + .5}; }

bool available(RuleContext& ctx, BlockPos p) {
    if (!ctx.world().contains_y(p.y) || !within_border(p) || !hive_block(ctx.block(p))) return false;
    const auto* box = ctx.peek_block_entity(p);
    return box && box->hive && box->hive->bees.size() < 3;
}

// A bee can remember a nest across unloads. Search loaded cells only,
// retaining the first equally close candidate in a stable order.
std::optional<BlockPos> nearest(RuleContext& ctx, BlockPos origin) {
    std::optional<BlockPos> found;
    int best = 8 * 8 + 1;
    for (int y = -8; y <= 8; ++y) for (int x = -8; x <= 8; ++x) {
        if (x*x + y*y >= best) continue;
        for (int z = -8; z <= 8; ++z) {
            const int d = x*x + y*y + z*z;
            if (d >= best) continue;
            const BlockPos p{origin.x + x, origin.y + y, origin.z + z};
            if (available(ctx,p)) {
                found = p;
                best = d;
            }
        }
    }
    return found;
}

std::string property(BlockState s, std::string_view key) {
    if (const auto state = physics::registry_state_of(s))
        for (const auto& [k, v] : registry::properties(*state)) if (k == key) return v;
    return {};
}

Direction mouth(BlockState s) {
    const auto face = property(s, "facing");
    if (face == "west") return Direction::west;
    if (face == "east") return Direction::east;
    if (face == "south") return Direction::south;
    return Direction::north;
}

void deposit(RuleContext& ctx, BlockPos p) {
    const auto s = ctx.block(p);
    if (!hive_block(s)) return;
    auto props = registry::properties(s.registry_state());
    for (auto& [k,v] : props) {
        if (k != "honey_level" || v == "5") continue;
        const int amount = ctx.random_int(100) == 0 ? 2 : 1;
        v = std::to_string(std::min(5, v.front() - '0' + amount));
        const auto block = registry::block_of(s.registry_state());
        if (block) if (const auto next = registry::state_of(*block, props))
            set_block(ctx, p, BlockState::registered(*next));
        return;
    }
}

bool smoky(RuleContext& ctx, BlockPos p) {
    return smoked(p, [&](BlockPos at) { return ctx.world().contains_y(at.y) ? std::optional(ctx.block(at)) : std::nullopt; },
                  ctx.bundle().schema.content_release);
}

apiary::Bee resident(const Entity& actor) {
    const auto& m = actor.mob();
    const auto& p = m.equipped().profile;
    const auto& b = wildlife::as<Bee>(p);
    apiary::Bee saved;
    saved.fields = apiary::Bee::regular;
    saved.nectar = b.nectar;
    saved.minimum = saved.nectar ? 2400 : 600;
    saved.age = p.age;
    saved.forced = p.forced_age;
    saved.health = m.health;
    saved.persistent = m.persistent;
    saved.invulnerable = m.invulnerable;
    if ((saved.no_gravity = m.no_gravity)) saved.fields |= apiary::Bee::gravity_field;
    if ((saved.silent = m.silent)) saved.fields |= apiary::Bee::silent_field;
    const auto tags = m.tags.values();
    saved.tags.assign(tags.begin(), tags.end());
    if (!saved.tags.empty()) saved.fields |= apiary::Bee::tags_field;
    saved.name = actor.animal_name();
    saved.name_visible = actor.animal_name_visible();
    saved.glowing = m.glowing;
    saved.frozen = actor.frozen_ticks;
    hive_resident::keep_effects(saved, actor.animal_effects());
    if (saved.extra()) saved.fields |= apiary::Bee::extra_field;
    return saved;
}

// Normal releases deliver nectar. Emergency releases keep it, may
// emerge in the nest itself, and ignore the time of day and weather.
void release(RuleContext& ctx, BlockPos p, BlockState s, bool emergency, bool calming) {
    const auto* box = ctx.peek_block_entity(p);
    if (!box || !box->hive || box->hive->bees.empty()) return;
    const auto front = p.relative(mouth(s));
    const auto out = within_border(front) ? ctx.block(front) : s;
    const bool blocked = out.is_unloaded() || has_collision(out);
    const bool closed = !emergency && (blocked || night_or_rain(ctx));
    auto* written = ctx.block_entity(p);
    auto& hive = written->hive.edit();
    unsigned delivered = 0;
    for (auto it = hive.bees.begin(); it != hive.bees.end();) {
        if (closed || (!emergency && it->ticks <= it->minimum) || !ctx.final_ids() || !ctx.can_spawn_linked(1)) {
            if (!emergency && it->ticks < INT32_MAX) ++it->ticks;
            ++it;
            continue;
        }
        Entity bee{EntityKind::bee};
        bee.last_tick = ctx.now();
        auto& m = bee.mob();
        m.health = it->health;
        m.persistent = it->persistent;
        m.invulnerable = it->invulnerable;
        m.no_ai = it->no_ai;
        m.no_gravity = it->no_gravity;
        m.silent = it->silent;
        m.glowing = it->glowing;
        if (!it->tags.empty()) m.tags = *EntityTags::make(it->tags);
        auto& profile = m.edit_equipped().profile;
        profile.age = it->age < 0 ? std::min(0, it->age + it->ticks) : std::max(0, it->age - it->ticks);
        profile.forced_age = it->forced;
        profile.love = std::max(0, int(it->love) - it->ticks);
        auto& b = wildlife::as<Bee>(profile);
        b.stung = it->stung;
        b.anger = it->anger;
        b.has_hive = true;
        b.hive = p;
        b.nectar = emergency && it->nectar;
        if (calming) b.stay_out = 400;
        // Neither the effects nor the frost change inside the hive
        // (probe creatures/bee_hive).
        bee.frozen_ticks = it->frozen;
        if ((it->name_visible || !it->name.empty()) && !bee.set_animal_name(it->name, it->name_visible))
            throw std::logic_error("invalid name of a bee in a hive");
        if (!it->effects.empty() && !bee.set_splash_effects(hive_resident::effects_of(*it)))
            throw std::logic_error("invalid effects of a bee in a hive");
        const auto size = profile.age < 0 ? .5 : 1.;
        const auto offset = blocked ? 0. : .55 + .5 * .7f * size;
        bee.position = {p.x + .5 + (front.x-p.x)*offset, p.y + .5 - .5 * .6f * size, p.z + .5 + (front.z-p.z)*offset};
        if (!within_border(bee.position)) {
            bee.position = center(p);
        }
        keep_random(bee, LevelRandom(ctx.random_draws([](auto& random) { return random.next_long(); })));
        if (hive.flower && ctx.random_float() < .9f) {
            b.has_flower = true;
            b.flower = *hive.flower;
        }
        const bool honey = it->nectar && !emergency;
        it = hive.bees.erase(it);
        const auto id = ctx.spawn_entity(bee);
        record_spawn(ctx, id, bee);
        ctx.record(TraceKind::hive_exit, p, id.value, honey, emergency);
        delivered += honey;
    }
    // Block updates may run recursive neighbor work. No occupant or
    // block-entity references survive into that work.
    for (unsigned i = 0; i < delivered; ++i) deposit(ctx, p);
}
} // namespace

Plan place(RuleContext& ctx, const contracts::SetBlock& c, BlockState state, bool* changed) {
    if (ctx.bundle().rules->id != portal_rules || !hive_block(state) || c.spawner || c.program ||
        c.trial || c.treasure || (c.hive && (!c.command_placement || !hive_resident::valid(*c.hive) ||
                       !hive_resident::fits(*c.hive, ctx.bundle().protocol))))
        return std::unexpected(ErrorCode::invalid_block_state);
    const auto old = ctx.block(c.pos);
    const auto* previous = same_block(old, state) ? ctx.peek_block_entity(c.pos) : nullptr;
    if (previous && !previous->hive) return std::unexpected(ErrorCode::unsupported);
    if (!previous && !ctx.available_block_entity_order()) return std::unexpected(ErrorCode::counter_overflow);
    if (previous && old == state && (!c.hive || previous->hive == c.hive)) return [] {};
    return [&ctx, pos = c.pos, state, content = c.hive, changed] {
        const bool placed = set_block(ctx, pos, state);
        if (ctx.block(pos) != state) return;
        if (!ctx.peek_block_entity(pos)) {
            ctx.create_block_entity(pos, BlockType::other);
            ctx.block_entity(pos)->hive.edit();
        }
        if (content) ctx.block_entity(pos)->hive = content;
        if (!placed) ctx.record(TraceKind::hive_edit, pos, state.raw());
        if (changed) *changed = true;
    };
}

bool enter(RuleContext& ctx, Entity& actor) {
    auto& m = actor.mob();
    if (!m.health || m.no_ai || actor.leash() || ctx.vehicle_of(actor.id).value || actor.returns) return false;
    auto& p = m.edit_equipped().profile;
    auto& b = wildlife::as<Bee>(p);
    if (p.love || !wants_home(ctx,b)) return false;
    const auto feet = actor.position;
    const auto distance = [&](BlockPos target) {
        const auto at = center(target);
        return std::hypot(feet.x-at.x, feet.y-at.y, feet.z-at.z);
    };
    if (b.has_hive && (distance(b.hive) > 32. || !available(ctx,b.hive))) {
        b.has_hive = false;
        b.hive = {};
    }
    if (!b.has_hive && !b.search) {
        b.search = 40;
        if (const auto nest = nearest(ctx, block_of(feet))) {
            b.has_hive = true;
            b.hive = *nest;
        }
    }
    if (!b.has_hive || distance(b.hive) >= 1.5) return false;
    auto saved = resident(actor);
    if (!hive_resident::valid(saved)) return false;
    const auto pos = b.hive;
    const auto id = actor.id;
    auto& hive = ctx.block_entity(pos)->hive.edit();
    hive.bees.push_back(std::move(saved));
    if (b.has_flower && (!hive.flower || ctx.random_boolean())) hive.flower = b.flower;
    ctx.record(TraceKind::hive_enter, pos, id.value);
    ctx.record(TraceKind::entity_removed, block_of(feet), id.value, static_cast<std::uint64_t>(RemovalReason::unloaded));
    ctx.remove_entity(id);
    return true;
}

std::optional<Vec3> home(RuleContext& ctx, const Bee& b) {
    if (!b.has_hive || !wants_home(ctx,b)) return {};
    return center(b.hive);
}

void tick(RuleContext& ctx, BlockPos pos, BlockState state) {
    release(ctx, pos, state, false, false);
}

void harvest(RuleContext& ctx, BlockPos pos, PlayerKey player) {
    if (player == PlayerKey{} || smoky(ctx,pos)) return;
    const auto* box = ctx.peek_block_entity(pos);
    if (!box || !box->hive || box->hive->bees.empty()) return;
    release(ctx,pos,ctx.block(pos),true,false);
    bees::alarm(ctx,center(pos),player,true,true);
}

Result<Harvest> prepare_break(RuleContext& ctx, const PlayerBreak& c, BlockState state, const ItemStack& tool) {
    const auto* box = ctx.peek_block_entity(c.pos);
    if (box && !box->hive && !box->saved.empty()) return std::unexpected(ErrorCode::unsupported);
    const auto* data = ctx.data();
    const auto has = [&](std::uint32_t id) {
        return !tool.empty() && data && data->enchantment_level && data->enchantment_level(tool,id) > 0;
    };
    const apiary::Hive empty;
    const auto& hive = box && box->hive ? *box->hive : empty;
    const auto amount = property(state, "honey_level");
    if (amount.size() != 1 || amount[0] < '0' || amount[0] > '5')
        return std::unexpected(ErrorCode::invalid_block_state);
    const int level = amount[0] - '0';
    const bool silk = data && data->silk_touch && has(*data->silk_touch);
    const bool keep = !c.survival || silk || (data && std::ranges::any_of(data->keeps_bees,has));
    const auto type = registry::game_name(*registry::block_of(state.registry_state()));
    Harvest action{};
    action.free = !keep && !hive.bees.empty();
    if (keep) action.bees = static_cast<std::uint8_t>(hive.bees.size());
    if (ctx.game_rule("doTileDrops") &&
        (c.survival ? (silk || type == "beehive") : (level || !hive.bees.empty()))) {
        const auto id = items::by_name(std::string("minecraft:").append(type));
        if (!id) return std::unexpected(ErrorCode::unsupported);
        action.drop = {*id, 1};
        if (silk || !c.survival) {
            if (!data || !data->hive_components) return std::unexpected(ErrorCode::unsupported);
            auto patch = data->hive_components(hive, level);
            if (!patch) return std::unexpected(ErrorCode::unsupported);
            action.drop.components = std::move(*patch);
        }
    }
    const auto needed = static_cast<unsigned>((action.free ? hive.bees.size() : 0) + !action.drop.empty());
    if (needed && (!ctx.final_ids() || !ctx.can_spawn_linked(needed))) return std::unexpected(ErrorCode::counter_overflow);
    return action;
}

void broken(RuleContext& ctx, BlockPos pos, BlockState state, PlayerKey breaker) {
    release(ctx,pos,state,true,breaker != PlayerKey{} && smoky(ctx,pos));
    if (breaker != PlayerKey{}) bees::alarm(ctx,center(pos),breaker,true,true);
}

} // namespace circuit::gameplay::detail::hives
