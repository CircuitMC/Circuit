// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <circuit/gameplay/player.hpp>
#include <cmath>

namespace circuit::test::avatar {
namespace {
constexpr const char* versions[]{"java-1.21.4", "java-1.21.8"};

// A player at 0.5 beside a two-block wall whose near face is at x = 2.
struct WallHost : Host {
    explicit WallHost(const char* version, bool allow_flight, std::uint8_t mode = 0)
        : Host(version, player_rules, nullptr, mode, false, {}, false, 2, allow_flight, engine_under_test()) {
        join();
        tick();
        tick({place({2, 0, 0}, blocks::stone()), place({2, 1, 0}, blocks::stone())});
        selected({packet("player_position")});
    }
    void step(double x, double y = 0, bool ground = true) {
        input(play("move_player_pos").f64(x).f64(y).f64(0.5).u8(ground).take());
    }
    std::vector<Bytes> corrections() { return selected({packet("player_position")}); }
    double x() const { return engine->player(player)->avatar->position.x; }
};
} // namespace

// Position reports written in one flush, seen on both official servers. The
// first refused one is answered at once with the last accepted position and
// everything after it is ignored until the client confirms that teleport.
CIRCUIT_TEST("a refused move is corrected once even when later moves share its turn") {
    struct Row {
        std::vector<double> moves;
        double accepted;
    };
    const Row rows[]{{{2.5}, 0.5},      {{1, 2.5, 1}, 1},   {{1, 2.5, 0.7}, 1},
                     {{1, 2.5, 2.6, 2.7}, 1}, {{1, 2.5, 2.6, 0.8}, 1}, {{0.8, 1, 2.5, 0.9, 1}, 1}};
    for (const auto version : versions)
        for (const bool allow_flight : {false, true})
            for (const auto& row : rows) {
                WallHost h(version, allow_flight);
                for (const auto x : row.moves) h.step(x);
                h.tick();
                require(h.corrections() == std::vector<Bytes>{h.wire.player_position(2, {row.accepted, 0, 0.5}, 0, 0)} &&
                            h.x() == row.accepted,
                        "one correction to the position before the first refused move");
                h.step(0.7);
                h.tick();
                h.tick();
                require(h.corrections().empty() && h.x() == row.accepted, "moves wait for the confirmation");
                h.confirm(2);
                h.step(0.9);
                h.tick();
                require(h.corrections().empty() && h.x() == 0.9, "the confirmation admits later moves");
                h.step(2.5);
                h.step(0.8);
                h.tick();
                require(h.corrections() == std::vector<Bytes>{h.wire.player_position(3, {0.9, 0, 0.5}, 0, 0)} && h.x() == 0.9,
                        "a second refusal has its own teleport");
            }
}

CIRCUIT_TEST("accepted moves of one turn need no correction") {
    for (const auto version : versions)
        for (const bool allow_flight : {false, true}) {
            WallHost h(version, allow_flight);
            for (const auto x : {0.8, 1., 0.7}) h.step(x);
            h.tick();
            require(h.corrections().empty() && h.x() == 0.7, "all three apply in order");
        }
}

// The client breaks the wall and walks on before the next turn: the later
// moves start where the wall was.
CIRCUIT_TEST("a wall removed earlier in the turn refuses none of the moves through it") {
    for (const auto version : versions) {
        WallHost h(version, false, 1);
        for (const int y : {1, 0})
            h.input(h.play("player_action").varint(0).position({2, y, 0}).u8(4).varint(y + 1).take());
        for (const auto x : {1.3, 2., 2.7, 3.4}) h.step(x);
        h.tick();
        h.tick();
        h.tick();
        require(h.engine->block(level, {2, 0, 0})->is_air() && h.corrections().empty() && h.x() == 3.4,
                "every move is accepted without a teleport");
    }
}

CIRCUIT_TEST("a wall placed earlier in the turn still refuses the move into it") {
    for (const auto version : versions) {
        WallHost h(version, false);
        h.tick({place({2, 0, 0}, blocks::air()), place({2, 1, 0}, blocks::air())});
        h.queue.admit(place({2, 0, 0}, blocks::stone())).value();
        for (const auto x : {1., 2.5, 1.}) h.step(x);
        h.tick();
        require(h.corrections() == std::vector<Bytes>{h.wire.player_position(2, {1, 0, 0.5}, 0, 0)} && h.x() == 1,
                "the receipt of the refused move brings the correction");
    }
}

// Recorded on both official servers (movement, too quickly).
CIRCUIT_TEST("two game rules lift the limit on the length of a move") {
    for (const auto version : versions) {
        const auto run = [&](std::string_view rule, double x) {
            Host h(version, portal_rules, nullptr, 0, true);
            h.join();
            h.tick();
            if (!rule.empty()) h.command("gamerule " + std::string(rule) + " true");
            h.tick();
            h.selected({});
            h.input(h.play("move_player_pos").f64(x).f64(0).f64(.5).u8(1).take());
            h.tick();
            const bool moved = h.engine->player(player)->avatar->position.x == x;
            require(h.selected({h.packet("player_position")}).empty() == moved, "corrected exactly when refused");
            return moved;
        };
        require(run("", 10.5) && !run("", 10.51), "ten blocks");
        require(run("disablePlayerMovementCheck", 20.5) && !run("disableElytraMovementCheck", 20.5), "walking needs the first rule");

        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        PlayerAvatar body;
        const auto limit = [&](std::string_view on) {
            return gameplay::player::furthest_move(bundle, body, [&](std::string_view name) { return name == on; });
        };
        require(limit("") == 100, "on foot");
        body.glide.emplace();
        // Circuit's own bound: the widest view of a client, 32 chunks.
        require(limit("") == 300 && limit("disableElytraMovementCheck") == 512. * 512 &&
                    limit("disablePlayerMovementCheck") == 512. * 512, "gliding");
    }
}

// One packet must not make the server read all blocks up to its position.
CIRCUIT_TEST("without the movement check a far report among others is refused at once") {
    for (const auto version : versions) {
        Host h(version, portal_rules, nullptr, 0, true);
        h.join();
        h.tick();
        h.command("gamerule disablePlayerMovementCheck true");
        h.tick();
        h.selected({});
        int teleport = 1;
        for (const auto far : {1e6, 400.}) {
            for (const auto x : {far, far + 1})
                h.input(h.play("move_player_pos").f64(x).f64(0).f64(far > 400 ? x : .5).u8(1).take());
            h.tick();
            h.tick();
            require(h.engine->player(player)->avatar->position.x == .5 && !h.selected({h.packet("player_position")}).empty(),
                    "nobody walks into an unloaded column");
            h.confirm(++teleport);
            h.tick();
        }
    }
}

CIRCUIT_TEST("a long sweep stops where the volume of a short one does") {
    using namespace gameplay;
    // A wall across the path, a ceiling and shapes that only the wrong order of axes meets.
    const auto shapes = [](BlockPos at) -> std::span<const registry::Box> {
        const bool solid = at.x == 60 || at.y == 9 || (at.y == 3 && at.z == 40) || (at.x == 20 && at.z == 1);
        return solid ? physics::collision_boxes(blocks::stone(), "1.21.8") : std::span<const registry::Box>{};
    };
    const auto box = physics::box_at({.5, 1, .5}, .6, 1.8);
    for (const auto& way : {Vec3{100, 0, 30}, {100, 20, 50}, {30, 20, 100}, {-70, -40, 90}, {80, 1, 0}}) {
        const auto whole = physics::collide_with(way, box, physics::flatten(physics::colliders(box.expand_towards(way.x, way.y, way.z), shapes)));
        require(physics::swept_cells(box, way) > physics::wide_sweep || !way.z, "a wide sweep");
        require(physics::collide(box, way, shapes) == whole, "axis by axis");
    }
}
} // namespace circuit::test::avatar
