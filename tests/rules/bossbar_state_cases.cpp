// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/gameplay/world_types.hpp>

namespace {
using namespace circuit::gameplay;
using circuit::test::require;

CIRCUIT_TEST("global boss bars distinguish hidden membership, styles and effects without changing empty worlds") {
    WorldDump empty;
    const auto original = digest(empty);
    BossBar bar{{"x", "#1234AB", 3, 1}, 9, 4, circuit::contracts::BossColor::red,
                circuit::contracts::BossOverlay::notched_20, false, true, true, true, {{7, 3}}};
    require(bar.valid(), "valid hidden bar");
    auto world = empty;
    world.bossbars = BossSnapshot({{{"custom:one", bar}}});
    const auto frozen = world;
    require(&frozen.bossbars.image() == &world.bossbars.image() && world != empty &&
            first_difference(world, empty) == "global boss bars" && digest(world) != original, "global image");
    const auto change = [&](auto update) {
        auto image = frozen.bossbars.image();
        update(image.entries.front().second);
        require(image.entries.front().second.valid(), "noncorrupt alternate image");
        world.bossbars = BossSnapshot(std::move(image));
        require(world != frozen && digest(world) != digest(frozen) &&
                frozen.bossbars.image().entries.front().second == bar, "copy and digest all persisted fields");
    };
    change([](auto& b) { b.players.front().hi = 8; });
    change([](auto& b) { b.players.front().lo = 9; });
    change([](auto& b) { b.play_music = false; });
    change([](auto& b) { b.darken_screen = false; });
    change([](auto& b) { b.create_fog = false; });
    change([](auto& b) { b.visible = true; });
    change([](auto& b) { b.name.present = 1; });
    change([](auto& b) { b.name.enabled = 0; });
    change([](auto& b) { b.value = 10; });
    change([](auto& b) { b.maximum = 1; });
    world.bossbars = BossSnapshot(BossBars::Image{});
    require(world == empty && digest(world) == original, "discarding the last bar restores the historical digest");
}
} // namespace
