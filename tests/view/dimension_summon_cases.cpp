// SPDX-License-Identifier: AGPL-3.0-only
#include "dimension_fixture.hpp"
#include "../../src/view/animal_summon.hpp"
#include "../../src/view/item_summon.hpp"

namespace circuit::test::avatar::worlds {
namespace {
constexpr std::string_view cow = "{NoAI:1b,NoGravity:1b,PersistenceRequired:1b}";
constexpr std::string_view stack = R"({Item:{id:"minecraft:stone",count:1},PickupDelay:10000})";

// Both official servers summon above and below the blocks of a level. What
// Circuit can save bounds the height.
CIRCUIT_TEST("local item and animal summons check the requested world's exact height before narrowing coordinates") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& game = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto& tables = *protocol::ContentTables::for_protocol(game.protocol);
        for (auto [y, in_main, in_other] : {
                 std::tuple{"-131136.001", false, false}, {"-131136", true, false}, {"-131072.001", true, false},
                 {"-131072", true, true}, {"-64.001", true, true}, {"320", true, true}, {"4351.999", true, true}, {"4352", true, false},
                 {"4415.999", true, false}, {"4416", false, false}}) {
            std::array<std::string_view, 4> animal{"0", y, "1", cow}, item{"0", y, "1", stack};
            require(view::animal_summon(game, AnimalSpecies::cow, animal).has_value() == in_main &&
                    view::item_summon(game, tables, item).has_value() == in_main, "original Overworld bounds");
            for (auto other : {nether, end})
                require(view::animal_summon(game, AnimalSpecies::cow, animal, other).has_value() == in_other &&
                        view::item_summon(game, tables, item, other).has_value() == in_other, "non-Overworld bounds");
        }
    }
}

CIRCUIT_TEST("summon resolves loaded columns and records the command in its sender's world") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (auto other : {nether, end}) {
        Fixture f(version);
        require(f.move(f.a, other), "transfer operator");
        f.flush();
        const auto send = [&](Id id, const std::string& text) {
            f.h.network.receive(id, f.h.play("chat_command").string(text, 32767).take());
        };
        const auto animal = std::string(cow), item = std::string(stack);
        send(f.a, "summon cow 2 -140000 1 " + animal);
        send(f.a, "summon item 3 5000 1 " + item);
        send(f.a, "summon cow 2 0 1 " + animal);
        send(f.a, "summon item 3 255.5 1 " + item);
        send(f.b, "summon cow 2 -1 1 " + animal);
        send(f.b, "summon item 3 256 1 " + item);
        // The active-animal contract remains Overworld-only, and operators
        // cannot use another dimension's ticket to load a remote column.
        const std::string profile = R"({NoAI:0b,NoGravity:1b,PersistenceRequired:1b,attributes:[{id:"minecraft:movement_speed",base:0.0d}]})";
        send(f.a, "summon cow 2 1 1 " + profile);
        send(f.b, "summon cow 2 1 1 " + profile);
        send(f.a, "summon item 2048 2 3 " + item);
        f.sessions.process(f.h.network, f.h.out, *f.h.engine);
        const auto batch = f.h.queue.drain();
        require(batch.size() == 5 && batch[0].dimension == other && batch[1].dimension == other &&
                batch[2].dimension == level && batch[3].dimension == level && batch[4].dimension == level,
                "only supported and available targets reach the queue");
        require(contracts::get<SpawnAnimal>(batch[0].body).position == Vec3{2.5, 0, 1.5} &&
                contracts::get<SpawnItem>(batch[1].body).position == Vec3{3.5, 255.5, 1.5} &&
                contracts::get<SpawnAnimal>(batch[2].body).position.y == -1 &&
                contracts::get<SpawnItem>(batch[3].body).position.y == 256 &&
                contracts::get<SpawnAnimal>(batch[4].body).controlled_cow, "exact positions and activity profile");
        f.h.engine->advance(batch);
        const auto state = f.h.engine->dump();
        require(state.level(other).entities.size() == 2 && state.level(level).entities.size() == 3 &&
                state.level(other == end ? nether : end).entities.empty(), "actual per-world births");
    }
}
} // namespace
} // namespace circuit::test::avatar::worlds
