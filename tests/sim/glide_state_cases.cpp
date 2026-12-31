// SPDX-License-Identifier: AGPL-3.0-only
// Gliding players between a client that reports its steps and a server that
// may save after any tick.
#include "saved_fixture.hpp"
#include <algorithm>
#include <cmath>

namespace {
using namespace circuit::test;
using namespace circuit::test::saved;

// A glider high above the field, with a trident in hand.
WorldDump aloft(Host& h) {
    const auto state = h.step({PlayerPresence{user, {8.5, 100, 8.5}}, PlayerMode{user, 0}, SetGameRule{"doMobSpawning", 0},
                               SetPlayerSlot{user, 6, {items::elytra, 1}}, SetPlayerSlot{user, hotbar_first, {items::trident, 1}},
                               PlayerGlide{user}});
    require(!h.refused() && state.players.front().avatar->glide, "aloft");
    return state;
}

CIRCUIT_TEST("a long step of a glider can be saved, and a trident takes it along") {
    // Recorded on both official servers (probe creatures/teleport_gliding).
    for (auto game : games) for (const double length : {9., 12., 17.}) {
        Host h(game, DimensionId::overworld);
        aloft(h);
        const PlayerMove far{user, {8.5 + length, 100, 8.5}, 0, 0, false, false};
        auto state = h.step({far});
        require(!h.refused() && state.players.front().avatar->recent_motion == Vec3{length, 0, 0}, "the step counts");
        h.save(state);
        state = h.step({PlayerTrident{user, hotbar_first, 10, 0, 0, 5}});
        require(!h.refused(), "the throw is accepted");
        const auto& all = state.overworld().entities;
        const auto spear = std::ranges::find(all, EntityKind::trident, &Entity::kind);
        require(spear != all.end() && std::abs(spear->velocity.x - length) < .5, "the trident keeps the speed of its thrower");
        h.save(state);
    }
    // Without the movement check a step may be as long as furthest_move allows.
    for (auto game : games) for (const double length : {200., 500.}) {
        Host h(game, DimensionId::overworld);
        aloft(h);
        auto state = h.step({SetGameRule{"disableElytraMovementCheck", 1}});
        state = h.step({PlayerMove{user, {8.5, 100 + length, 8.5}, 0, 0, false, false}});
        require(!h.refused() && state.players.front().avatar->recent_motion == Vec3{0, length, 0}, "the free step counts");
        h.save(state);
        state = h.step({PlayerTrident{user, hotbar_first, 10, 0, 0, 5}});
        require(h.refused() == 1, "no trident flies that fast");
        h.save(state);
    }
}

CIRCUIT_TEST("an old position behind a teleport does not take the player back") {
    // Recorded on both official servers (probe creatures/teleport_gliding).
    for (auto game : games) for (const bool glide : {false, true}) for (const double to : {95., 83.}) {
        Host h(game, DimensionId::overworld);
        auto state = aloft(h);
        if (!glide) state = h.step({PlayerGlide{user}});
        const PlayerTransport up{user, PlayerTransport::Mode::teleport, {8.5, to, 8.5}, 0, 0, 0, {}};
        const PlayerMove old{user, {8.5, 99.9, 8.5}, 0, 0, false, false};
        state = h.step({up, old});
        require(h.refused() == 1 && state.players.front().avatar->position == up.position &&
                state.players.front().avatar->glide.has_value() == glide, "the teleport stands and the glide goes on");
        h.save(state);
        state = h.step({PlayerMove{user, {8.5, to - .5, 8.5}, 0, 0, false, false}});
        require(!h.refused() && state.players.front().avatar->position.y == to - .5, "the next tick moves on from there");
        h.save(state);
    }
}
} // namespace
