// SPDX-License-Identifier: AGPL-3.0-only
#include "navigation_pen.hpp"
#include "../support/check.hpp"
#include "../../src/gameplay/cow_breeding.hpp"
#include "../../src/gameplay/ground_walk.hpp"
#include "../../src/gameplay/ground_path.hpp"
#include <set>

namespace {
using namespace circuit::contracts;
using namespace circuit::gameplay;
using namespace circuit::gameplay::detail;
using circuit::test::require;

struct Pen : circuit::test::rules::Pen {
    explicit Pen(const char* game) : circuit::test::rules::Pen(**BundleRegistry::select_for_replay(game, portal_rules)) {}
    int gap{};
    BlockState load_block(BlockPos p) override {
        if (p.x == 1 && p.y >= 64 && p.z >= 0 && p.z < gap) {
            ++reads;
            return blocks::air();
        }
        return circuit::test::rules::Pen::load_block(p);
    }
    std::size_t follow() {
        reads = 0;
        ++time;
        require(animal::advance_breeding(*this, cow.id, 0, 0).has_value(), "one food turn");
        return reads;
    }
};

CIRCUIT_TEST("path work for an unreachable wheat holder falls while the pen stays closed") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pen field(game);
        const auto first = field.follow();
        const auto again = field.follow();
        const auto& cow = field.cow;
        require(cow.animal().food_follow.active && cow.position.x == .5 && cow.tick_count == 2, "still following");
        require(again < first / 2, "reuse both searches");
        field.gap = 1;
        field.follow();
        require(cow.position.x > .5, "walk through as soon as the gate opens");
        field.user.slots[hotbar_first] = {};
        field.follow();
        field.follow();
        require(!cow.animal().food_follow.active && cow.animal().food_follow.cooldown, "still notice the missing wheat");
    }
}

CIRCUIT_TEST("path work for a spider at a narrow opening falls without losing wall pressure") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pen field(game);
        field.gap = 1;
        Entity spider{EntityKind::spider};
        spider.position = {0., 64., 1.};
        spider.on_ground = true;
        const auto press = [&] {
            field.reads = 0;
            Vec3 speed{};
            ++spider.tick_count;
            pursue_ground(field, spider, {1.4f, .9f, .3f, 16.}, {7, 64, 0}, spider.spider().yaw, speed, true);
            require(speed.x > 0. && spider.ground_roam(), "push toward the player");
            return field.reads;
        };
        const auto first = press();
        // The original walk reads over 14,000 blocks a turn. Bound a
        // repeat independently of savings on the first search.
        const auto again = press();
        require(again <= first && again < 7000 && !spider.ground_roam()->heading, "reuse a failed search while pressing");
        field.gap = 2;
        press();
        require(spider.ground_roam()->heading == 6, "choose the passage as soon as it widens");
    }
}

CIRCUIT_TEST("path work rechecks loaded ground, rough blocks and the limits of a walk") {
    using namespace circuit::gameplay::animal;
    Pen field("java-1.21.8");
    bool loaded = true, web = false, rough = false;
    const GroundView map{field.world(), [&](ChunkPos p) { return loaded || p.x == 0; },
        [&](BlockPos p) {
            require(loaded || chunk_of(p).x == 0, "never read unloaded ground");
            if (web && p == BlockPos{16, 64, 1}) rough = true;
            return p.y < 64 ? GroundCell::solid : GroundCell::open;
        }, &field, &rough};
    GroundLimits limits{{.9f, 1.4f}, 0, 0, 3, 128, 3};
    const auto walk = [&] { return ground_path(map, limits, {15, 64, 1}, {18, 64, 1}); };
    const auto first = walk();
    require(first.end == PathEnd::reached && !rough, "a dry approach");
    web = true;
    require(walk().nodes == first.nodes && rough, "web in an open cell calls for the shape walk");
    rough = false;
    require(walk().nodes == first.nodes && rough, "report rough ground on every turn");
    loaded = rough = false;
    require(walk().end == PathEnd::incomplete && !rough, "unloaded since last turn");
    loaded = true;
    require(walk().nodes == first.nodes && rough, "loaded again");
    limits.travel = 2;
    require(walk().end == PathEnd::blocked, "a shorter travel limit");
}

CIRCUIT_TEST("path work distinguishes a new budget, body and destination on the same ground") {
    Pen field("java-1.21.4");
    field.gap = 1;
    PathBody body;
    body.cost = usual_costs();
    body.near = usual_margins();
    const auto walk = [&](int x = 4) { return find_way(field, body, {-1, 64, 0}, {x, 64, 0}); };
    const auto first = walk();
    const auto again = walk();
    require(first.end == WayEnd::reached && again.cells == first.cells && again.expanded == first.expanded, "same path");
    body.budget = 1;
    require(walk().end == WayEnd::exhausted, "expand only one cell");
    body.budget = 256;
    body.wide = 2;
    require(walk().end != WayEnd::reached, "cannot fit");
    body.wide = 1;
    require(walk(6).cells.back() == BlockPos{6, 64, 0}, "new destination");
}

CIRCUIT_TEST("path work for a foothold and an edge reads just the body and its support") {
    Pen field("java-1.21.4");
    PathBody body;
    body.cost = usual_costs();
    body.near = usual_margins();
    const BlockPos p{-2, 64, 0};
    require(foothold(field, body, p) == 64. && field.reads == 3, "no cost margin around a foothold");
    field.reads = 0;
    require(way_step(field, body, p, 1, 0) == BlockPos{-1, 64, 0} && field.reads == 6, "two bodies and supports");
}

CIRCUIT_TEST("path work classifies overlapping cells only once in a fresh search") {
    struct Course : Pen {
        Course() : Pen("java-1.21.8") {}
        std::set<BlockPos> seen;
        bool missing{};
        BlockState load_block(BlockPos p) override {
            seen.insert(p);
            if (missing && p.x >= 0) {
                ++reads;
                return BlockState::unloaded_sentinel();
            }
            return Pen::load_block(p);
        }
    } field;
    PathBody body;
    body.cost = usual_costs();
    body.near = usual_margins();
    body.travel = 8;
    const auto walk = [&](int goal) {
        field.reads = 0;
        field.seen.clear();
        auto way = find_way(field, body, {-4, 64, 31}, {goal, 64, 31});
        require(!field.seen.empty() && field.reads == field.seen.size(), "one classification per position");
        return way;
    };
    require(walk(4).cells.back() == BlockPos{0, 64, 31}, "against the wall");
    field.missing = true;
    require(walk(5).end == WayEnd::incomplete, "the column vanished");
    field.missing = false;
    field.gap = 64;
    require(walk(2).end == WayEnd::reached, "newly loaded opening");
}
} // namespace
