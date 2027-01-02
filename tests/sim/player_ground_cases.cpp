// SPDX-License-Identifier: AGPL-3.0-only
// Ground that gives way under a player (survival/landings, survival/egg_steps).
#include "player_court.hpp"
#include <circuit/gameplay/entity_bounds.hpp>

namespace {
using namespace circuit::test;
using namespace circuit::test::court;
using namespace circuit::gameplay;

BlockState named(const VersionBundle& b, std::string_view name) {
    if (name == "stone") return blocks::stone();
    if (name == "slime_block") return blocks::slime();
    if (name == "honey_block") return blocks::honey();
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
        c.step(std::move(input));
        const auto cow = c.birth("cow", {6.5, 63.9375, 8.5});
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
            // Whoever keeps the key held says so in every turn.
            while (alive < 2000 && c.strict->block(level, {8, 64, 8}) == one) c.step({PlayerSneak{subject, sneaking}}), ++alive;
            return alive;
        };
        const auto crept = turns(true);
        require(crept == 2000, std::format("sneaking cracks one after {}", crept));
        const auto walked = turns(false);
        require(walked < 2000 && c.strict->block(level, {8, 64, 8})->is_air(), "one turn in a hundred");
    }
}

CIRCUIT_TEST("the attributes of a cow decide how it falls and what the landing costs") {
    // survival/creature_attributes: ten blocks down, the height after ten
    // turns and the health at rest (1.21.4 and 1.21.8).
    struct Row { Key key; double base, y; float old, last; };
    const Row rows[] = {{Key::gravity, .08, -3.346270382411404, 3, 3}, {Key::gravity, .02, -.836567595602844, 3, 3},
                        {Key::gravity, .2, -8.36567595602851, 4, 3}, {Key::gravity, 0, 0, 10, 10},
                        {Key::gravity, -.01, .418283797801436, 10, 10}, {Key::fall_damage_multiplier, 0, -3.346270382411404, 10, 10},
                        {Key::fall_damage_multiplier, .5, -3.346270382411404, 6, 7}, {Key::fall_damage_multiplier, 2, -3.346270382411404, 0, 0},
                        {Key::safe_fall_distance, 0, -3.346270382411404, 0, 0}, {Key::safe_fall_distance, 8, -3.346270382411404, 8, 8},
                        {Key::safe_fall_distance, 20, -3.346270382411404, 10, 10}};
    for (auto game : games) for (const auto& row : rows) {
        Court c(game);
        c.birth("cow", {6.5, 74, 6.5});
        auto state = c.strict->dump();
        auto& cow = state.level(level).entities.front();
        cow.position = {6.5, 74, 6.5};
        cow.velocity = {};
        require(cow.set_saved_attributes(SavedAttributes::make({{row.key, row.base, {}}}).value()), "a cow has these");
        c.open(state);
        for (int i = 0; i < 10; ++i) c.step();
        const auto falling = c.strict->dump().overworld().entities.front();
        require(std::abs(falling.position.y - 74 - row.y) < 1e-9, "the way after ten turns");
        float health = 10;
        for (int i = 0; i < 40; ++i) {
            const auto now = c.step();
            const auto& all = now.overworld().entities;
            health = all.empty() || all.front().kind != EntityKind::cow ? 0 : all.front().animal_health();
        }
        require(health == (c.bundle.protocol == 772 ? row.last : row.old), std::format("{} of {} leaves {}", attribute_name(row.key), row.base, health));
    }
}

CIRCUIT_TEST("the tempt range attribute of a cow decides who it follows") {
    for (auto game : games) for (const double range : {3., 10.}) {
        Court c(game);
        c.birth("cow", {4.5, 64, 8.5});
        c.step({SetPlayerSlot{subject, hotbar_first, {items::by_name("minecraft:wheat").value(), 1}}});
        auto state = c.strict->dump();
        auto& cow = state.level(level).entities.front();
        cow.position = {4.5, 64, 8.5};
        require(cow.set_saved_attributes(SavedAttributes::make({{Key::tempt_range, range, {}}}).value()), "a cow has these");
        c.open(state);
        bool follows = false;
        for (int i = 0; i < 20; ++i) follows |= c.step().overworld().entities.front().animal().food_follow.active;
        require(follows == (range > 4), std::format("four blocks away, a range of {}", range));
    }
}

CIRCUIT_TEST("the jump strength of a cow is the speed of its jump") {
    // survival/leaps: a cow that follows food onto a block.
    struct Row { double strength, top; };
    for (auto game : games) for (const auto& [strength, top] : {Row{.42f, 1.2522}, Row{0, 0}, Row{.3, .7003}, Row{.6, 2.3676}, Row{1, 5.9197}}) {
        Court c(game);
        c.step({SetPlayerSlot{subject, hotbar_first, {items::by_name("minecraft:wheat").value(), 1}}});
        for (int z = 1; z < 16; ++z) c.step({place({6, 64, z}, blocks::stone())}); // too long to walk around
        c.birth("cow", {4.5, 64, 8.5});
        auto state = c.strict->dump();
        require(state.level(level).entities.front().set_saved_attributes(SavedAttributes::make({{Key::jump_strength, strength, {}}}).value()), "a cow has it");
        c.open(state);
        double highest = 0;
        for (int i = 0; i < 80; ++i) highest = std::max(highest, c.step().overworld().entities.front().position.y - 64);
        require(std::abs(highest - top) < 1e-4, std::format("{}: a strength of {} rises {}", game, strength, highest));
    }
}

CIRCUIT_TEST("cows take the falls that the official servers recorded on other floors") {
    // survival/animal_falls, five and a half blocks above the floor.
    struct Row {
        std::string_view floor;
        double top;
        float early, late;
    };
    for (auto game : games) for (const auto& [floor, top, early, late] : {Row{"stone", 64, 8, 8}, Row{"hay_block", 64, 9, 10},
                                                                          Row{"slime_block", 64, 10, 10}, Row{"honey_block", 63.9375, 9, 10}}) {
        Court c(game);
        for (int x = 3; x <= 5; ++x) for (int z = 7; z <= 9; ++z)
            c.step({place({x, 63, z}, named(c.bundle, floor))});
        c.birth("cow", {4.5, top + 5.5, 8.5});
        float left = 10;
        for (int i = 0; i < 30; ++i) {
            const auto now = c.step().overworld().entities.front();
            left = now.animal_health();
        }
        require(left == (c.bundle.protocol == 772 ? late : early), std::format("{}: {} leaves {}", game, floor, left));
    }
}

CIRCUIT_TEST("the scale attribute sizes the body and the eyes of creatures") {
    for (auto game : games) for (const auto kind : {"cow", "zombie", "goat", "endermite", "cod", "villager"}) {
        Court c(game);
        c.birth(kind, {4.5, 64, 8.5});
        auto state = c.strict->dump();
        auto& body = state.level(level).entities.front();
        const auto before = circuit::gameplay::detail::entity_box(body);
        const auto eyes = circuit::gameplay::entity_eye_height(body).value();
        require(body.set_saved_attributes(SavedAttributes::make({{Key::scale, 2., {}}}).value()), kind);
        const auto after = circuit::gameplay::detail::entity_box(body);
        require(std::abs((after.max_x - after.min_x) - 2 * (before.max_x - before.min_x)) < 1e-6 &&
                std::abs((after.max_y - after.min_y) - 2 * (before.max_y - before.min_y)) < 1e-6 && after.min_y == before.min_y, kind);
        require(std::abs(circuit::gameplay::entity_eye_height(body).value() - 2 * eyes) < 1e-5, kind);
    }
}

CIRCUIT_TEST("large creatures trample fields where mobGriefing lets them") {
    // survival/animal_falls: six blocks above, all but the chicken and the fox.
    for (auto game : games) for (const bool griefing : {true, false}) for (const auto& [kind, large] : {
             std::pair{"cow", true}, std::pair{"zombie", true}, std::pair{"creeper", true}, std::pair{"chicken", false}, std::pair{"fox", false}}) {
        Court c(game);
        const auto field = named(c.bundle, "farmland");
        c.step({SetGameRule{"mobGriefing", griefing}});
        for (int x = 3; x <= 5; ++x) for (int z = 7; z <= 9; ++z) c.step({place({x, 63, z}, field)});
        c.birth(kind, {4.5, 69, 8.5});
        for (int i = 0; i < 40; ++i) c.step();
        int left = 0;
        for (int x = 3; x <= 5; ++x) for (int z = 7; z <= 9; ++z) left += c.strict->block(level, {x, 63, z}) == field;
        require(left == (large && griefing ? 8 : 9), kind);
    }
}

CIRCUIT_TEST("zombies and bats spare the eggs they fall on") {
    // survival/egg_creatures: a third of the falls cracks an egg under the
    // others, and hardly one under a zombie, who stands on them.
    for (auto game : games) for (const auto& [kind, cracks] : {std::pair{"cow", true}, std::pair{"turtle", true}, std::pair{"armor_stand", true},
                                                              std::pair{"zombie", false}, std::pair{"zombified_piglin", false}, std::pair{"bat", false}}) {
        Court c(game);
        const auto egg = named(c.bundle, "turtle_egg");
        std::vector<BlockPos> nests;
        for (int x = 1; x <= 13; x += 3) for (int z = 1; z <= 13; z += 3) nests.push_back({x, 64, z});
        for (const auto at : nests) {
            c.step({place(at, egg)});
            c.birth(kind, {at.x + .5, 66., at.z + .5});
        }
        for (int i = 0; i < 12; ++i) c.step();
        int left = 0;
        for (const auto at : nests) left += c.strict->block(level, at) == egg;
        require(cracks ? left < 23 && left > 5 : left > 20, std::format("{}: {} nests are whole", kind, left));
    }
}

} // namespace
