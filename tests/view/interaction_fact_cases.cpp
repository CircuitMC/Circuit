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
struct Progress {
    std::string game;
    std::map<std::string, auth::Json> cases;

    Progress(std::string_view version, std::string_view probe, std::string_view topic = "progress") : game(version) {
        const auto file = std::format("{}/tests/fixtures/probes/{}/{}-{}.jsonl",
                                      CIRCUIT_SOURCE_DIR, topic, probe, version.substr(5));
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
};

struct Clicks : Progress {
    explicit Clicks(std::string_view version) : Progress(version, "interaction_items") {}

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
            int kills = 0;
            if (!riding && inv.avatar->vehicle.value) events.push_back("rode");
            riding = inv.avatar->vehicle.value != 0;
            for (const auto& fact : facts) {
                if (fact.trigger == "minecraft:player_killed_entity") {
                    require(fact.player == visitor && fact.type == kind, name);
                    ++kills;
                }
                if (fact.trigger == "minecraft:player_sheared_equipment") {
                    require(fact.player == visitor && fact.type == kind, name);
                    events.push_back("sheared");
                }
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
            const auto* awards = row.find("awards");
            const auto* alice = awards ? awards->find("alice") : nullptr;
            const bool killed = alice && std::ranges::any_of(alice->items(), [](const auto& award) {
                return award.as_string() == "adventure/root/killed_something";
            });
            require(kills == int(killed), game + " kill credit for " + name);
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

CIRCUIT_TEST("an adult happy ghast takes a harness and ignores a snowball as recorded") {
    const Clicks clicks(games[1]);
    const SpawnGroundMob ghast{.species = GroundSpecies::happy_ghast, .position = target, .health = 20.f,
                               .no_ai = true, .no_gravity = true,
                               .equipment = EquipmentProfile::initial(GroundSpecies::happy_ghast)};
    const PlayerUseAnimal use{visitor, {1}, 0, true};
    clicks.check("white_harness on happy_ghast", "minecraft:happy_ghast", ghast, {items::white_harness, 1}, use);
    clicks.check("snowball on happy_ghast", "minecraft:happy_ghast", ghast, {items::snowball, 4}, use);
}

CIRCUIT_TEST("the recorded lead, hand and drop counts survive a checkpoint between clicks") {
    for (auto game : games) {
        const Progress probe(game, "leads", "creatures");
        const auto check = [&](std::string name, EntityKind kind) {
            Scene scene(game);
            auto state = scene.with_player(name == "wolf in creative mode" ? 1 : 0);
            state.players.front().slots[hotbar_first] = {items::lead, 2};
            auto& e = put(state, kind, target, 4411, true);
            e.mob().silent = true;
            if (name == "young horse") e.mob().edit_equipped().profile.age = -24000;
            if (name == "horse of somebody else") {
                auto& horse = std::get<MountData>(e.mob().edit_equipped().profile.data);
                horse.tame = true;
                horse.owner = {1, 2};
            }
            const PlayerUseAnimal use{visitor, e.id, 0, true, name == "wolf, sneaking"};
            scene.open(state);
            const auto& clicks = probe.cases.at(name).items();
            require(clicks.size() == 2, name);
            for (const auto& click : clicks) {
                state = scene.step({use});
                const auto* body = entity_in(state, use.target);
                const auto& held = state.players.front().slots[hotbar_first];
                require(click.find("tied") && click.string("held") && click.find("lying"), name);
                require(body && bool(body->leash()) == click.find("tied")->as_bool() &&
                        held.item == items::lead && std::format("lead {}", held.count) == *click.string("held"), name);
                const auto* lying = click.find("lying")->find("lying");
                unsigned drops{};
                for (const auto& item : state.overworld().entities) if (item.kind == EntityKind::item) {
                    require(item.item().stack == ItemStack{items::lead, 1}, name);
                    ++drops;
                }
                require(drops == (lying ? lying->as_number() : 0), name);
                scene.save(state);
            }
        };
        check("young horse", EntityKind::horse);
        check("horse of somebody else", EntityKind::horse);
        check("wolf in creative mode", EntityKind::wolf);
        check("wolf, sneaking", EntityKind::wolf);
        if (probe.game == games[1]) check("happy_ghast", EntityKind::happy_ghast);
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

CIRCUIT_TEST("recorded farm feeding distinguishes young animals, adults in love and cooldowns") {
    for (auto game : games) {
        const Clicks clicks(game);
        const PlayerUseAnimal use{visitor, {1}, 0, true};
        for (auto species : {AnimalSpecies::cow, AnimalSpecies::sheep, AnimalSpecies::pig, AnimalSpecies::chicken}) {
            const auto type = entity_kind_name(*animal_kind(species));
            const auto item = species == AnimalSpecies::chicken ? items::wheat_seeds :
                              species == AnimalSpecies::pig ? items::carrot : items::wheat;
            SpawnAnimal animal{species, target};
            if (species == AnimalSpecies::chicken) animal.egg_lay_time = 6000;
            clicks.check(std::format("feed {}", type.substr(10)), type, animal, {item, 4}, use);
            animal.age = -24000;
            clicks.check(std::format("feed young {}", type.substr(10)), type, animal, {item, 4}, use);
        }
        const ItemStack wheat{items::wheat, 4};
        clicks.check("carrot on cow", "minecraft:cow", SpawnAnimal{AnimalSpecies::cow, target}, {items::carrot, 4}, use);
        clicks.check("wheat on cow {Age:6000}", "minecraft:cow", SpawnAnimal{AnimalSpecies::cow, target, 6000}, wheat, use);
        clicks.check("wheat on cow {InLove:600}", "minecraft:cow", SpawnAnimal{AnimalSpecies::cow, target, 0, 600}, wheat, use);
    }
}

SpawnGroundMob still_creature(GroundSpecies species) {
    SpawnGroundMob mob{.species = species, .position = target, .no_ai = true, .no_gravity = true, .silent = true};
    if (equipped_species(species)) mob.equipment = EquipmentProfile::initial(species);
    mob.health = mob.equipment ? mob.equipment->maximum(species) : ground_max_health(species);
    return mob;
}

CIRCUIT_TEST("wild wolves accept beef and an adult panda accepts a second bamboo") {
    for (auto game : games) {
        const Clicks clicks(game);
        const PlayerUseAnimal use{visitor, {1}, 0, true};
        const auto wolf = still_creature(GroundSpecies::wolf);
        clicks.check("beef on wild wolf", "minecraft:wolf", wolf, {items::beef, 4}, use);
        clicks.check("cooked_beef on wild wolf", "minecraft:wolf", wolf, {items::cooked_beef, 4}, use);

        clicks.check("feed panda", "minecraft:panda", still_creature(GroundSpecies::panda), {items::bamboo, 4}, use);
    }
}

CIRCUIT_TEST("a fatal cookie credits the player feeding the parrot") {
    for (auto game : games) {
        const Clicks clicks(game);
        const PlayerUseAnimal use{visitor, {1}, 0, true};
        const ItemStack cookies{items::cookie, 4};
        auto bird = still_creature(GroundSpecies::parrot);
        clicks.check("cookie on wild parrot", "minecraft:parrot", bird, cookies, use);
        wildlife::as<wildlife::Parrot>(*bird.equipment).owner = visitor;
        clicks.check("cookie on own parrot", "minecraft:parrot", bird, cookies, use);
        bird.health = 2.f;
        clicks.check("cookie on own hurt parrot", "minecraft:parrot", bird, cookies, use);
    }
}

CIRCUIT_TEST("matching collar dye counts as an item interaction only on the owner's cat") {
    for (auto game : games) {
        const Clicks clicks(game);
        const PlayerUseAnimal use{visitor, {1}, 0, true};
        const ItemStack dye{items::red_dye, 4};
        auto cat = still_creature(GroundSpecies::cat);
        auto wolf = still_creature(GroundSpecies::wolf);
        clicks.check("red_dye on wild cat", "minecraft:cat", cat, dye, use);
        clicks.check("red_dye on wild wolf", "minecraft:wolf", wolf, dye, use);
        cat.cat.owner = visitor;
        wildlife::as<wildlife::Wolf>(*wolf.equipment).owner = visitor;
        clicks.check("red_dye on own cat", "minecraft:cat", cat, dye, use);
        clicks.check("red_dye on own wolf", "minecraft:wolf", wolf, dye, use);
        cat.health = wolf.health = 2.f;
        clicks.check("red_dye on own hurt cat", "minecraft:cat", cat, dye, use);
        clicks.check("red_dye on own hurt wolf", "minecraft:wolf", wolf, dye, use);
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

CIRCUIT_TEST("recorded interactions with a plain name tag depend on the creature") {
    for (auto game : games) {
        Clicks clicks(game);
        const ItemStack tag{items::name_tag, 4};
        const PlayerUseAnimal use{visitor, {1}, 0, true};
        const SpawnResident villager{.position = target, .no_ai = true, .no_gravity = true};
        SpawnGroundMob horse{.species = GroundSpecies::horse, .position = target, .health = 53.f,
                             .no_ai = true, .no_gravity = true};
        horse.equipment = EquipmentProfile::initial(horse.species);
        clicks.check("plain name tag on villager", "minecraft:villager", villager, tag, use);
        clicks.check("plain name tag on horse", "minecraft:horse", horse, tag, use);
        clicks.check("plain name tag on cow", "minecraft:cow", SpawnAnimal{AnimalSpecies::cow, target}, tag, use);
    }
}

CIRCUIT_TEST("only the newer release reports sheared equipment when a wolf loses its armor") {
    for (auto game : games) {
        Clicks clicks(game);
        SpawnGroundMob wolf{.species = GroundSpecies::wolf, .position = target, .no_ai = true, .no_gravity = true, .silent = true};
        wolf.equipment = EquipmentProfile::initial(wolf.species);
        wildlife::as<wildlife::Wolf>(*wolf.equipment).owner = visitor;
        const PlayerUseAnimal use{visitor, {1}, 0, true};
        for (std::uint16_t damage : {0, 4, 12}) {
            wolf.equipment->at(GearSlot::body) = {items::wolf_armor, 1, damage};
            clicks.check(std::format("shears on wolf armor with damage {}", damage), "minecraft:wolf", wolf,
                         {items::shears, 1}, use);
        }
        const SpawnAnimal sheep{AnimalSpecies::sheep, target};
        clicks.check("shears on sheep", "minecraft:sheep", sheep, {items::shears, 1}, use);
    }
}

CIRCUIT_TEST("recorded interactions with shorn sheep leave the shears alone") {
    for (auto game : games) {
        Scene s(game);
        auto state = s.with_player();
        auto& sheep = put(state, EntityKind::sheep, target, 42, true);
        sheep.animal().sheared = true;
        const ItemStack tool{items::shears, 1};
        state.players.at(0).slots[hotbar_first] = tool;
        s.open(state);
        state = s.step({PlayerUseAnimal{visitor, {1}, 0, true}});
        require(state.players.at(0).slots[hotbar_first] == tool &&
                of_kind(s.strict->trace(), TraceKind::sheep_sheared).empty(), game);
        const auto facts = s.strict->criteria();
        require(std::ranges::equal(facts, s.oracle->criteria()), game);
        int count = 0;
        for (const auto& fact : facts) if (fact.trigger == "minecraft:player_interacted_with_entity") {
            require(fact.player == visitor && fact.type == "minecraft:sheep" && fact.stack == tool, game);
            ++count;
        }
        require(count == 1, "shears on sheep {Sheared:1b}");
    }
}

CIRCUIT_TEST("restored courtship credits both parents and only a live birth names a child") {
    for (auto game : games) {
        const Progress probe(game, "event_facts");
        for (auto kind : {EntityKind::cat, EntityKind::frog, EntityKind::turtle}) {
            const bool cats = kind == EntityKind::cat;
            const auto type = entity_kind_name(kind);
            const auto name = cats ? "breed cats of alice and alice" :
                std::format("breed {}, fed by alice and alice", type.substr(10));
            const auto& row = probe.cases.at(name);
            std::vector<std::string> expected, events;
            for (const auto& entry : row.find("events")->items()) {
                const auto& event = entry.items().at(0).as_string();
                if (event.starts_with("bred")) {
                    require(entry.items().at(2).as_string() == "alice", name);
                    expected.push_back(event);
                }
            }

            Scene s(game);
            auto state = s.with_player();
            for (unsigned i = 0; i < 2; ++i) {
                auto& body = put(state, kind, {target.x + i, target.y, target.z});
                // Save on the last turn before birth. Cats remember a UUID,
                // frogs and turtles a local entity number.
                if (cats) {
                    auto& cat = body.mob().edit_cat();
                    cat.profile.owner = cat.profile.love_cause = visitor;
                    cat.profile.in_love = 544;
                    cat.mate = {21, 2 - i};
                    cat.courtship = 57;
                } else {
                    auto& animal = body.mob().edit_equipped();
                    animal.profile.love_cause = visitor;
                    animal.profile.love = 544;
                    animal.mate = {2 - i};
                    animal.courtship = 1;
                }
            }
            s.save(state);
            state = s.step();
            const auto facts = s.strict->criteria();
            require(std::ranges::equal(facts, s.oracle->criteria()), name);
            for (const auto& fact : facts) if (fact.trigger == "minecraft:bred_animals") {
                require(fact.player == visitor, name);
                events.push_back("bred");
                if (fact.type == type && fact.baby == true) events.push_back("bred_child");
                else require(fact.type.empty() && !fact.baby, name);
                require(fact.actors.size() == 2 && fact.actors[0].role == "parent" &&
                        fact.actors[1].role == "partner", name);
                for (const auto& parent : fact.actors) require(parent.type == type && parent.baby == false, name);
                events.push_back("bred_two");
            }
            require(!expected.empty() && events == expected, name);
            s.save(state);
        }
    }
}

CIRCUIT_TEST("recorded gold pickup credits the thrower when she takes her own ingot back") {
    for (auto game : games) {
        Scene s(game);
        s.with_player();
        const ItemStack gold{items::gold_ingot, 2};
        s.step({place({56, 63, 8}, blocks::stone()), SetPlayerSlot{visitor, hotbar_first, gold},
                DropItem{visitor, hotbar_first, false, feet, {}}});
        for (int tick = 0; tick < 40; ++tick) s.step();
        const auto state = s.step({PickUp{visitor, {1}, hotbar_first}});
        require(state.players.at(0).slots[hotbar_first] == gold, "the ingot came back");
        const auto facts = s.strict->criteria();
        require(std::ranges::equal(facts, s.oracle->criteria()), game);
        std::vector<std::string> events, expected;
        for (const auto& fact : facts) {
            require(fact.trigger != "minecraft:thrown_item_picked_up_by_player", "no other thrower");
            if (fact.trigger != "minecraft:thrown_item_picked_up_by_entity") continue;
            require(fact.player == visitor && fact.stack == ItemStack{items::gold_ingot, 1}, game);
            events.push_back("picked_up");
            if (fact.type == "minecraft:player") events.push_back("picked_up_by_player");
        }
        const Progress probe(game, "event_facts");
        const auto* list = probe.cases.at("gold dropped before a adult piglin").find("events");
        require(list && !list->items().empty(), game);
        for (const auto& event : list->items()) expected.push_back(event.as_string());
        require(events == expected, "the player took the gold back before the piglin could");
    }
}

CIRCUIT_TEST("recorded piercing hits repeat the kills so far when a cow survives between phantoms") {
    for (auto game : games) {
        const Progress probe(game, "event_facts");
        const auto& row = probe.cases.at("one bolt through a phantom, a survivor and a phantom");
        require(row.find("events") && !row.find("events")->items().empty(), game);
        std::vector<std::string> expected, events;
        for (const auto& entry : row.find("events")->items()) {
            require(entry.items().at(2).as_string() == "alice", game);
            expected.push_back(entry.items().at(0).as_string());
        }

        Scene s(game);
        auto state = s.with_player();
        const auto phantom = [&](double z) {
            put(state, EntityKind::phantom, {feet.x, feet.y + 1.25, z}, 42, true).hostile_mob().health = 1;
        };
        phantom(feet.z + 3.);
        put(state, EntityKind::cow, {feet.x, feet.y + .8, feet.z + 4.8}, 43, true);
        phantom(feet.z + 6.6);
        auto& arrow = put(state, EntityKind::arrow, {feet.x, feet.y + 1.5, feet.z});
        arrow.velocity.z = 3.15;
        auto& shot = arrow.arrow().shot.emplace(PlayerArrow{visitor, false, false});
        shot.weapon = {items::crossbow, 1, 9};
        shot.pierce = 4;
        s.open(state);
        for (int tick = 0; tick < 3; ++tick) {
            s.step();
            const auto facts = s.strict->criteria();
            require(std::ranges::equal(facts, s.oracle->criteria()), game);
            for (const auto& fact : facts) {
                if (fact.trigger == "minecraft:player_killed_entity") {
                    require(fact.player == visitor && fact.type == "minecraft:phantom", game);
                    events.push_back("killed");
                } else if (fact.trigger == "minecraft:killed_by_arrow") {
                    require(fact.player == visitor && !fact.victims.empty() && fact.victims.size() <= 2, game);
                    for (const auto& victim : fact.victims) require(victim.type == "minecraft:phantom", game);
                    events.push_back("arrow");
                    if (fact.victims.size() == 2) events.push_back("arrow_two_victims");
                }
            }
        }
        require(events == expected, probe.game + " kills and arrow events in flight order");
    }
}

} // namespace
} // namespace circuit::test::species
