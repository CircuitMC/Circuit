// SPDX-License-Identifier: AGPL-3.0-only
#include "gifts.hpp"
#include "sensor.hpp"
#include <circuit/gameplay/ground_mob.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::gameplay::detail::gifts {
using namespace contracts;

void listen(RuleContext& ctx, BlockPos source, bool music, bool stop, PlayerKey player) {
    if (ctx.bundle().rules->id != portal_rules) return;
    const double radius = music ? 10. : 16.;
    const auto x = source.x + .5, y = source.y + .5, z = source.z + .5;
    const physics::Aabb area{x - radius, y - radius, z - radius, x + radius, y + radius, z + radius};
    for (const auto id : entities_intersecting(ctx, area)) {
        const auto* body = ctx.peek_entity(id);
        if (!body || body->kind != EntityKind::allay || body->mob().no_ai || !body->mob().health) continue;
        const auto feet = body->position;
        const auto distance = static_cast<float>(std::hypot(x - feet.x, y - (feet.y + ground_body(*body).eyes), z - feet.z));
        if (distance > radius) continue;
        const auto& before = body->mob().equipped();
        if (music) {
            if (before.music && *before.music != source) continue;
            auto& state = ctx.entity(id)->mob().edit_equipped();
            if (stop) state.music.reset();
            else state.music = source;
            state.dancing = !stop;
        } else {
            const auto& a = std::get<AllayData>(before.profile.data);
            if (a.note_block && *a.note_block != VillageSite{ctx.dimension(), source}) continue;
            if (before.note && (before.note->delay || before.note->tick != ctx.now() ||
                                before.note->distance <= distance)) continue;
            if (vibration::occluded(ctx, source, block_of(feet))) continue;
            const vibration::Signal signal{vibration::Event::note_block_play, {x, y, z}, {player.hi, player.lo}};
            ctx.entity(id)->mob().edit_equipped().note = vibration::Pending{signal, distance, ctx.now()};
        }
    }
}

void receive(RuleContext& ctx, Entity& e) {
    auto& state = e.mob().edit_equipped();
    auto& a = std::get<AllayData>(state.profile.data);
    if (state.music && e.tick_count % 20 == 0) {
        const auto p = *state.music;
        const auto* box = ctx.peek_block_entity(p);
        if (!box || !box->playing() ||
            std::hypot(p.x + .5 - e.position.x, p.y + .5 - e.position.y, p.z + .5 - e.position.z) > 10.) {
            state.music.reset();
            state.dancing = false;
        }
    }
    if (!state.note) return;
    auto& n = *state.note;
    if (!n.delay) {
        if (n.tick >= ctx.now()) return;
        n.tick = 0;
        n.delay = static_cast<std::uint8_t>(n.distance);
    }
    if (n.delay && --n.delay) return;
    const auto source = block_of(n.signal.origin);
    state.note.reset();
    if (ctx.block(source).type() == BlockType::note_block) {
        a.note_block = VillageSite{ctx.dimension(), source};
        a.note_ticks = 600;
    }
}
} // namespace circuit::gameplay::detail::gifts
