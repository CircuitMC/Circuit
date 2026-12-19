// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/animal_contact.hpp>
#include <circuit/gameplay/items.hpp>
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
    void open(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 41, {}, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, {}, &state);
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
            const auto first = w.birth(1, kind, above);
            const auto second = w.birth(2, kind, above);
            if (kind == EntityKind::endermite) {
                require(first.endermite().yaw == first.endermite().head_yaw && !first.endermite().pitch &&
                        first.endermite().health == 8 && first.own_random != second.own_random,
                        "independent hostile streams and aligned heads");
            } else {
                const auto& a = first.animal();
                const bool warm = w.bundle.protocol == 772 && kind != EntityKind::sheep;
                require(a.activity.walking() && a.activity.yaw != second.animal().activity.yaw &&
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
        for (auto item : eggs) {
            const auto kind = spawn_egg_kind(item).value();
            w.open(start);
            const auto result = w.step({user, SetPlayerSlot{owner, 45, {item, 3}}, w.click(45)});
            auto expected = profile;
            expected.delay -= 2;
            if (kind == EntityKind::endermite) {
                w.refused(result, {item, 3}, 45);
            } else {
                expected.species = animal_species(kind).value();
                const auto changes = of_kind(w.strict->events(), TraceKind::spawner_reset);
                require(result.players.at(0).slots[45] == ItemStack{item, 2} && changes.size() == 1 &&
                        changes.front().a == 1 && changes.front().b == 2 && changes.front().pos == target,
                        "even reselecting the same animal changes the hand and publishes the cage");
            }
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
        const auto name = named(egg.item, 1, "Chick", 0, w.bundle.protocol);
        w.refused(w.step({user, SetPlayerSlot{owner, 36, name}, w.click()}), name);
        w.open(start);
        auto no_reach = w.click();
        no_reach.reach = 1;
        w.refused(w.step({user, no_reach}), egg);
        for (auto level : {DimensionId::the_nether, DimensionId::the_end}) {
            Yard other(version, level);
            other.refused(other.step({place(target, blocks::stone()), SetPlayerSlot{owner, 36, egg}, w.click()}), egg);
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
} // namespace
