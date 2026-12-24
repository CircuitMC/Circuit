// SPDX-License-Identifier: AGPL-3.0-only
#include "scene_fixture.hpp"

// Bodies stand on the highest blocks, fly above them and fall out of the
// world. A frozen world presents what players do to them like at any height.
namespace circuit::test::scene {
namespace {
constexpr double top = 320, high = 330, deep = -68;

void column(Scene& h, double y) {
    if (y == top) h.tick({place({5, 319, 5}, blocks::stone()), place({3, 319, 5}, blocks::stone())});
    h.stand({3.5, y, 5.5}, -90, 20);
}
// Commands summon inside the build height. Bodies leave it on their own.
int summon(Scene& h, std::string_view kind, double y, std::string_view data) {
    h.drain();
    h.run(std::format("summon {} 5.5 100 5.5 {{{}}}", kind, data));
    h.rewrite([&](WorldDump& world) {
        for (auto& e : world.levels.at(0).entities)
            if (e.position.x == 5.5 && e.position.y > 90) e.position.y = y;
    });
    h.tick();
    h.tick();
    const auto born = h.look().born;
    require(born.size() == 1, std::format("{} at {} on {}", kind, y, h.bundle.game_version));
    return born.front();
}
void touch(Scene& h, int number, bool attack = false) {
    auto w = h.play("interact").varint(number).varint(attack ? 1 : 0);
    if (!attack) w.varint(0);
    h.input(w.boolean(false).take());
}
void rise(Scene& h) {
    if (h.bundle.protocol == 769) h.input(h.play("player_command").varint(1).varint(0).varint(0).take());
    else h.input(h.play("player_input").u8(0x20).take());
}

CIRCUIT_TEST("vehicles above and below the world carry players of a frozen world") {
    for (auto version : releases) for (const double y : {top, high, deep})
        for (const std::string kind : {"oak_boat", "bamboo_chest_raft", "minecart"}) {
            Scene h(version);
            column(h, y);
            const auto number = summon(h, kind, y, kind == "minecart" ? "" : "NoGravity:1b");
            const auto what = std::format("{} at {} on {}", kind, y, version);
            Frozen world(h);
            touch(h, number);
            const auto seats = h.packet("set_passengers");
            h.drain();
            const auto refused = world.turn(false);
            const auto frames = h.selected({seats}).size();
            require(!refused && frames == 1, std::format("board {}: {} refused, {} frames", what, refused, frames));
            world.turn();
            rise(h);
            world.turn();
            require(h.selected({seats}).size() == 1, "leave " + what);
            world.turn();
            world.thaw();
            require(!h.engine->player(player)->avatar->vehicle.value, "on foot after " + what);
            for (int i = 0; i < 3; ++i) h.tick();
        }
}

CIRCUIT_TEST("vehicles above and below the world break and drop in a frozen world") {
    for (auto version : releases) for (const double y : {top, high, deep}) for (const bool creative : {false, true})
        for (const std::string kind : {"oak_boat", "minecart", "chest_minecart"}) {
            Scene h(version);
            column(h, y);
            if (!creative) h.tick({PlayerMode{player, 0}, SetPlayerSlot{player, hotbar_first, {items::iron_sword, 1}}});
            const auto number = summon(h, kind, y, kind == "oak_boat" ? "NoGravity:1b" : "");
            for (int i = 0; i < 14; ++i) h.tick();
            h.drain();
            const auto what = std::format("{} at {} on {}", kind, y, version);
            Frozen world(h);
            touch(h, number, true);
            require(!world.turn(false), "hit " + what);
            for (int i = 0; i < 12; ++i) world.turn();
            touch(h, number, true);
            world.turn(false);
            const auto seen = h.look();
            require(std::ranges::contains(seen.gone, number) && seen.born.empty() == creative, "break " + what);
            world.thaw();
            for (int i = 0; i < 3; ++i) h.tick();
        }
}
} // namespace
} // namespace circuit::test::scene
