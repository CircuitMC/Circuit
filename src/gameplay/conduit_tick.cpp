// SPDX-License-Identifier: AGPL-3.0-only
#include "conduit_tick.hpp"
#include "animal_environment.hpp"
#include "internal.hpp"
#include "precipitation.hpp"
#include <circuit/contracts/conduit_event.hpp>
#include <circuit/gameplay/living.hpp>
#include <circuit/gameplay/player.hpp>
#include <algorithm>
#include <limits>

namespace circuit::gameplay::detail {
namespace {
using contracts::conduit_event::Action;

void sound(RuleContext& ctx, Action action, Vec3 at, EntityId victim = {}) {
    ctx.record(TraceKind::conduit_sound, contracts::block_of(at), victim.value, 0,
               contracts::contact_position::encode(std::to_underlying(action), at));
}

bool frame_block(BlockState s) {
    if (!s.is(BlockType::other)) return false;
    const auto id = registry::block_of(s.registry_state());
    if (!id) return false;
    const auto key = registry::game_name(*id);
    return key == "prismarine" || key == "prismarine_bricks" || key == "dark_prismarine" || key == "sea_lantern";
}

int frame_size(RuleContext& ctx, BlockPos p) {
    // All 27 inner cells, including the core itself, must contain water.
    // The outer frame is the union of three square rings. Axial cells
    // belong to two rings but contribute to the count just once.
    for (int x = -1; x <= 1; ++x)
        for (int y = -1; y <= 1; ++y)
            for (int z = -1; z <= 1; ++z)
                if (!holds_water_fluid(ctx.block({p.x + x, p.y + y, p.z + z}))) return 0;
    int count = 0;
    for (int x = -2; x <= 2; ++x)
        for (int y = -2; y <= 2; ++y)
            for (int z = -2; z <= 2; ++z)
                if ((!x || !y || !z) && (std::abs(x) == 2 || std::abs(y) == 2 || std::abs(z) == 2) &&
                    frame_block(ctx.block({p.x + x, p.y + y, p.z + z}))) ++count;
    return count;
}

bool close(BlockPos core, Vec3 feet, int radius) {
    const auto slot = contracts::block_of(feet);
    const auto x = std::int64_t{slot.x} - core.x;
    const auto y = std::int64_t{slot.y} - core.y;
    const auto z = std::int64_t{slot.z} - core.z;
    return x*x + y*y + z*z < radius*radius;
}

bool wet(RuleContext& ctx, const physics::Aabb& box, Vec3 feet) {
    return water_at(ctx, box).inside || climate::rain_at(ctx, contracts::block_of(feet));
}

void bless(RuleContext& ctx, BlockPos core, int count) {
    static const auto id = effects::id("conduit_power").value();
    const auto radius = count / 7 * 16;
    for (const auto& who : ctx.presences()) {
        if (who.spectator || !close(core, who.position, radius)) continue;
        const auto* inv = ctx.peek_player(who.player);
        if (!inv || !inv->avatar || inv->avatar->living.dead || inv->avatar->dimension != ctx.dimension() ||
            inv->avatar->game_mode == 3 || inv->avatar->awaiting_credits) continue;
        const auto pose = inv->avatar->sleeping_at ? player::Stance{2} : ctx.player_pose(who.player);
        if (!wet(ctx, player::body(who.position, pose), who.position)) continue;
        auto& living_state = ctx.player(who.player).avatar->living;
        const bool fresh = !living::amplifier(living_state, id);
        if (!living::give(living_state, id, effects::Level{0, 260, true, true, true})) continue;
        const auto found = std::ranges::find(living_state.effects, id, &effects::Effect::id);
        const auto& top = found->levels.front();
        const auto bits = contracts::splash_effect::pack(id, top.amplifier, top.duration, top.ambient,
                                                         top.particles, top.icon, fresh);
        ctx.record(TraceKind::conduit_power, core, who.player.hi, who.player.lo, bits);
    }
}

bool possible_target(const Entity& e) {
    if (e.undead_family()) return e.undead().health > 0;
    if (e.kind == EntityKind::endermite) return e.endermite().health > 0;
    return e.has_ground_body() && e.kind != EntityKind::iron_golem && e.hostile_mob().health > 0;
}

void attack(RuleContext& ctx, BlockPos p, conduit::State& state) {
    const physics::Aabb area{p.x - 8., p.y - 8., p.z - 8., p.x + 9., p.y + 9., p.z + 9.};
    std::vector<EntityId> candidates;
    EntityId target{};
    // Acquisition uses a box and checks water or rain. An existing
    // target instead uses strict cell distance and can move onto land.
    for (const auto id : entities_in_section_order(ctx, entities_intersecting(ctx, area))) {
        const auto* e = ctx.peek_entity(id);
        if (!e || !possible_target(*e)) continue;
        if (state.target) {
            if (e->uuid == *state.target && close(p, e->position, 8)) {
                target = id;
                break;
            }
        } else if (wet(ctx, entity_box(*e), e->position)) candidates.push_back(id);
    }
    if (!candidates.empty()) target = candidates[ctx.random_int(static_cast<std::int32_t>(candidates.size()))];
    if (!target.value) {
        state.target.reset();
        return;
    }
    const auto& e = *ctx.peek_entity(target);
    state.target = e.uuid;
    sound(ctx, Action::attack, e.position, target);
    animal::conduit_hit(ctx, target);
}
} // namespace

void tick_conduit(RuleContext& ctx, BlockPos pos) {
    const auto* be = ctx.peek_block_entity(pos);
    if (!be || !be->conduit) return;
    const auto now = ctx.now();
    const auto& state = *be->conduit;
    if (now % 40 && (!state.active || now <= state.short_after)) return;
    // Emitting drops during an attack can change other block entities.
    const auto before = state;
    auto next = before;
    const Vec3 at{pos.x + .5, pos.y + .5, pos.z + .5};
    if (now % 40 == 0) {
        const int size = frame_size(ctx, pos);
        next.active = size >= 16;
        if (next.active != before.active)
            sound(ctx, next.active ? Action::activate : Action::deactivate, at);
        if (next.active) {
            bless(ctx, pos, size);
            if (size == 42) attack(ctx, pos, next);
            else next.target.reset();
            if (next.target != before.target) {
                const auto id = next.target.value_or(entity::Uuid{});
                ctx.record(TraceKind::conduit_target, pos, id.high, id.low, next.target.has_value());
            }
        }
    }
    if (next.active) {
        if (now % 80 == 0) sound(ctx, Action::ambient, at);
        if (now > next.short_after) {
            const auto gap = static_cast<contracts::Tick>(60 + ctx.random_int(40));
            next.short_after = std::min(now, std::numeric_limits<contracts::Tick>::max() - gap) + gap;
            sound(ctx, Action::short_ambient, at);
        }
    }
    if (next != before) {
        auto* box = ctx.block_entity(pos);
        if (box && box->conduit) box->conduit = conduit::Record(std::move(next));
    }
}
} // namespace circuit::gameplay::detail
