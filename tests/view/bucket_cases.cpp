// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"

namespace circuit::test::avatar {
namespace {

void use(Host& h, int sequence, float yaw, float pitch, int hand = 0) {
    h.input(h.play("use_item").varint(hand).varint(sequence).f32(yaw).f32(pitch).take());
}

CIRCUIT_TEST("the use packet alone reaches all six faces, including the other hand") {
    struct Case {
        BlockPos solid, poured;
        float yaw, pitch;
        int hand;
    };
    constexpr Case cases[]{
        {{0, 1, 3}, {0, 1, 2}, 0, 0, 0},
        {{0, 1, -3}, {0, 1, -2}, 180, 0, 1},
        {{3, 1, 0}, {2, 1, 0}, -90, 0, 0},
        {{-3, 1, 0}, {-2, 1, 0}, 90, 0, 1},
        {{0, 4, 0}, {0, 3, 0}, 0, -90, 0},
        {{0, -1, 0}, {0, 0, 0}, 0, 90, 1},
    };
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (const auto& c : cases) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        h.give(36, items::water_bucket);
        h.give(45, items::water_bucket);
        h.tick({place(c.solid, blocks::stone())});
        h.command("gamemode survival");
        h.tick();
        use(h, 17, c.yaw, c.pitch, c.hand);
        h.tick();
        const auto inv = h.engine->player(player);
        require(h.engine->block(level, c.solid) == blocks::stone() &&
                h.engine->block(level, c.poured) == blocks::water_source() &&
                inv->slots[c.hand ? 45 : 36].item == items::bucket &&
                inv->slots[c.hand ? 36 : 45].item == items::water_bucket, "the entered face and selected hand");
    }
}

CIRCUIT_TEST("a reported floor click cannot override the rotation carried by item use") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool cutoff : {false, true}) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        h.give(36, items::water_bucket);
        h.tick({place({3, 1, 0}, blocks::stone())});
        h.command("gamemode survival");
        h.tick();
        for (int i = 0; i < 2; ++i) {
            h.input(h.play("use_item_on").varint(0).position({0, -1, 2}).varint(1).f32(0.5f).f32(1).f32(0.5f)
                       .boolean(false).boolean(false).varint(2 * i + 1).take());
            if (cutoff) h.tick();
            use(h, 2 * i + 2, i ? -90 : 0, 0);
            h.tick();
            require(h.engine->block(level, {0, 0, 2}) == blocks::air(), "no pour at the old click");
            require(h.engine->block(level, {2, 1, 0}) == (i ? blocks::water_source() : blocks::air()) &&
                    h.engine->player(player)->slots[36].item == (i ? items::bucket : items::water_bucket),
                    "a miss preserves the hand and turning toward a wall pours beside it");
        }
    }
}

CIRCUIT_TEST("a wall between the player and a fluid source stops the empty bucket") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        h.give(36, items::bucket);
        constexpr BlockPos behind{0, 1, 4}, wall{0, 1, 3};
        h.tick({place(wall, blocks::stone()), place(behind, blocks::water_source())});
        h.command("gamemode survival");
        h.tick();
        use(h, 1, 0, 0);
        h.tick();
        require(h.engine->block(level, behind) == blocks::water_source() &&
                h.engine->player(player)->slots[36].item == items::bucket, "cannot reach through the nearer wall");
        h.tick({place(wall, blocks::air())});
        use(h, 2, 0, 0);
        h.tick();
        require(h.engine->block(level, behind) == blocks::air() &&
                h.engine->player(player)->slots[36].item == items::water_bucket, "same rotation, now unobstructed");
    }
}

} // namespace
} // namespace circuit::test::avatar
