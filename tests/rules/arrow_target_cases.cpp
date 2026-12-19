// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "rule_stub.hpp"
#include "../../src/gameplay/arrow_target.hpp"
#include <circuit/gameplay/level_random.hpp>
#include <array>
#include <cmath>

namespace {
using namespace circuit::gameplay;
using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("arrow contacts widen by flight turn and release before reaching a fixed outer face") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        circuit::test::rules::RuleStub ctx(bundle);
        Entity arrow(EntityKind::arrow);
        arrow.position = {0, 0.75, 0};
        arrow.velocity = {2, 0, 0};
        const auto face = [&](double offset) { return physics::box_at({1.5, 0, offset}, 0.9f, 1.4f); };
        constexpr std::array margins{0.f, 0.f, 0.05f, 0.10f, 0.15f, 0.20f, 0.25f, 0.30f, 0.30f};
        for (std::uint32_t i = 0; i != margins.size(); ++i) {
            arrow.tick_count = i + 1;
            const auto expected = bundle.protocol == 769 ? 0.30f : margins[i];
            const double margin = detail::arrow_margin(ctx, arrow);
            require(margin == expected, "measured lateral growth");
            const auto t = detail::arrow_intersection(arrow, face(0), margin);
            require(t && *t == (1.5 - 0.9f / 2 - expected) / 2, "fraction of the original segment");
            require(detail::arrow_intersection(arrow, face(0.70), margin).has_value() ==
                    (bundle.protocol == 769 || i >= 6), "lateral lane");
        }
        arrow.tick_count = 14;
        const auto margin = detail::arrow_margin(ctx, arrow);
        require(detail::arrow_intersection(arrow, face(0.75000005), margin) &&
                !detail::arrow_intersection(arrow, face(0.750000125), margin), "grazing the outer edge");
    }
}

CIRCUIT_TEST("arrow contact accepts entering faces along each axis and never starts inside") {
    const physics::Aabb unit{0, 0, 0, 1, 1, 1};
    Entity arrow(EntityKind::arrow);
    arrow.position = {0.25, 0.5, 0.5};
    arrow.velocity = {2, 0, 0};
    require(!detail::arrow_intersection(arrow, unit, 0.3), "already overlapping");
    arrow.position = {0.25, 2, 0.5};
    arrow.velocity = {0, -2, 0};
    require(detail::arrow_intersection(arrow, unit, 0) == 0.5, "downward approach");
    arrow.velocity = {0, 2, 0};
    require(!detail::arrow_intersection(arrow, unit, 0), "moving away");
    arrow.position = {0.5, 0.5, -2};
    arrow.velocity = {0.5, 0.5, 4};
    require(detail::arrow_intersection(arrow, unit, 0) == 0.5, "diagonal");
}

CIRCUIT_TEST("arrow damage rounds speed after power and advances only the critical shot stream") {
    Entity arrow(EntityKind::arrow);
    auto& shot = arrow.arrow().shot.emplace();
    shot.owner = {8, 12};
    arrow.velocity = {2, 0, 0};
    require(detail::roll_arrow_damage(arrow) == 4 && !arrow.seeded, "normal shot");
    shot.power = 5;
    arrow.velocity = {0, 0, -1.75};
    require(detail::roll_arrow_damage(arrow) == 9 && !arrow.seeded, "enhanced shot");
    shot.critical = true;
    arrow.seeded = true;
    arrow.own_random = 0x12ab;
    auto stream = LevelRandom::from_state(arrow.own_random);
    for (int i = 0; i != 64; ++i) {
        const auto before = arrow;
        auto resumed = before;
        const int expected = 9 + stream.next_int(6);
        require(detail::roll_arrow_damage(arrow) == expected && detail::roll_arrow_damage(resumed) == expected &&
                arrow.own_random == resumed.own_random && arrow.own_random == stream.state(), "one bounded draw");
    }
}
} // namespace
