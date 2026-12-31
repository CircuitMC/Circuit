// SPDX-License-Identifier: AGPL-3.0-only
// Wounds that a command names, close to a hit of a player.
#include "species_scene.hpp"
#include "../../src/gameplay/animal_environment.hpp"
#include <circuit/contracts/world_operation.hpp>
#include <map>
#include <set>

namespace {
using namespace circuit::test;
using namespace circuit::test::species;

constexpr PlayerKey second{17, 21};

float health(const Entity& e) {
    return e.undead_family() ? e.undead().health : e.fish_family() ? e.fish().health :
           e.kind == EntityKind::endermite ? e.endermite().health :
           e.has_ground_body() ? e.hostile_mob().health : e.animal_health();
}

CommandBody harm(const Entity& e, float amount, std::string_view type, std::optional<PlayerKey> by) {
    StoredPlacement action{{1, 64, 1}, {1, 64, 1}, 0, false, {}, {}};
    action.return_only = true;
    DamageAction what{{e.id, e.uuid.high, e.uuid.low, level}, amount, std::format("minecraft:{}", type)};
    if (by) what.direct = what.cause = BoundActor{{}, by->hi, by->lo, level};
    action.operation = std::move(what);
    return action;
}

struct Trial {
    std::string_view type;
    std::optional<PlayerKey> by;
    int delay;
    bool hit; // by the visitor, first
    EntityId id{};
};

// Both official servers renew the player, the last attacker and both times
// (tools/probe creatures/damage_by_player). The checks after every tick see
// that the state can be saved; an exception ends the case.
CIRCUIT_TEST("a wound in a player's name renews what a creature remembers of a hit") {
    std::vector<Trial> plan;
    for (const int delay : {0, 1, 11}) {
        for (const auto type : {"mob_attack", "player_attack", "magic", "wither", "lava", "on_fire", "fall", "generic", "explosion", "arrow"})
            for (const bool named : {true, false})
                plan.push_back({type, named ? std::optional(visitor) : std::nullopt, delay, true});
        plan.push_back({"mob_attack", second, delay, true});
        plan.push_back({"mob_attack", visitor, delay, false});
    }
    std::size_t renewed{}, kinds{};
    std::set<std::string> unopened;
    for (const auto game : games) for (const bool still : {true, false}) for (int raw = 0; raw < 256; ++raw) {
        const auto kind = static_cast<EntityKind>(raw);
        if (!entity_descriptor(kind) || !circuit::gameplay::animal::woundable(Entity{kind})) continue;
        Scene scene(game);
        scene.with_player();
        auto state = scene.step({PlayerPresence{second, feet}, PlayerMode{second, 0}, SetGameRule{"maxEntityCramming", 0}});
        auto trials = plan;
        for (auto& trial : trials) trial.id = put(state, kind, {feet.x, feet.y, feet.z + 1.5}, 97 + state.next_entity_id, still).id;
        const auto name = entity_descriptor(kind)->wire_type;
        circuit::test::fault_subject(std::string(name));
        try {
            scene.open(state);
        } catch (const std::invalid_argument&) {
            unopened.insert(std::format("{} {}{}", game, name, still ? "" : " awake"));
            continue;
        }
        ++kinds;
        state = scene.step();
        for (int tick = 0; tick < 13; ++tick) {
            std::vector<CommandBody> input;
            std::map<EntityId, float> before;
            if (!tick)
                for (const auto& trial : trials)
                    if (trial.hit) input.emplace_back(PlayerAttackAnimal{visitor, trial.id, 30});
            for (const auto& trial : trials)
                if (const auto* e = entity_in(state, trial.id); e && trial.delay == tick) {
                    before[trial.id] = health(*e);
                    input.push_back(harm(*e, 5.f, trial.type, trial.by));
                }
            state = scene.step(std::move(input));
            for (const auto& trial : trials) {
                const auto* e = entity_in(state, trial.id);
                // One that moves can kill or lose the player; it only must not stop the engine.
                if (!still || !e || !trial.by || trial.delay != tick || !health(*e) || health(*e) >= before[trial.id] - 1.5f) continue;
                const auto known = e->animal_attacker();
                require(known.owner == *trial.by && known.player && known.mob && known.remaining(e->tick_count) >= 99 &&
                        known.player_stamp == known.mob_stamp,
                        std::format("{} {} {} ticks after a hit: {} left", name, trial.type, trial.delay, known.remaining(e->tick_count)));
                ++renewed;
            }
        }
    }
    circuit::test::fault_subject("");
    require(kinds > 300 && renewed > 5000, std::format("{} kinds, {} wounds", kinds, renewed));
    // The older version has no happy ghast; an awake farm animal needs a
    // record of its steps, which this scene does not build.
    std::set<std::string> absent{"java-1.21.4 minecraft:happy_ghast", "java-1.21.4 minecraft:happy_ghast awake"};
    for (const auto game : games) for (const auto kind : {"cow", "sheep", "pig", "chicken"})
        absent.insert(std::format("{} minecraft:{} awake", game, kind));
    require(unopened == absent, std::format("{} kinds took no part", unopened.size()));
}
} // namespace
