// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/animal_contact.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/spawner.hpp>
#include <circuit/protocol/nbt.hpp>
#include <circuit/runtime/strict.hpp>
#include <array>
#include <algorithm>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
constexpr PlayerKey owner{33, 77};
constexpr BlockPos target{9, 64, 2};
constexpr Vec3 feet{8.5, 64, 2.5};
constexpr auto surface = DimensionId::overworld;

struct Yard {
    const VersionBundle& bundle;
    DimensionId level;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;

    explicit Yard(std::string_view version, DimensionId host = surface, std::string_view rules = portal_rules)
        : bundle(**BundleRegistry::select_for_replay(version, rules)), level(host) {
        WorldDump state;
        state.entity_namespace = circuit::entity::Uuid{41, 67};
        state.next_entity_id = 1;
        state.difficulty = 2;
        open(state);
        step({ticket(7, {}, 0)});
        step({place({8, 63, 2}, blocks::stone()), place({9, 63, 2}, blocks::stone()),
              PlayerPresence{owner, feet}, PlayerMode{owner, 0}});
    }
    void open(const WorldDump& state, std::shared_ptr<const GameData> data = {}) {
        rt::EngineOptions options;
        options.data = std::move(data);
        strict = rt::strict_engine_factory()(bundle, 41, options, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, options, &state);
        require(strict->dump() == oracle->dump(), "both engines recover the same station");
    }
    WorldDump step(std::vector<CommandBody> commands = {}) {
        const auto actions = admit(std::move(commands), [&](std::size_t) { return level; });
        strict->advance(actions);
        oracle->advance(actions);
        const auto result = strict->dump();
        const auto other = oracle->dump();
        require(result == other && digest(result) == digest(other), "same egg use state and digest");
        require(strict->trace() == oracle->trace() && strict->events() == oracle->events() &&
                strict->changes() == oracle->changes() && strict->persistence() == oracle->persistence(),
                "same ordered egg use and dirty columns");
        return result;
    }
    static PlayerUse click(std::uint8_t slot = 36, bool survival = true, Direction face = Direction::up) {
        return {owner, slot, target, face, Direction::east, Direction::east, false, survival, 3, 0};
    }
    static PlayerUseItem direct(std::uint8_t slot = 36, bool survival = true) {
        return {owner, slot, {}, -90, 40, survival ? 4.5 : 5., survival, {}, true};
    }
    Entity birth(std::uint64_t id, EntityKind kind, Vec3 pos, std::optional<unsigned> hand = {}) const {
        const auto body = strict->appearance(level, {id});
        require(body && body == oracle->appearance(level, {id}) && body->kind == kind &&
                body->position == pos && body->velocity == Vec3{} && body->seeded, "same complete birth snapshot");
        const std::span events{strict->events()};
        for (std::size_t i = 0; i + 3 < events.size(); ++i) {
            const auto group = events.subspan(i, 4);
            if (group.front().a != id || !spawn_egg_appearance(group)) continue;
            const auto& e = group.back();
            require(e.pos == block_of(pos) && e.dimension == level && e.b == owner.hi && e.c == owner.lo &&
                    (hand ? e.kind == TraceKind::spawn_egg_child && e.a == *hand : spawn_egg_call(group)),
                    "one appearance and the correct adult or child receipt");
            return *body;
        }
        throw std::logic_error("missing egg appearance");
    }
    void refused(const WorldDump& state, ItemStack item, int slot = 36) const {
        require(state.players.at(0).slots.at(slot) == item &&
                of_kind(strict->events(), TraceKind::command_rejected).size() == 1 &&
                of_kind(strict->events(), TraceKind::entity_spawned).empty() &&
                of_kind(strict->events(), TraceKind::spawn_egg_sound).empty() &&
                of_kind(strict->events(), TraceKind::spawn_egg_child).empty() &&
                of_kind(strict->events(), TraceKind::spawner_reset).empty(), "no debit, body, feedback or retarget");
    }
};

constexpr std::array eggs{items::cow_spawn_egg, items::pig_spawn_egg, items::chicken_spawn_egg,
                          items::sheep_spawn_egg, items::endermite_spawn_egg};
constexpr std::array versions{"java-1.21.4", "java-1.21.8"};
constexpr Vec3 above{9.5, 65, 2.5};
constexpr Vec3 level_feet{9.5, 64, 2.5};
constexpr auto user = PlayerPresence{owner, feet};

CIRCUIT_TEST("spawn egg adult placement is ordered, uses the current hand and reopens with the same profile") {
    for (auto version : versions) {
        Yard w(version);
        auto start = w.step({SetGameRule{"doMobSpawning", 0}, place(target, blocks::stone())});
        for (auto& c : start.level(surface).chunks)
            c.biomes = ColumnBiomes::create(surface, {"minecraft:desert"}, {}).value();
        for (auto item : eggs) {
            const auto kind = spawn_egg_kind(item).value();
            w.open(start);
            const std::vector<CommandBody> use{user, SetPlayerSlot{owner, 45, {item, 2}}, w.click(45), w.click(45), w.click(45)};
            const auto result = w.step(use);
            require(result.players.at(0).slots[45].empty() && result.next_entity_id == 3 &&
                    of_kind(w.strict->events(), TraceKind::command_rejected).size() == 1,
                    "both overlapping uses succeed without spending a third egg");
            require(result.players.at(0).statistics.get(StatisticKind::used, items::info(item)->name) == 2,
                    "only successful placements count toward the held egg");
            const auto first = w.birth(1, kind, above);
            const auto second = w.birth(2, kind, above);
            if (kind == EntityKind::endermite) {
                require(first.endermite().yaw == first.endermite().head_yaw && !first.endermite().pitch &&
                        first.endermite().health == 8 && first.own_random != second.own_random,
                        "independent hostile streams and aligned heads");
            } else {
                const auto& a = first.animal();
                const bool warm = w.bundle.protocol == 772 && kind != EntityKind::sheep;
                require(a.activity.walking() && !a.activity.from_spawn_egg() &&
                        a.activity.yaw != second.animal().activity.yaw &&
                        !a.no_gravity && !a.timers.no_ai && !a.timers.age &&
                        a.variant == (warm ? AnimalVariant::warm : AnimalVariant::temperate) &&
                        (kind == EntityKind::chicken ? a.timers.egg_lay_time && *a.timers.egg_lay_time >= 6000 &&
                                                         *a.timers.egg_lay_time < 12000 : !a.timers.egg_lay_time),
                        "mobile adults use the release climate and independent rotation");
            }
            w.open(start);
            require(w.step(use) == result, "same stream after replay");
            const auto next = w.step({user});
            w.open(result);
            require(w.step({user}) == next, "reopened actors continue identically");
            w.open(start);
            const auto creative = w.step({user, PlayerMode{owner, 1}, SetPlayerSlot{owner, 36, {item, 1}}, w.click(36, false)});
            require(creative.players.at(0).slots[36] == ItemStack{item, 1}, "creative hand retained");
            w.birth(1, kind, above);
        }
    }
}

CIRCUIT_TEST("spawn egg faces and support surfaces differ from direct source targeting") {
    for (auto version : versions) {
        Yard w(version);
        const ItemStack egg{items::pig_spawn_egg, 1};
        const auto start = w.step({SetPlayerSlot{owner, 36, egg}});
        const auto placed = [&](BlockState support, Vec3 pos, Direction side = Direction::up) {
            w.open(start);
            const auto result = w.step({user, place(target, support), w.click(36, true, side)});
            require(result.players.at(0).slots[36].empty(), "block egg spent");
            w.birth(1, EntityKind::pig, pos);
        };
        placed(blocks::stone(), above);
        placed(blocks::stone(), {10.5, 64, 2.5}, Direction::east);
        placed(blocks::stone(), level_feet, Direction::down);
        placed(blocks::air(), level_feet);
        placed(registry_block("stone_slab"), {9.5, 64.5, 2.5});
        placed(registry_block("oak_fence"), {9.5, 65.5, 2.5});
        placed(registry_block("white_carpet"), {9.5, 64.0625, 2.5});
        for (auto source : {blocks::water_source(), lava_source()}) {
            w.open(start);
            const auto result = w.step({user, place(target, source), w.direct()});
            require(result.players.at(0).slots[36].empty() && state_at(result, target) == source,
                    "direct egg uses the fluid cell without changing the source");
            w.birth(1, EntityKind::pig, level_feet);
        }
        for (auto source : {blocks::water_flowing(1), blocks::stone(), blocks::air(), registry_block("powder_snow"),
                            registry_block("oak_slab", {{"type", "bottom"}, {"waterlogged", "true"}})}) {
            w.open(start);
            w.refused(w.step({user, place(target, source), w.direct()}), egg);
        }
    }
}

CIRCUIT_TEST("spawn egg parent interaction is species specific, copies appearance and leaves the parent alone") {
    for (auto version : versions) {
        Yard w(version);
        const auto start = w.strict->dump();
        for (auto item : eggs) {
            const auto kind = spawn_egg_kind(item).value();
            if (kind == EntityKind::endermite) continue;
            const auto species = animal_species(kind).value();
            SpawnAnimal parent{species, level_feet};
            parent.age = -1200;
            if (kind == EntityKind::sheep) parent.wool_color = 14;
            else if (w.bundle.protocol == 772) parent.variant = AnimalVariant::cold;
            if (kind == EntityKind::chicken) parent.egg_lay_time = 37;
            const auto wrong = kind == EntityKind::cow ? items::pig_spawn_egg : items::cow_spawn_egg;
            const PlayerUseAnimal use{owner, {1}, 1, true};
            w.open(start);
            const auto joined = w.step({user, parent, SetPlayerSlot{owner, 45, {item, 2}}});
            const auto expected = w.step({user});
            w.open(joined);
            const auto result = w.step({user, use});
            const auto baby = w.birth(2, kind, level_feet, 1);
            const auto& a = baby.animal();
            require(a.activity.origin == animal::BreedOrigin::born && a.timers.age == -24000 &&
                    !a.timers.in_love && !a.activity.yaw && !a.no_gravity && !a.timers.no_ai &&
                    a.variant == parent.variant && a.wool_color == parent.wool_color &&
                    (kind != EntityKind::chicken || (a.timers.egg_lay_time && *a.timers.egg_lay_time >= 6000)),
                    "newborn profile, coat or variant and fresh timer");
            require(result.players.at(0).slots[45] == ItemStack{item, 1} &&
                    result.overworld().entities.front() == expected.overworld().entities.front() &&
                    of_kind(w.strict->events(), TraceKind::spawn_egg_sound).empty(), "no parent change, reward or call");
            w.open(result);
            require(w.strict->entity(surface, {2})->animal().wool_color == parent.wool_color, "child recovered");
            w.open(joined);
            w.refused(w.step({user, SetPlayerSlot{owner, 45, {wrong, 1}}, use}), {wrong, 1}, 45);
            w.open(joined);
            const auto creative = w.step({user, PlayerMode{owner, 1}, use});
            w.birth(2, kind, level_feet, 1);
            require(creative.players.at(0).slots[45] == ItemStack{item, 2}, "creative offspring costs nothing");
            w.open(joined);
            const auto allowed = w.step({user, PlayerMode{owner, 2, true}, use});
            w.birth(2, kind, level_feet, 1);
            require(allowed.players.at(0).slots[45] == ItemStack{item, 1}, "parent interaction is available in adventure");
        }
    }
}

CIRCUIT_TEST("spawn egg retargets a real cage without replacing its clock or bypassing the operator rule") {
    for (auto version : versions) {
        Yard w(version);
        const auto raw = registry_block("spawner").raw();
        const PassiveSpawner profile{AnimalSpecies::pig, 1273, 256, 720, 5, 7, 12, 3};
        const auto start = w.step({SetBlock{target, raw, {}, true, profile}});
        const auto& before = start.overworld().block_entities.at(0).second;
        require(before.spawner && before.spawner->delay == 1272, "active cage");
        constexpr std::array all{items::cow_spawn_egg, items::pig_spawn_egg, items::chicken_spawn_egg,
            items::sheep_spawn_egg, items::endermite_spawn_egg, items::zombie_spawn_egg, items::drowned_spawn_egg,
            items::zombified_piglin_spawn_egg, items::skeleton_spawn_egg, items::stray_spawn_egg, items::bogged_spawn_egg,
            items::creeper_spawn_egg, items::cod_spawn_egg, items::salmon_spawn_egg, items::tropical_fish_spawn_egg,
            items::pufferfish_spawn_egg, items::spider_spawn_egg, items::cave_spider_spawn_egg,
            items::silverfish_spawn_egg, items::iron_golem_spawn_egg, items::slime_spawn_egg,
            items::magma_cube_spawn_egg, items::husk_spawn_egg, items::wither_skeleton_spawn_egg,
            items::enderman_spawn_egg, items::blaze_spawn_egg, items::ghast_spawn_egg,
            items::witch_spawn_egg, items::cat_spawn_egg, items::villager_spawn_egg,
            items::zombie_villager_spawn_egg, items::breeze_spawn_egg,
            items::horse_spawn_egg, items::camel_spawn_egg, items::allay_spawn_egg,
            items::hoglin_spawn_egg, items::piglin_spawn_egg, items::piglin_brute_spawn_egg,
            items::zoglin_spawn_egg, items::strider_spawn_egg,
            items::donkey_spawn_egg, items::mule_spawn_egg, items::skeleton_horse_spawn_egg,
            items::zombie_horse_spawn_egg, items::llama_spawn_egg, items::trader_llama_spawn_egg,
            items::happy_ghast_spawn_egg, items::pillager_spawn_egg, items::vindicator_spawn_egg,
            items::evoker_spawn_egg, items::ravager_spawn_egg, items::vex_spawn_egg,
            items::wither_spawn_egg, items::snow_golem_spawn_egg, items::shulker_spawn_egg, items::guardian_spawn_egg, items::elder_guardian_spawn_egg, items::phantom_spawn_egg,
            items::bat_spawn_egg, items::parrot_spawn_egg, items::wolf_spawn_egg,
            items::ocelot_spawn_egg, items::turtle_spawn_egg, items::squid_spawn_egg,
            items::glow_squid_spawn_egg, items::dolphin_spawn_egg, items::axolotl_spawn_egg,
            items::frog_spawn_egg, items::tadpole_spawn_egg, items::bee_spawn_egg,
            items::armadillo_spawn_egg, items::goat_spawn_egg, items::panda_spawn_egg,
            items::fox_spawn_egg, items::rabbit_spawn_egg, items::polar_bear_spawn_egg,
            items::mooshroom_spawn_egg, items::sniffer_spawn_egg, items::wandering_trader_spawn_egg, items::creaking_spawn_egg};
        // A stand and an illusioner are legal cage targets without eggs.
        static_assert(all.size() + 3 == spawner_kinds.size());
        require(!spawn_egg_kind(items::armor_stand) && !spawn_egg_kind(0), "no stand egg");
        for (auto item : all) {
            if (item == items::happy_ghast_spawn_egg && w.bundle.protocol == 769) continue;
            const auto kind = spawn_egg_kind(item).value();
            w.open(start);
            const auto result = w.step({user, SetPlayerSlot{owner, 45, {item, 3}}, w.click(45)});
            auto expected = profile;
            expected.delay -= 2;
            require(set_spawner_target(expected, kind), "egg selects a supported cage");
            const auto changes = of_kind(w.strict->events(), TraceKind::spawner_reset);
            require(result.players.at(0).slots[45] == ItemStack{item, 2} && changes.size() == 1 &&
                    changes.front().a == 1 && changes.front().b == 2 && changes.front().pos == target,
                    "even reselecting the same mob changes the hand and publishes the cage");
            const auto& after = result.overworld().block_entities.at(0).second;
            require(after.spawner == expected && after.order == before.order && result.overworld().entities.empty() &&
                    result.next_entity_id == 1 && of_kind(w.strict->events(), TraceKind::spawn_egg_sound).empty(),
                    "no replacement, direct spawn, animal sound or extra timer decrement");
            w.open(result);
            const auto next = w.step({user});
            --expected.delay;
            require(block_entity_at(next, target)->spawner == expected, "reopened cage continues from the saved delay");
        }
        w.open(start);
        const auto creative = w.step({user, PlayerMode{owner, 1}, SetPlayerSlot{owner, 36, {items::cow_spawn_egg, 1}},
                                      w.click(36, false)});
        require(creative.players.at(0).slots[36].count == 1 &&
                block_entity_at(creative, target)->spawner->species == AnimalSpecies::cow, "creative retarget");
        w.open(start);
        w.refused(w.step({user, PlayerMode{owner, 2, true}, SetPlayerSlot{owner, 45, {items::cow_spawn_egg, 1}},
                          w.click(45)}), {items::cow_spawn_egg, 1}, 45);
        w.open(start);
        const auto command = w.step({user, SetBlock{target, raw, {}, true, PassiveSpawner{AnimalSpecies::chicken}}});
        require(block_entity_at(command, target)->spawner->species ==
                (w.bundle.protocol == 769 ? AnimalSpecies::pig : AnimalSpecies::chicken),
                "the older same-state operator command remains unavailable");
    }
}

CIRCUIT_TEST("spawn egg checks identity capacity, held slot, cooling, level and unsupported components before debit") {
    for (auto version : versions) {
        Yard w(version);
        const ItemStack egg{items::chicken_spawn_egg, 2};
        const auto start = w.step({place(target, blocks::stone()), SetPlayerSlot{owner, 36, egg}});
        auto blocked = start;
        blocked.next_entity_id = UINT64_MAX;
        w.open(blocked);
        w.refused(w.step({user, w.click()}), egg);
        w.open(start);
        auto cooling = w.click();
        cooling.cooling = true;
        cooling.wear_stream = 6;
        w.refused(w.step({user, cooling}), egg);
        w.open(start);
        w.refused(w.step({user, w.click(36, false)}), egg);
        w.open(start);
        w.refused(w.step({user, SetPlayerSlot{owner, 37, egg}, w.click(37)}), egg, 37);
        w.open(start);
        const ItemStack unsupported{egg.item, 1, 0,
            ComponentPatch::make(w.bundle.protocol, {{5, {std::byte{8}}}}, {}, {})};
        w.refused(w.step({user, SetPlayerSlot{owner, 36, unsupported}, w.click()}), unsupported);
        w.open(start);
        auto no_reach = w.click();
        no_reach.reach = 1;
        w.refused(w.step({user, no_reach}), egg);
        for (auto level : {DimensionId::the_nether, DimensionId::the_end}) {
            Yard other(version, level);
            other.refused(other.step({place(target, blocks::stone()), SetPlayerSlot{owner, 36, egg}, no_reach}), egg);
            const auto after = other.step({SetPlayerSlot{owner, 36, {items::endermite_spawn_egg, 1}}, w.click()});
            other.birth(1, EntityKind::endermite, above);
            require(after.overworld().entities.empty() && after.players.at(0).slots[36].empty(), "hostile in its own level");
            other.open(after);
            require(other.strict->entity(level, {1}).has_value(), "hostile recovery");
        }
        Yard legacy(version, surface, player_rules);
        legacy.refused(legacy.step({place(target, blocks::stone()), SetPlayerSlot{owner, 36, egg}, w.click()}), egg);
    }
}

CIRCUIT_TEST("spawn egg parents in the Nether and the End use the local climate and stay in their own level") {
    for (auto version : versions) {
        for (auto level : {DimensionId::the_nether, DimensionId::the_end}) {
            Yard w(version, level);
            const auto start = w.step({place(target, blocks::stone())});
            for (auto item : eggs) {
                const auto kind = spawn_egg_kind(item).value();
                if (kind == EntityKind::endermite) continue;
                w.open(start);
                const auto first = w.step({user, SetPlayerSlot{owner, 36, {item, 2}}, w.click()});
                const auto adult = w.birth(1, kind, above);
                const auto& parent = adult.animal();
                const auto local = level == DimensionId::the_nether ? AnimalVariant::warm : AnimalVariant::cold;
                const bool varies = w.bundle.protocol == 772 && kind != EntityKind::sheep;
                require(parent.activity.from_spawn_egg() && parent.activity.walking() &&
                        parent.variant == (varies ? local : AnimalVariant::temperate) &&
                        first.players.at(0).slots[36] == ItemStack{item, 1} && first.overworld().entities.empty(),
                        "adult origin, hand and local release variant");
                w.open(first);
                const auto second = w.step({user, PlayerUseAnimal{owner, {1}, 0, true}});
                const auto baby = w.birth(2, kind, adult.position, 0);
                const auto& child = baby.animal();
                require(child.activity.origin == animal::BreedOrigin::born && child.timers.age == -24000 &&
                        child.variant == parent.variant && child.wool_color == parent.wool_color &&
                        second.players.at(0).slots[36].empty() && second.overworld().entities.empty() &&
                        second.level(level).entities.size() == 2, "offspring stays with its parent");
                const auto next = w.step({user});
                w.open(second);
                require(w.step({user}) == next, "cold reentry preserves the next turn of both animals");
            }
        }
    }
}

CIRCUIT_TEST("animal names on spawn eggs transfer only the display to adults and matching offspring") {
    for (auto version : versions) {
        Yard yard(version);
        const auto start = yard.step({place(target, blocks::stone())});
        for (auto item : eggs) {
            yard.open(start);
            const auto kind = spawn_egg_kind(item).value();
            const auto egg = named(item, 2, "Roxy", 0, yard.bundle.protocol);
            auto hand = egg;
            hand.components = ComponentPatch::make(yard.bundle.protocol,
                {{0, {std::byte{10}, std::byte{0}}}, egg.components.added().front()}, {}, {});
            const auto world = yard.step({user, SetPlayerSlot{owner, 36, hand}, yard.click()});
            const auto parent = yard.birth(1, kind, above);
            require(parent.animal_display() == AnimalName{egg.components, false, false} &&
                    world.players.at(0).slots[36].components == hand.components &&
                    world.players.at(0).slots[36].count == 1, "inert custom data stays with the remaining egg");
            if (kind == EntityKind::endermite) continue;
            const auto second = named(item, 1, "Calf", 0, yard.bundle.protocol);
            const auto family = yard.step({user, SetPlayerSlot{owner, 45, second}, PlayerUseAnimal{owner, {1}, 1, true}});
            const auto baby = yard.birth(2, kind, parent.position, 1);
            require(baby.animal_display() == AnimalName{second.components, false, false} &&
                    yard.strict->entity(surface, {1})->animal_name() == egg.components &&
                    family.players.at(0).slots[45].empty(), "a different egg names only its new child");
            yard.open(family);
            const auto plain = yard.step({user, SetPlayerSlot{owner, 45, {item, 1}}, PlayerUseAnimal{owner, {1}, 1, true}});
            require(plain.next_entity_id == 4 && !yard.strict->entity(surface, {3})->animal_display().present(),
                    "a plain egg does not inherit the parent name");
        }
    }
}

CIRCUIT_TEST("animal names on tags use the inspected hand, retain visibility and debit even on repeated text") {
    for (auto version : versions) {
        Yard yard(version);
        const auto home = yard.step({place(target, blocks::stone())});
        for (auto item : eggs) {
            yard.open(home);
            auto start = yard.step({user, SetPlayerSlot{owner, 36, {item, 1}}, yard.click()});
            auto& animal = start.level(surface).entities.front();
            require(animal.set_animal_name({}, true), "an initially visible name slot");
            const auto tags = named(items::name_tag, 2, "Roxy", 0, yard.bundle.protocol);
            const PlayerUseAnimal use{owner, {1}, 1, true};
            yard.open(start);
            const auto renamed = yard.step({user, SetPlayerSlot{owner, 45, tags}, use, use});
            const AnimalName expected{tags.components, true, true};
            require(yard.strict->entity(surface, {1})->animal_display() == expected &&
                    renamed.players.at(0).slots[45].empty() &&
                    of_kind(yard.strict->events(), TraceKind::command_rejected).empty(), "two successful uses in one tick");
            yard.open(start);
            const auto creative = yard.step({user, PlayerMode{owner, 1}, SetPlayerSlot{owner, 45, tags}, use});
            require(creative.players.at(0).slots[45] == tags &&
                    yard.strict->entity(surface, {1})->animal_display() == expected, "a creative tag stays in the hand");
            yard.open(start);
            const auto adventure = yard.step({user, PlayerMode{owner, 2, true}, SetPlayerSlot{owner, 45, tags}, use});
            require(adventure.players.at(0).slots[45].count == 1 &&
                    yard.strict->entity(surface, {1})->animal_display() == expected, "adventure allows naming");
            yard.open(start);
            const auto wrong = named(items::name_tag, 1, "wrong", 0, yard.bundle.protocol == 769 ? 772 : 769);
            yard.refused(yard.step({user, SetPlayerSlot{owner, 45, wrong}}), {}, 45);
            for (auto bad : {ItemStack{items::name_tag, 1}, named(items::stone, 1, "Roxy", 0, yard.bundle.protocol)}) {
                yard.open(start);
                yard.refused(yard.step({user, SetPlayerSlot{owner, 45, bad}, use}), bad, 45);
                require(yard.strict->entity(surface, {1})->animal_name().empty(), "a refused tag cannot rename");
            }
            yard.open(start);
            yard.refused(yard.step({user, SetPlayerSlot{owner, 45, tags},
                                    PlayerUseAnimal{owner, {1}, 1, false}}), tags, 45);
        }
    }
}

ItemStack configured_egg(int protocol) {
    namespace wire = circuit::protocol;
    auto item = named(items::cow_spawn_egg, 3, "From item", 0, protocol);
    auto tag = wire::nbt::Tag::compound();
    tag.set("Age", wire::nbt::Tag::int_(-100));
    tag.set("id", wire::nbt::Tag::string("minecraft:pig"));
    wire::Writer out;
    wire::nbt::write_network(out, tag);
    const auto id = EggData::component(protocol).value();
    item.components = ComponentPatch::make(protocol, {item.components.added().front(), {id, out.take()}}, {}, {});
    return item;
}

std::shared_ptr<GameData> profile_for(const ItemStack& egg, EggData profile) {
    auto data = std::make_shared<GameData>();
    data->egg_data_of = [profile, egg](const ComponentPatch& patch) -> std::optional<EggData> {
        if (patch != egg.components) return {};
        return profile;
    };
    return data;
}

CIRCUIT_TEST("spawn egg entity data selects the real parent and spawner but applies fields only on placement") {
    for (auto version : versions) {
        Yard w(version);
        const auto egg = configured_egg(w.bundle.protocol);
        const auto item_name = named(egg.item, 1, "From item", 0, w.bundle.protocol).components;
        EggData profile;
        profile.kind = EntityKind::pig;
        profile.no_ai = profile.no_gravity = profile.persistent = profile.visible = true;
        profile.age = -100;
        profile.name = named(egg.item, 1, "From data", 0, w.bundle.protocol).components;
        const auto data = profile_for(egg, profile);
        const PassiveSpawner initial{AnimalSpecies::chicken, 231, 256, 720, 5, 7, 12, 3};
        const auto start = w.step({SetPlayerSlot{owner, 45, egg}, SetGameRule{"doMobSpawning", 0},
            SpawnAnimal{AnimalSpecies::cow, level_feet}, SpawnAnimal{AnimalSpecies::pig, {8.5, 64, 4.5}},
            SetBlock{target, registry_block("spawner").raw(), {}, true, initial}});
        w.open(start, data);
        w.refused(w.step({user, PlayerUseAnimal{owner, {1}, 1, true}}), egg, 45);
        w.step({user, PlayerUseAnimal{owner, {2}, 1, true}});
        const auto child = w.birth(3, EntityKind::pig, {8.5, 64, 4.5}, 1);
        require(child.animal_name() == item_name && !child.animal_name_visible() &&
                !child.animal().timers.no_ai && !child.animal().no_gravity && child.animal().timers.age == -24000,
                "a matching parent uses the item's own label and an ordinary newborn profile");
        const auto reset = w.step({user, w.click(45)});
        auto expected = initial;
        expected.species = AnimalSpecies::pig;
        expected.delay -= 4;
        require(reset.overworld().block_entities.at(0).second.spawner == expected &&
                reset.players.at(0).slots[45].count == 1, "only the configured species changes on the cage");
        const auto placed = w.step({user, place(target, blocks::stone()), w.click(45)});
        const auto pig = w.birth(4, EntityKind::pig, above);
        require(placed.players.at(0).slots[45].empty() && pig.animal_name() == profile.name &&
                pig.animal_name_visible() && pig.animal().timers.age == -100 && pig.animal().timers.no_ai &&
                pig.animal().no_gravity && pig.animal_traits().persistent, "the last egg applies all supplied fields");
    }
}

CIRCUIT_TEST("spawn egg entity data keeps independent movement flags and rejects unusable profiles before charging") {
    for (auto version : versions) {
        Yard w(version);
        const auto egg = configured_egg(w.bundle.protocol);
        const auto start = w.step({SetGameRule{"doMobSpawning", 0}, place(target, blocks::stone()),
                                   SetPlayerSlot{owner, 36, egg}});
        const auto refuse = [&](std::shared_ptr<const GameData> data) {
            w.open(start, std::move(data));
            const auto result = w.step({user, w.click()});
            w.refused(result, egg);
            require(result.next_entity_id == start.next_entity_id, "failed override reserves no id");
        };
        refuse({});
        refuse(std::make_shared<GameData>());
        EggData bad;
        bad.kind = EntityKind::item;
        refuse(profile_for(egg, bad));
        bad.kind = EntityKind::pig;
        bad.color = 12;
        refuse(profile_for(egg, bad));
        for (bool no_ai : {false, true}) for (bool no_gravity : {false, true}) {
            EggData value;
            value.kind = EntityKind::pig;
            value.age = -100;
            value.no_ai = no_ai;
            value.no_gravity = no_gravity;
            if (w.bundle.protocol == 772) value.variant = AnimalVariant::cold;
            const auto data = profile_for(egg, value);
            w.open(start, data);
            const auto first = w.step({user, w.click()});
            const auto pig = w.birth(1, EntityKind::pig, above);
            const auto traits = pig.animal_traits();
            require(pig.animal().timers.age == -100 && pig.animal().timers.no_ai == no_ai &&
                    pig.animal().no_gravity == no_gravity && !traits.persistent &&
                    traits.held_motion == (no_ai && !no_gravity) && traits.floating == (!no_ai && no_gravity) &&
                    pig.animal().variant == value.variant.value_or(AnimalVariant::temperate) &&
                    first.players.at(0).slots[36].count == 2, "profile, flags and hand after placing an egg");
            const auto continuous = w.step({user});
            w.open(first, data);
            require(w.step({user}) == continuous, "a restored profile takes the same first movement step");
        }
    }
}

CIRCUIT_TEST("spawn egg entity data keeps endermite persistence separate from the label and obeys peaceful mode") {
    namespace wire = circuit::protocol;
    for (auto version : versions) {
        Yard w(version);
        EggData profile;
        profile.kind = EntityKind::endermite;
        profile.persistent = profile.no_ai = profile.no_gravity = true;
        profile.lifetime = EndermitePayload::expires - 1;
        auto source = wire::nbt::Tag::compound();
        source.set("Lifetime", wire::nbt::Tag::int_(profile.lifetime));
        source.set("NoAI", wire::nbt::Tag::boolean(true));
        source.set("NoGravity", wire::nbt::Tag::boolean(true));
        source.set("PersistenceRequired", wire::nbt::Tag::boolean(true));
        source.set("id", wire::nbt::Tag::string("minecraft:endermite"));
        wire::Writer bytes;
        wire::nbt::write_network(bytes, source);
        const auto type = EggData::component(w.bundle.protocol).value();
        const ItemStack egg{items::cow_spawn_egg, 2, 0, ComponentPatch::make(
            w.bundle.protocol, {{type, bytes.take()}}, {}, {})};
        const auto base = w.step({SetGameRule{"doMobSpawning", 0}, place(target, blocks::stone()),
                                  SetPlayerSlot{owner, 36, egg}});
        const auto data = profile_for(egg, profile);
        w.open(base, data);
        const auto saved = w.step({user, w.click()});
        const auto first = w.birth(1, EntityKind::endermite, above);
        const auto traits = first.endermite_traits();
        require(!first.animal_display().present() && traits.no_ai && traits.no_gravity && traits.persistent &&
                first.endermite().saved_lifetime() == profile.lifetime && saved.players.at(0).slots[36].count == 1,
                "an unnamed mite can still be persistent");
        w.open(saved, data);
        for (int i = 0; i < 3; ++i) w.step({user});
        const auto later = w.strict->entity(surface, {1}).value();
        require(later.position == above && later.endermite().saved_lifetime() == profile.lifetime,
                "an independent persistence flag preserves lifetime on reload");
        w.step({user, SetDifficulty{0}});
        w.step({user});
        require(!w.strict->entity(surface, {1}), "peaceful removes a persistent mite");
    }
}

CIRCUIT_TEST("a configured spawner egg replaces the target in either direction without applying creature NBT") {
    for (auto version : versions) {
        Yard yard(version);
        const auto egg = configured_egg(yard.bundle.protocol);
        EggData data;
        data.kind = EntityKind::creeper;
        data.no_ai = data.persistent = data.visible = true;
        data.creature.invulnerable = data.creature.glowing = true;
        PassiveSpawner clock{AnimalSpecies::pig, 1273, 256, 720, 5, 7, 12, 3};
        require(set_spawner_target(clock, EntityKind::cod), "fish choice");
        const auto start = yard.step({SetBlock{target, registry_block("spawner").raw(), {}, true, clock}});
        require(block_entity_at(start, target)->spawner->delay == 1272, "initial delay advanced once");
        yard.open(start, profile_for(egg, data));
        const auto changed = yard.step({user, SetPlayerSlot{owner, 36, egg}, yard.click()});
        clock.delay -= 2;
        require(set_spawner_target(clock, data.kind) && block_entity_at(changed, target)->spawner == clock &&
                changed.players.front().slots[36].count == 2 && changed.overworld().entities.empty(),
                "the replacement id wins over the egg id without copying any other field");
        yard.open(changed);
        const auto restored = yard.step({user, PlayerMode{owner, 1}, SetPlayerSlot{owner, 36, {items::pig_spawn_egg, 2}},
                                         yard.click(36, false)});
        --clock.delay;
        require(set_spawner_target(clock, EntityKind::pig) && block_entity_at(restored, target)->spawner == clock &&
                !clock.extended() && restored.players.front().slots[36].count == 2, "back to passive in creative");
    }
}

CIRCUIT_TEST("hostile spawn eggs place named actors with rolled profiles and repeatable motion in both engines") {
    constexpr std::array extended{items::zombie_spawn_egg, items::drowned_spawn_egg, items::zombified_piglin_spawn_egg,
        items::skeleton_spawn_egg, items::stray_spawn_egg, items::bogged_spawn_egg, items::creeper_spawn_egg,
        items::cod_spawn_egg, items::salmon_spawn_egg, items::tropical_fish_spawn_egg, items::pufferfish_spawn_egg,
        items::spider_spawn_egg, items::cave_spider_spawn_egg,
        items::silverfish_spawn_egg, items::iron_golem_spawn_egg};
    for (auto version : versions) {
        Yard yard(version);
        const auto start = yard.step({place(target, blocks::stone())});
        std::vector<CommandBody> commands{user};
        for (auto item : extended) {
            commands.emplace_back(SetPlayerSlot{owner, 45, named(item, 1, "Azure", 0, yard.bundle.protocol)});
            commands.emplace_back(yard.click(45));
        }
        const auto placed = yard.step(commands);
        require(placed.players.front().slots[45].empty() && placed.next_entity_id == extended.size() + 1 &&
                of_kind(yard.strict->events(), TraceKind::command_rejected).empty(), "each named egg debited once");
        for (std::size_t i = 0; i < extended.size(); ++i) {
            const auto kind = spawn_egg_kind(extended[i]).value();
            const auto actor = yard.birth(i + 1, kind, above);
            const auto name = named(extended[i], 1, "Azure", 0, yard.bundle.protocol).components;
            require(actor.animal_display() == AnimalName{name, false, false}, "egg names do not force persistence");
            if (actor.undead_family()) {
                const auto& z = actor.undead();
                require(z.loadout.present() && !z.persistent && !z.no_ai && z.yaw == z.head_yaw,
                        "prepared hostile with independent attributes");
                if (actor.skeleton_family())
                    require(z.loadout.get().equipment[0].item == items::bow, "prepared archer");
                if (kind == EntityKind::zombified_piglin)
                    require(z.loadout.get().equipment[0].item == items::golden_sword, "prepared piglin");
            } else if (actor.fish_family()) {
                require(actor.fish().follow_bonus && !actor.fish().from_bucket && !actor.fish().persistent &&
                        actor.fish().valid(fish_species(kind)), "prepared variant without bucket protection");
            } else if (actor.uses_mob_payload()) {
                const auto& b = actor.mob();
                require(b.follow_bonus && !b.persistent && !b.player_created && !b.no_ai &&
                        b.health == (kind == EntityKind::iron_golem ? 100.f : 8.f),
                        "an unmodified egg never grants player-built protection");
            } else if (actor.spider_family()) {
                const auto& spider = actor.spider();
                require(spider.follow_bonus && !spider.persistent && !spider.climbing &&
                        spider.health == (kind == EntityKind::spider ? 16.f : 12.f),
                        "named spiders have a fresh profile but no persistence override");
            } else {
                require(kind == EntityKind::creeper && actor.creeper().follow_bonus && !actor.creeper().persistent,
                        "ordinary creeper starts uncharged");
            }
        }
        const auto next = yard.step({user});
        yard.open(placed);
        require(yard.step({user}) == next, "hot restoration keeps all preparation rolls");
        yard.open(start);
        require(yard.step(commands) == placed, "same hand sequence repeats the complete cohort");
    }
}

CIRCUIT_TEST("hostile spawn eggs separate surface overrides from direct infant interactions and name tags") {
    for (auto version : versions) {
        Yard yard(version);
        const auto start = yard.step({place(target, blocks::water_source())});
        const auto egg = configured_egg(yard.bundle.protocol);
        const auto item_name = named(egg.item, 1, "From item", 0, yard.bundle.protocol).components;
        const auto label = named(items::name_tag, 1, "Kelp", 0, yard.bundle.protocol);
        for (auto kind : {EntityKind::zombie, EntityKind::drowned, EntityKind::zombified_piglin}) {
            EggData data;
            data.kind = kind;
            data.no_ai = data.no_gravity = data.visible = true;
            data.creature.baby = true;
            data.creature.health = 1.75f;
            data.creature.invulnerable = data.creature.glowing = data.creature.silent = true;
            auto game = profile_for(egg, data);
            yard.open(start, game);
            const auto born = yard.step({user, SetPlayerSlot{owner, 36, egg}, yard.direct()});
            const auto parent = yard.birth(1, kind, level_feet);
            require(parent.zombie().baby && parent.zombie().no_ai && parent.zombie().no_gravity &&
                    parent.zombie().health == 1.75f && parent.zombie().invulnerable && parent.zombie().glowing &&
                    parent.zombie().silent && !parent.zombie().persistent && state_at(born, target) == blocks::water_source(),
                    "the replacement id and embedded attributes apply on a source");
            const PlayerUseAnimal use{owner, {1}, 0, true};
            const auto pair = yard.step({user, use});
            const auto child = yard.birth(2, kind, parent.position, 0);
            const auto& infant = child.zombie();
            require(infant.baby && !infant.no_ai && !infant.no_gravity && infant.health == 20 &&
                    !infant.has_extra_flags() && !infant.loadout.present() && infant.yaw == 0 &&
                    child.animal_display() == AnimalName{item_name, false, false} &&
                    pair.players.front().slots[36].count == 1, "unprepared infant, item name and no placement flags");
            yard.open(born, game);
            const auto renamed = yard.step({user, SetPlayerSlot{owner, 36, label}, use});
            const auto& adult = renamed.level(surface).entities.front();
            require(renamed.players.front().slots[36].empty() && adult.undead().persistent &&
                    adult.animal_display() == AnimalName{label.components, true, false},
                    "an applied tag is persistent and retains the existing name visibility");
            yard.open(born, game);
            const ItemStack other{items::stray_spawn_egg, 1};
            yard.refused(yard.step({user, SetPlayerSlot{owner, 36, other}, use}), other);
            data.creature.puff = 2;
            yard.open(start, profile_for(egg, data));
            yard.refused(yard.step({user, SetPlayerSlot{owner, 36, egg}, yard.direct()}), egg);
        }
    }
}

CIRCUIT_TEST("hostile spawn eggs use current creative permission for direct hits and earlier arrows") {
    for (auto version : versions) {
        Yard yard(version);
        const auto start = yard.strict->dump();
        for (auto kind : {EntityKind::zombie, EntityKind::skeleton, EntityKind::creeper, EntityKind::cod}) {
            for (bool arrow : {false, true}) for (bool creative : {false, true}) {
                auto setup = start;
                auto& list = setup.level(surface).entities;
                auto& target_body = list.emplace_back(kind);
                target_body.assign_spawn_id({setup.next_entity_id++});
                target_body.uuid = {52, target_body.id.value};
                target_body.position = level_feet;
                const auto protect = [](auto& profile) {
                    profile.no_ai = profile.no_gravity = profile.silent = profile.invulnerable = true;
                };
                if (kind == EntityKind::cod) protect(target_body.fish());
                else if (kind == EntityKind::creeper) protect(target_body.creeper());
                else protect(target_body.undead());
                if (arrow) {
                    auto& shot = list.emplace_back(EntityKind::arrow);
                    shot.assign_spawn_id({setup.next_entity_id++});
                    shot.uuid = {52, shot.id.value};
                    shot.position = {8., 64.125, 2.5};
                    shot.velocity = {1.75, 0, 0};
                    // A mode change after release leaves the pickup policy unchanged.
                    shot.arrow().shot = PlayerArrow{owner, !creative, false};
                }
                yard.open(setup);
                std::vector<CommandBody> action{user, PlayerMode{owner, static_cast<std::uint8_t>(creative)}};
                if (!arrow) action.emplace_back(PlayerAttackAnimal{owner, {1}, 30});
                yard.step(std::move(action));
                const auto after = yard.strict->entity(surface, {1}).value();
                const auto health = kind == EntityKind::cod ? after.fish().health :
                    kind == EntityKind::creeper ? after.creeper().health : after.undead().health;
                const auto full = kind == EntityKind::cod ? 3.f : 20.f;
                const auto expected = kind == EntityKind::zombie ? (arrow ? 16.064f : 19.06f)
                    : std::max(0.f, full - (arrow ? 4.f : 1.f));
                require(health == (creative ? expected : full), "creative permission belongs to the live player");
            }
        }
    }
}

CIRCUIT_TEST("hostile spawn eggs retain names and silence but drop the glowing flag on replacement") {
    for (auto version : versions) {
        Yard yard(version);
        const auto start = yard.strict->dump();
        const auto name = named(items::name_tag, 1, "Dusk", 0, yard.bundle.protocol).components;
        for (bool wet : {true, false}) for (bool silent : {false, true}) {
            auto setup = start;
            auto& original = setup.level(surface).entities.emplace_back(wet ? EntityKind::zombie : EntityKind::skeleton);
            original.assign_spawn_id({setup.next_entity_id++});
            original.uuid = {52, original.id.value};
            original.position = level_feet;
            require(original.set_animal_name(name, true), "eligible old name");
            auto& profile = original.undead();
            profile.silent = silent;
            profile.invulnerable = profile.glowing = profile.no_gravity = profile.left_handed = profile.persistent = true;
            if (wet) {
                original.zombie().conversion_time = 0;
                original.zombie().in_water_time = 602;
            } else {
                original.skeleton().conversion_time = 0;
                original.skeleton().in_snow_time = 140;
            }
            yard.open(setup);
            const auto result = yard.step({user});
            const auto fresh = yard.strict->appearance(surface, {2}).value();
            const auto& next = fresh.undead();
            require(!yard.strict->entity(surface, {1}) && fresh.uuid != original.uuid &&
                    fresh.kind == (wet ? EntityKind::drowned : EntityKind::stray) &&
                    fresh.animal_name() == name && fresh.animal_name_visible() &&
                    next.silent == silent && next.invulnerable && !next.glowing && next.no_gravity &&
                    next.left_handed && next.persistent, "independent identity with only the measured flags copied");
            yard.open(result);
            require(yard.strict->entity(surface, {2})->animal_name() == name, "the new owner of the name recovers");
        }
    }
}
} // namespace
