// SPDX-License-Identifier: AGPL-3.0-only
#include "end_fountain.hpp"
#include "dragon_hit.hpp"
#include "internal.hpp"
#include <circuit/gameplay/end_spike.hpp>
#include <circuit/gameplay/player.hpp>
#include <algorithm>

namespace circuit::gameplay::detail::arena {
namespace {
using Uuid = entity::Uuid;
using Offerings = std::array<Uuid, 4>;
constexpr BlockPos focus{0, 128, 0};
constexpr std::array<Direction, 4> faces{Direction::north, Direction::east, Direction::south, Direction::west};

std::vector<EntityId> actors(RuleContext& ctx) {
    return ctx.entities_in_cells({-144, -2048, -144}, {143, 2047, 143});
}

bool ready(RuleContext& ctx) {
    // The level-24 ticket runs entities through radius seven and blocks
    // through eight. On reload the blocks precede their actors. Wait for
    // the latter before counting crystals or declaring an offering lost.
    for (int z = -8; z <= 8; ++z)
        for (int x = -8; x <= 8; ++x) {
            const ChunkPos column{x, z};
            if (contracts::chebyshev_distance(column, {}) == 8) {
                if (!ctx.chunk_generation(column)) return false;
            } else if (!ctx.runs_entities(column)) return false;
        }
    return true;
}

bool birth(RuleContext& ctx, EndFight& fight) {
    if (!ctx.can_spawn_linked(1)) return false;
    Entity dragon(EntityKind::ender_dragon);
    dragon.position = {0, 128, 0};
    dragon.dragon().phase = DragonPhase::circle;
    dragon.dragon().yaw = ctx.random_draws([](LevelRandom& random) { return random.next_float() * 360.f; });
    const auto id = ctx.spawn_entity(dragon);
    record_spawn(ctx, id, dragon);
    fight.dragon = ctx.peek_entity(id)->uuid;
    fight.absent_ticks = 0;
    fight.killed = false;
    return true;
}

void locate(RuleContext& ctx, EndFight& fight) {
    // A dragon can leave the central columns. Its UUID stays reserved
    // while the column is suspended and while it awaits a new entity id.
    if (fight.dragon) {
        const auto id = ctx.reserved_actor(*fight.dragon);
        if (id.value) {
            const auto* actor = ctx.peek_entity(id);
            if (!actor || actor->kind == EntityKind::ender_dragon) {
                fight.absent_ticks = 0;
                return;
            }
        }
    }
    for (auto id : actors(ctx)) {
        const auto* actor = ctx.peek_entity(id);
        if (actor && actor->kind == EntityKind::ender_dragon && actor->uuid != Uuid{}) {
            fight.dragon = actor->uuid;
            fight.absent_ticks = 0;
            fight.killed = false;
            return;
        }
    }
    birth(ctx, fight);
}

void census(RuleContext& ctx, EndFight& fight, bool release) {
    const auto ring = end_spike::ring(ctx.end_seed());
    fight.crystals = 0;
    fight.crystal_clock = 0;
    for (auto id : actors(ctx)) {
        const auto* entity = ctx.peek_entity(id);
        if (!entity || entity->kind != EntityKind::end_crystal) continue;
        const auto p = entity->position;
        if (!std::ranges::any_of(ring, [&](const auto& spike) {
            return p.x + 1 > spike.pedestal.x - spike.radius && p.x - 1 < spike.pedestal.x + spike.radius + 1 &&
                   p.z + 1 > spike.pedestal.z - spike.radius && p.z - 1 < spike.pedestal.z + spike.radius + 1;
        })) continue;
        ++fight.crystals;
        if (release && (entity->crystal().invulnerable || entity->crystal().beam)) {
            auto& gem = ctx.entity(id)->crystal();
            gem.invulnerable = false;
            gem.beam.reset();
        }
    }
}

struct OfferingSet {
    std::array<EntityId, 4> ids{};
    Offerings uuids{};
};

// Acquire by the four hit boxes once. Further turns follow identities:
// reloading a column can change the simulation ids of all four crystals.
std::optional<OfferingSet> acquire(RuleContext& ctx, const EndFight& fight, bool resume) {
    if (!fight.portal) return {};
    const auto p = fight.portal->relative(Direction::up);
    OfferingSet set;
    const auto around = ctx.entities_in_cells({p.x-5, p.y-2, p.z-5}, {p.x+5, p.y+1, p.z+5});
    for (unsigned i = 0; i < faces.size(); ++i) {
        const auto cell = p.relative(faces[i], 3);
        const physics::Aabb space{double(cell.x), double(cell.y), double(cell.z), cell.x+1., cell.y+1., cell.z+1.};
        for (auto id : around) {
            const auto* actor = ctx.peek_entity(id);
            if (!actor || actor->kind != EntityKind::end_crystal || actor->uuid == Uuid{} ||
                std::ranges::find(set.ids, id) != set.ids.end()) continue;
            if (resume ? actor->uuid != fight.offerings[i] : !space.intersects(entity_box(*actor))) continue;
            set.ids[i] = id;
            set.uuids[i] = actor->uuid;
            break;
        }
        if (!set.ids[i].value) return {};
    }
    return set;
}

void aim(RuleContext& ctx, const OfferingSet& set, BlockPos p) {
    for (auto id : set.ids) ctx.entity(id)->crystal().beam = p;
}

void clear_ritual(EndFight& fight) {
    fight.ritual_tick = 0;
    fight.find_crystals = false;
    fight.offerings = {};
}

void abort_ritual(RuleContext& ctx, EndFight& fight) {
    clear_ritual(fight);
    // Only the spike crystals lose their beams on interruption.
    census(ctx, fight, true);
    if (fight.portal) build_fountain(ctx, *fight.portal, true, false);
}

void begin(RuleContext& ctx, EndFight& fight) {
    if (!fight.portal) {
        const auto found = find_fountain(ctx);
        if (!found) return;
        fight.portal = found->center;
    }
    const auto set = acquire(ctx, fight, false);
    if (!set) return;
    fight.offerings = set->uuids;
    fight.find_crystals = false;
    fight.ritual_tick = 0;
    build_fountain(ctx, *fight.portal, false, false);
}

void progress(RuleContext& ctx, EndFight& fight) {
    if (fight.find_crystals) {
        begin(ctx, fight);
        if (fight.find_crystals) return abort_ritual(ctx, fight);
    }
    const auto set = acquire(ctx, fight, true);
    if (!set) return abort_ritual(ctx, fight);
    const unsigned tick = fight.ritual_tick + 1;
    if (tick == 1 || tick == 504) aim(ctx, *set, focus);
    if (tick >= 103 && tick <= 502) {
        const auto index = (tick - 103) / 40;
        const auto turn = (tick - 103) % 40;
        if (!turn) aim(ctx, *set, end_spike::ring(ctx.end_seed())[index].pedestal.relative(Direction::up));
        if (turn == 39) {
            if (!ctx.can_spawn_linked(1)) return;
            reset_spike(ctx, index);
        }
    }
    if (tick < 604) {
        fight.ritual_tick = static_cast<std::uint16_t>(tick);
        return;
    }
    if (!birth(ctx, fight)) return;
    clear_ritual(fight);
    census(ctx, fight, true);
    // All four blasts are delivered even when their radii overlap.
    std::array<Entity, 4> sources{};
    for (unsigned i = 0; i < sources.size(); ++i) {
        sources[i] = *ctx.peek_entity(set->ids[i]);
        ctx.entity(set->ids[i])->crystal().invulnerable = true;
    }
    for (const auto& gem : sources) ritual_explosion(ctx, gem);
}

void scan(RuleContext& ctx, EndFight& fight) {
    const auto found = find_fountain(ctx);
    if (found) {
        fight.portal = found->center;
        fight.previously_killed |= found->open;
        fight.killed |= found->open;
    } else {
        fight.portal = fountain_site(ctx);
        build_fountain(ctx, *fight.portal, fight.killed, false);
    }
    fight.needs_scan = false;
    if (!fight.killed) locate(ctx, fight);
    census(ctx, fight, false);
}
} // namespace

void advance(RuleContext& ctx) {
    auto* state = ctx.end_fight();
    if (!state || (!state->needs_scan && !state->summoning() && state->killed)) return;
    // Only mutations of the arena require checking the full ring. A
    // living dragon spends most turns advancing two counters.
    if (!state->needs_scan && !state->summoning() && state->dragon &&
        state->absent_ticks < 1199 && state->crystal_clock < 99) {
        ++state->absent_ticks;
        ++state->crystal_clock;
        return;
    }
    if (!ready(ctx)) return;
    if (state->needs_scan) scan(ctx, *state);
    if (state->summoning()) return progress(ctx, *state);
    if (state->killed) return;
    if (!state->dragon || state->absent_ticks >= 1199) locate(ctx, *state);
    else ++state->absent_ticks;
    if (++state->crystal_clock == 100) census(ctx, *state, false);
}

void placed(RuleContext& ctx) {
    auto* fight = ctx.end_fight();
    if (fight && fight->killed && !fight->needs_scan && !fight->summoning()) begin(ctx, *fight);
}

void broken(RuleContext& ctx, const Entity& gem, contracts::PlayerKey attacker) {
    auto* state = ctx.end_fight();
    if (!state) return;
    if (state->summoning() && !state->find_crystals &&
        std::ranges::find(state->offerings, gem.uuid) != state->offerings.end())
        return abort_ritual(ctx, *state);
    census(ctx, *state, false);
    if (!state->dragon || state->killed) return;
    for (auto id : actors(ctx)) {
        const auto* e = ctx.peek_entity(id);
        if (e && e->kind == EntityKind::ender_dragon && e->uuid == *state->dragon) {
            dragon_lost_crystal(ctx, *ctx.entity(id), gem, attacker);
            break;
        }
    }
}

void defeated(RuleContext& ctx, const Entity& dragon) {
    auto* state = ctx.end_fight();
    if (!state || !state->dragon || *state->dragon != dragon.uuid || state->killed) return;
    if (!state->portal) state->portal = fountain_site(ctx);
    build_fountain(ctx, *state->portal, true, !state->previously_killed);
    next_gateway(ctx, *state);
    state->previously_killed = state->killed = true;
    state->absent_ticks = 0;
}
} // namespace circuit::gameplay::detail::arena
