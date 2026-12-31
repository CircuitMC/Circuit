// SPDX-License-Identifier: AGPL-3.0-only
#include "../sim/species_scene.hpp"
#include <circuit/auth/json.hpp>
#include <fstream>
#include <map>

namespace circuit::test::species {
namespace {
constexpr Vec3 target{56.5, 64., 10.5};

// Read the events themselves. A second credit can hide behind an
// advancement that the player already has.
struct Clicks {
    std::string game;
    std::map<std::string, auth::Json> cases;

    explicit Clicks(std::string_view version) : game(version) {
        const auto file = std::format("{}/tests/fixtures/probes/progress/interaction_items-{}.jsonl",
                                      CIRCUIT_SOURCE_DIR, version.substr(5));
        std::ifstream input(file);
        std::string line;
        require(bool(std::getline(input, line)), file);
        const auto header = auth::Json::parse(line).value();
        require(header.string("version") && *header.string("version") == version.substr(5), file);
        while (std::getline(input, line)) {
            const auto row = auth::Json::parse(line).value();
            require(row.string("case") && row.find("value") &&
                    cases.emplace(*row.string("case"), *row.find("value")).second, line);
        }
    }

    void check(std::string name, std::string_view kind, CommandBody spawn, ItemStack held, CommandBody click,
               bool offhand = false) const {
        Scene s(game);
        const auto slot = offhand ? offhand_slot : hotbar_first;
        const auto start = s.step({PlayerPresence{visitor, feet}, PlayerMode{visitor, 0}, std::move(spawn),
                                   SetPlayerSlot{visitor, slot, held}});
        require(entity_in(start, {1}) != nullptr, name);
        const auto& clicks = cases.at(name).items();
        require(!clicks.empty(), name);
        bool riding = false;
        for (const auto& row : clicks) {
            const auto state = s.step({click});
            const auto& inv = state.players.at(0);
            const auto facts = s.strict->criteria();
            require(std::ranges::equal(facts, s.oracle->criteria()), name);
            std::vector<std::string> events, expected;
            if (!riding && inv.avatar->vehicle.value) events.push_back("rode");
            riding = inv.avatar->vehicle.value != 0;
            for (const auto& fact : facts) {
                if (fact.trigger != "minecraft:player_interacted_with_entity") continue;
                require(fact.player == visitor && fact.type == kind, name);
                events.push_back("interacted");
                if (!fact.stack.empty()) {
                    require(fact.stack == held, name);
                    events.push_back("interacted_with");
                    events.push_back(fact.stack.count == 4 ? "interacted_with_all" : "interacted_with_fewer");
                }
            }
            require(row.find("events") && row.string("held"), name);
            for (const auto& event : row.find("events")->items()) expected.push_back(event.as_string());
            require(events == expected, game + " events for " + name);
            if (held.item == items::lead && kind != "minecraft:oak_boat")
                require(!state.overworld().entities.front().leash(), name);
            held = inv.slots[slot];
            const auto& main = inv.slots[hotbar_first];
            const auto left = main.empty() ? "nothing" : std::format("{} {}", items::info(main.item)->name.substr(10), main.count);
            require(left == *row.string("held"), game + " hand after " + name);
        }
    }
};

CIRCUIT_TEST("recorded interactions include igniting a creeper and using boats and carts") {
    for (auto game : games) {
        Clicks clicks(game);
        SpawnCreeper creeper{.position = target, .no_ai = true, .no_gravity = true};
        clicks.check("fire_charge on creeper", "minecraft:creeper", creeper, {items::fire_charge, 4}, PlayerIgniteCreeper{visitor, {1}, 0});
        clicks.check("flint_and_steel on creeper", "minecraft:creeper", creeper, {items::flint_and_steel, 1}, PlayerIgniteCreeper{visitor, {1}, 0});
        clicks.check("wheat in the other hand on cow", "minecraft:cow", SpawnAnimal{AnimalSpecies::cow, target},
                     {items::wheat, 4}, PlayerUseAnimal{visitor, {1}, 1, true}, true);

        const PlayerBoat board{visitor, {1}, PlayerBoat::Action::board};
        SummonEntity boat{"minecraft:oak_boat", target, {}};
        boat.boat.emplace().no_gravity = true;
        clicks.check("lead on oak_boat", boat.type, boat, {items::lead, 4}, board);
        clicks.check("stick on oak_boat", boat.type, boat, {items::stick, 4}, board);
        boat.type = "minecraft:oak_chest_boat";
        boat.boat->slots.resize(27);
        clicks.check("air on oak_chest_boat", boat.type, boat, {}, board);

        SummonEntity cart{"minecraft:minecart", target, {}};
        clicks.check("boarding a cart twice", cart.type, cart, {}, board);
        cart.type = "minecraft:chest_minecart";
        cart.cart.emplace().slots.resize(27);
        clicks.check("air on chest_minecart", cart.type, cart, {}, PlayerCart{visitor, {1}});
        cart.type = "minecraft:hopper_minecart";
        cart.cart->slots.resize(5);
        clicks.check("air on hopper_minecart", cart.type, cart, {}, PlayerCart{visitor, {1}});
        cart.type = "minecraft:furnace_minecart";
        cart.cart->slots.clear();
        cart.cart->device = FurnaceCart{};
        const PlayerCart stoke{visitor, {1}, 0, false, 0, true};
        clicks.check("coal on furnace_minecart", cart.type, cart, {items::coal, 4}, stoke);
        clicks.check("stick on furnace_minecart", cart.type, cart, {items::stick, 4}, stoke);
    }
}

CIRCUIT_TEST("recorded interactions with a lead on a zombie or creeper differ between releases") {
    for (auto game : games) {
        Clicks clicks(game);
        const PlayerUseAnimal use{visitor, {1}, 0, true};
        const SpawnZombie zombie{.position = target, .no_ai = true, .no_gravity = true};
        const SpawnCreeper creeper{.position = target, .no_ai = true, .no_gravity = true};
        clicks.check("lead on zombie", "minecraft:zombie", zombie, {items::lead, 4}, use);
        clicks.check("one lead on creeper", "minecraft:creeper", creeper, {items::lead, 1}, use);
        clicks.check("stick on creeper", "minecraft:creeper", creeper, {items::stick, 4}, use);
    }
}

CIRCUIT_TEST("recorded interactions include offering a golden apple without weakness") {
    for (auto game : games) {
        Clicks clicks(game);
        const SpawnResident zombie{.position = target, .no_ai = true, .no_gravity = true, .infected = true};
        clicks.check("golden_apple on zombie_villager", "minecraft:zombie_villager", zombie,
                     {items::golden_apple, 4}, PlayerVisit{visitor, {1}, 0});
    }
}

} // namespace
} // namespace circuit::test::species
