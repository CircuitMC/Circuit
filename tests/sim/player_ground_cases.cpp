// SPDX-License-Identifier: AGPL-3.0-only
// Ground that gives way under a player (survival/landings, survival/egg_steps).
#include "player_court.hpp"

namespace {
using namespace circuit::test;
using namespace circuit::test::court;
using namespace circuit::gameplay;

BlockState named(const VersionBundle& b, std::string_view name) {
    const auto block = registry::find_block(b.schema.content_release, name);
    return BlockState::registered(registry::block(*block).default_state);
}

void fall(Court& c, double from, double to) {
    c.step({PlayerMove{subject, {8.5, from, 8.5}, 0, 0, false}});
    c.step({PlayerMove{subject, {8.5, to + .25, 8.5}, 0, 0, false}});
    c.step({PlayerMove{subject, {8.5, to, 8.5}, 0, 0, true}});
}

CIRCUIT_TEST("a player who falls on farmland leaves dirt and is lifted onto it") {
    for (auto game : games) for (const std::uint8_t mode : {0, 1, 2}) {
        Court c(game);
        const auto field = named(c.bundle, "farmland");
        c.step({place({8, 63, 8}, field), place({8, 63, 9}, field), PlayerMode{subject, mode}});
        fall(c, 66.9375, 63.9375);
        const auto& effects = c.strict->block_effects().transports;
        require(c.strict->block(level, {8, 63, 8}) == named(c.bundle, "dirt"), "always trampled from this height");
        require(c.strict->block(level, {8, 63, 9}) == field, "the cell beside it stays");
        require(effects.size() == 1 && effects[0].request.relative == 31 && effects[0].from.y == 63.9375 &&
                c.inventory().avatar->position == feet, "the pixel up");
        // Steps and low falls never do.
        c.step({place({8, 63, 8}, field)});
        for (int i = 0; i < 20; ++i) fall(c, 64.3, 63.9375);
        require(c.strict->block(level, {8, 63, 8}) == field, "no more than half a block");
    }
}

CIRCUIT_TEST("farmland that dries lifts creatures, items and players") {
    for (auto game : games) {
        Court c(game);
        std::vector<CommandBody> input{PlayerMove{subject, {8.5, 63.9375, 8.5}, 0, 0, true}};
        for (int x = 6; x < 11; ++x) input.push_back(place({x, 63, 8}, named(c.bundle, "farmland")));
        input.push_back(SummonEntity{"minecraft:cow", {6.5, 63.9375, 8.5}, {}});
        c.step(std::move(input));
        const auto cow = c.strict->dump().overworld().entities.front();
        require(cow.position.y == 63.9375, "standing in the field");
        c.step({SetGameRule{"randomTickSpeed", 4096}});
        int turns = 0;
        while (++turns < 50 && c.strict->block(level, {6, 63, 8}) != named(c.bundle, "dirt")) c.step();
        for (int i = 0; i < 20; ++i) c.step();
        require(c.strict->dump().overworld().entities.front().position.y >= 64, "the cow");
        require(c.inventory().avatar->position == feet, "the player");
    }
}

CIRCUIT_TEST("turtle eggs crack one by one under a player who does not sneak") {
    for (auto game : games) {
        Court c(game);
        const auto one = named(c.bundle, "turtle_egg");
        const auto turns = [&](bool sneaking) {
            c.step({place({8, 64, 8}, one), PlayerMove{subject, {8.5, 64.4375, 8.5}, 0, 0, true}, PlayerSneak{subject, sneaking}});
            int alive = 0;
            while (alive < 2000 && c.strict->block(level, {8, 64, 8}) == one) c.step(), ++alive;
            return alive;
        };
        require(turns(true) == 2000, "sneaking never cracks one");
        const auto walked = turns(false);
        require(walked < 2000 && c.strict->block(level, {8, 64, 8})->is_air(), "one turn in a hundred");
    }
}

} // namespace
