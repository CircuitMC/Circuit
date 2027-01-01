// SPDX-License-Identifier: AGPL-3.0-only
// Growth and support where no recording can look: the work of many players,
// a column's first tick, and shapes that stand shifted.
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/rules.hpp>
#include <circuit/gameplay/shifted_shapes.hpp>
#include <circuit/runtime/strict.hpp>
#include <set>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
namespace registry = circuit::gameplay::registry;
constexpr auto level = DimensionId::overworld;

BlockState named(std::string_view release, std::string_view block, std::initializer_list<registry::Property> properties = {}) {
    const auto id = registry::find_block(release, block).value();
    auto all = registry::properties(registry::block(id).default_state);
    for (auto& [name, value] : all)
        for (const auto& [key, wanted] : properties)
            if (name == key) value = wanted;
    return BlockState::registered(registry::state_of(id, all).value());
}

struct Pair {
    const VersionBundle& bundle;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;
    explicit Pair(std::string_view game) : bundle(**BundleRegistry::select_for_replay(game, portal_rules)) {
        WorldDump seed;
        seed.entity_namespace = circuit::entity::Uuid{71, 9};
        seed.next_entity_id = 1;
        open(seed);
    }
    void open(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 41, {}, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, {}, &state);
    }
    void step(std::vector<CommandBody> input = {}) {
        const auto actions = admit(std::move(input));
        strict->advance(actions);
        oracle->advance(actions);
        require(strict->dump() == oracle->dump() && strict->trace() == oracle->trace(), "the oracle sees the same");
    }
    BlockState at(BlockPos p) const { return strict->block(level, p).value(); }
};

CIRCUIT_TEST("random tick selection of every modeled state agrees with its registry equivalent") {
    using namespace circuit::gameplay;
    for_each_modeled_state([](BlockState s) {
        const auto state = registry_equivalent(s);
        const bool expected = state && takes_random_ticks(BlockState::registered(*state));
        require(takes_random_ticks(s) == expected, "modeled random tick eligibility");
    });
    require(!takes_random_ticks(blocks::water_source()) && ticks_section_randomly(blocks::water_source()),
            "water still advances the section's picks");
    require(takes_random_ticks(blocks::door(blocks::DoorKind::copper, Direction::north, true)),
            "the upper half counts even though only the lower half weathers");
}

CIRCUIT_TEST("the order of random ticks is built again only for other chunks") {
    // Fifty players over 120 by 120 chunks: all move in every tick, by a
    // hair, and one in ten ticks each goes a third of a block on.
    std::map<PlayerKey, circuit::gameplay::Presence> players;
    circuit::gameplay::RandomTickOrder order;
    std::vector<ChunkPos> before;
    std::size_t changed = 0;
    constexpr int ticks = 60;
    for (int t = 0; t < ticks; ++t) {
        for (std::uint64_t i = 0; i < 50; ++i) {
            auto& p = players[PlayerKey{1, i}];
            p.player = {1, i};
            p.position = {static_cast<double>(i % 10) * 180. - 810. + t / 10 * 0.3 + t % 10 * 1.e-7, 70., static_cast<double>(i / 10) * 360. - 720. + t / 10 * 0.2};
        }
        std::vector<ChunkPos> chosen;
        for (int x = -60; x < 60; ++x)
            for (int z = -60; z < 60; ++z)
                if (circuit::gameplay::random_ticks_run(circuit::contracts::RandomTickRange::block_ticking_near_player, 31, {x, z}, players)) chosen.push_back({x, z});
        order.reset();
        const auto& got = order.of(chosen, true);
        require(got == circuit::gameplay::random_tick_order(chosen, true), "the kept order is the one of these chunks");
        require(got.size() == chosen.size() && std::set(got.begin(), got.end()).size() == got.size(), "every chunk once");
        changed += chosen != before;
        before = chosen;
    }
    require(before.size() > 5000, std::format("{} chunks", before.size()));
    require(changed <= ticks / 10 && order.builds() == changed, std::format("{} builds for {} choices in {} ticks", order.builds(), changed, ticks));
}

CIRCUIT_TEST("crops outlive an update in the tick that loads their column") {
    // 1.21.8 alone: on 1.21.4 nothing takes random ticks without a player.
    Pair s("java-1.21.8");
    const auto release = s.bundle.schema.content_release;
    const auto carrots = named(release, "carrots"), wet = named(release, "farmland", {{"moisture", "7"}});
    s.step({ticket(1, {0, 0}, 0), SetGameRule{"randomTickSpeed", 0}, SetDayTime{6000}});
    std::vector<CommandBody> fields, crops;
    for (int z = 0; z < 16; ++z)
        for (const int x : {15, 16}) {
            fields.push_back(place({x, 64, z}, wet));
            crops.push_back(place({x, 65, z}, carrots));
        }
    s.step(std::move(fields));
    s.step(std::move(crops));
    // One column stays as a border that does not tick, the other goes. Both
    // come back in one tick, in which the carrots of the first grow.
    s.step({RemoveTicket{1}, ticket(2, {-2, 0}, 0)});
    s.step({SetGameRule{"randomTickSpeed", 3000}});
    for (int t = 0; t < 5; ++t) s.step();
    require(!s.strict->block(level, {16, 65, 8}) && s.at({15, 65, 8}) == carrots, std::format("the first column waits ({}), the second is gone",
            registry::notation(circuit::gameplay::physics::registry_state_of(s.at({15, 65, 8})).value())));
    s.step({ticket(3, {0, 0}, 0)});
    int grown = 0, left = 0;
    for (int z = 0; z < 16; ++z) {
        grown += s.at({15, 65, z}) != carrots;
        left += registry::game_name(*registry::block_of(circuit::gameplay::physics::registry_state_of(s.at({16, 65, z})).value())) == "carrots";
    }
    require(grown > 0, "carrots grew beside the crops in the tick that loaded them");
    require(left == 16, std::format("{} of 16 crops stand", left));
}

CIRCUIT_TEST("pale moss and resin drop once on losing support without loot tables") {
    for (const std::string_view game : {"java-1.21.4", "java-1.21.8"}) {
        Pair s(game);
        const auto release = s.bundle.schema.content_release;
        s.step({ticket(1, {0, 0}, 0), SetGameRule{"randomTickSpeed", 0}});
        s.step({place({3, 64, 3}, blocks::stone()), place({4, 65, 3}, blocks::stone()), place({4, 66, 3}, blocks::stone()),
                place({8, 64, 3}, blocks::stone()), place({8, 65, 2}, blocks::stone())});
        s.step({place({3, 65, 3}, named(release, "pale_moss_carpet", {{"bottom", "true"}, {"east", "low"}})),
                place({3, 66, 3}, named(release, "pale_moss_carpet", {{"bottom", "false"}, {"east", "low"}})),
                place({8, 65, 3}, named(release, "resin_clump", {{"down", "true"}, {"north", "true"}}))});
        s.step({place({8, 65, 2}, blocks::air())});
        require(s.at({8, 65, 3}) == named(release, "resin_clump", {{"down", "true"}}) &&
                !count_items(s.strict->dump(), items::resin_clump), "the first face goes without a drop");
        s.open(s.strict->dump());
        require(s.at({3, 66, 3}) == named(release, "pale_moss_carpet", {{"bottom", "false"}, {"east", "low"}}),
                "the wall is still there after reopening");
        s.step({place({3, 64, 3}, blocks::air()), place({8, 64, 3}, blocks::air())});
        const auto after = s.strict->dump();
        require(s.at({3, 65, 3}).is_air() && s.at({3, 66, 3}).is_air() && count_items(after, items::pale_moss_carpet) == 1,
                "the carpet and its wall give one carpet");
        require(s.at({8, 65, 3}).is_air() && count_items(after, items::resin_clump) == 1, "the last face gives one clump");
    }
}

CIRCUIT_TEST("cactus flowers and leaf litter drop on losing support without loot tables") {
    Pair s("java-1.21.8");
    const auto release = s.bundle.schema.content_release;
    s.step({ticket(1, {0, 0}, 0), SetGameRule{"randomTickSpeed", 0}});
    s.step({place({3, 64, 3}, blocks::stone()), place({7, 64, 3}, blocks::stone()), place({11, 64, 3}, blocks::stone())});
    s.step({place({3, 65, 3}, named(release, "cactus_flower")),
            place({7, 65, 3}, named(release, "leaf_litter", {{"segment_amount", "2"}})),
            place({11, 65, 3}, named(release, "leaf_litter", {{"segment_amount", "1"}}))});
    s.step({place({3, 64, 3}, blocks::air()), place({7, 64, 3}, blocks::air())});
    require(count_items(s.strict->dump(), items::cactus_flower) == 1, "one flower");
    require(count_items(s.strict->dump(), items::leaf_litter) == 2, "two segments");
    s.step({place({11, 64, 3}, blocks::air())});
    require(count_items(s.strict->dump(), items::leaf_litter) == 3, "one more segment");
}

CIRCUIT_TEST("plants losing support after a restart drop their fixed stacks without loot tables") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pair s(game);
        const auto release = s.bundle.schema.content_release;
        s.step({ticket(1, {0, 0}, 0), SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doMobSpawning", 0}, SetDayTime{6000}});
        const auto field = named(release, "farmland"), log = named(release, "jungle_log");
        s.step({place({2, 64, 2}, field), place({5, 64, 2}, field), place({8, 64, 2}, field),
                place({11, 64, 2}, field), place({14, 64, 2}, field), place({2, 65, 7}, log), place({5, 65, 7}, log),
                place({8, 64, 8}, named(release, "dirt")), place({11, 64, 8}, field)});
        s.step({place({2, 65, 2}, named(release, "potatoes", {{"age", "2"}})),
                place({5, 65, 2}, named(release, "beetroots", {{"age", "1"}})),
                place({8, 65, 2}, named(release, "torchflower_crop", {{"age", "1"}})),
                place({11, 65, 2}, named(release, "pitcher_crop", {{"half", "lower"}, {"age", "0"}})),
                place({14, 65, 2}, named(release, "pitcher_crop", {{"half", "lower"}, {"age", "1"}})),
                place({2, 65, 8}, named(release, "cocoa", {{"facing", "north"}, {"age", "1"}})),
                place({5, 65, 8}, named(release, "cocoa", {{"facing", "north"}, {"age", "2"}})),
                place({8, 65, 8}, named(release, "pitcher_plant", {{"half", "lower"}})),
                place({8, 66, 8}, named(release, "pitcher_plant", {{"half", "upper"}}))});
        if (release == "1.21.8") s.step({place({11, 65, 8}, named(release, "cactus_flower"))});
        s.open(s.strict->dump());
        const auto air = blocks::air();
        s.step({place({2, 64, 2}, air), place({5, 64, 2}, air), place({8, 64, 2}, air),
                place({11, 64, 2}, air), place({14, 64, 2}, air), place({2, 65, 7}, air), place({5, 65, 7}, air),
                place({8, 64, 8}, air), place({11, 64, 8}, air)});
        const auto state = s.strict->dump();
        require(count_items(state, items::potato) == 1 && count_items(state, items::beetroot_seeds) == 1 &&
                count_items(state, items::torchflower_seeds) == 1, "one planting item per field crop");
        require(count_items(state, items::pitcher_pod) == 2 && count_items(state, items::pitcher_plant) == 1 &&
                s.at({8, 66, 8}).is_air(), "one pod per young crop and one plant for both halves");
        require(count_items(state, items::cocoa_beans) == 4, "one bean from young cocoa and three from ripe cocoa");
        if (release == "1.21.8") require(count_items(state, items::cactus_flower) == 1, "the flower falls");
    }
}

CIRCUIT_TEST("bone meal on mushrooms, fungi and azaleas takes its first roll without a generator") {
    constexpr PlayerKey gardener{12, 18};
    constexpr BlockPos plant{8, 65, 8};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pair s(game);
        const auto release = s.bundle.schema.content_release;
        s.step({ticket(1, {0, 0}, 0), SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doMobSpawning", 0},
                place({8, 64, 10}, blocks::stone()), PlayerPresence{gardener, {8.5, 65, 10.5}}, PlayerMode{gardener, 0}});
        const auto try_meal = [&](std::string_view name, std::string_view ground, bool accepts) {
            const auto before = named(release, name);
            s.step({place(plant, blocks::air()), place(plant.relative(Direction::down), named(release, ground)),
                    place(plant, before), SetPlayerSlot{gardener, hotbar_first, {items::bone_meal, 5}}});
            s.step({PlayerUse{gardener, hotbar_first, plant, Direction::up, Direction::north, Direction::north, false, true, 3, 3}});
            const auto effects = of_kind(s.strict->events(), TraceKind::level_event);
            require(effects.size() == unsigned(accepts) && (!accepts || (effects.front().pos == plant &&
                    effects.front().a == 1505 && effects.front().b == 15)), "particles on accepted uses");
            require(s.strict->player(gardener)->slots[hotbar_first].count == (accepts ? 4 : 5), "survival cost");
            std::uint64_t draws = 0;
            for (const auto& event : s.strict->trace())
                if (event.key.phase == Phase::commands && event.kind == TraceKind::level_random_draw) draws += event.a;
            require(draws == unsigned(accepts), "one growth roll when eligible");
            require(s.at(plant) == before && of_kind(s.strict->trace(), TraceKind::block_changed).empty(),
                    "no temporary removal without a feature");
        };
        try_meal("brown_mushroom", "mycelium", true);
        try_meal("red_mushroom", "mycelium", true);
        try_meal("crimson_fungus", "warped_nylium", false);
        try_meal("crimson_fungus", "crimson_nylium", true);
        try_meal("warped_fungus", "warped_nylium", true);
        try_meal("azalea", "grass_block", true);
        try_meal("flowering_azalea", "grass_block", true);
    }
}

CIRCUIT_TEST("arrows stick in bamboo where it stands") {
    for (const std::string_view game : {"java-1.21.4", "java-1.21.8"}) {
        std::size_t moved = 0;
        for (const BlockPos at : {BlockPos{3, 65, 9}, BlockPos{5, 65, 9}, BlockPos{8, 65, 9}, BlockPos{12, 65, 9}}) {
            Pair s(game);
            const auto release = s.bundle.schema.content_release;
            const auto bamboo = named(release, "bamboo");
            s.step({ticket(1, {0, 0}, 0), SetGameRule{"randomTickSpeed", 0}});
            s.step({place({at.x, 64, at.z}, named(release, "dirt"))});
            s.step({place(at, bamboo)});
            const auto boxes = circuit::gameplay::physics::collision_boxes(bamboo, at, s.bundle);
            require(boxes.size() == 1, "one stalk");
            const auto& box = boxes.front();
            moved += box.min_x != circuit::gameplay::physics::collision_boxes(bamboo, release).front().min_x;
            auto state = s.strict->dump();
            auto& e = state.level(level).entities.emplace_back(EntityKind::arrow);
            e.assign_spawn_id({state.next_entity_id++});
            e.uuid = {7, e.id.value};
            e.position = {at.x + (box.min_x + box.max_x) / 2, 65.6, at.z - 3.};
            e.velocity = {0., 0., 1.6};
            s.open(state);
            for (int t = 0; t < 10; ++t) s.step();
            const auto stuck = [&] {
                const auto now = s.strict->dump();
                const auto& all = now.overworld().entities;
                const auto it = std::ranges::find(all, EntityKind::arrow, &Entity::kind);
                require(it != all.end() && it->arrow().in_ground, std::format("{}: an arrow in the stalk at {},{}", game, at.x, at.z));
                return it->position;
            };
            const auto first = stuck();
            require(std::abs(first.z - (at.z + box.min_z)) < 0.1, "at the side it was shot at");
            for (int t = 0; t < 20; ++t) s.step();
            require(stuck() == first, "it stays");
        }
        require(moved >= 3, "stalks away from the registry's place");
    }
}
} // namespace
