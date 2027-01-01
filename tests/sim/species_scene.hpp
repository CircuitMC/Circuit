// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/effects.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <format>

// A quiet night in an empty level, where creatures hang without gravity at
// chosen places, run by the oracle and by the engine under test together.
namespace circuit::test::species {
namespace rt = circuit::runtime;
namespace disk = circuit::storage;

inline constexpr PlayerKey visitor{17, 20};
inline constexpr Vec3 feet{56.5, 64., 8.5};
inline constexpr auto level = DimensionId::overworld;
inline constexpr std::array games{"java-1.21.4", "java-1.21.8"};

struct Scene {
    const VersionBundle& bundle;
    rt::EngineOptions options;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;

    explicit Scene(std::string_view game, std::uint8_t radius = 1, rt::EngineOptions with = {})
        : bundle(**BundleRegistry::select_for_replay(game, portal_rules)), options(std::move(with)) {
        WorldDump seed;
        seed.entity_namespace = circuit::entity::Uuid{161, 83};
        seed.next_entity_id = 1;
        open(seed);
        step({ticket(11, {3, 0}, radius), SetDayTime{18000}, SetGameRule{"doDaylightCycle", 0},
              SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doMobSpawning", 0}, SetGameRule{"doMobLoot", 0},
              SetGameRule{"mobGriefing", 0}, SetGameRule{"naturalRegeneration", 0}, SetDifficulty{2}});
    }
    void open(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 41, options, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, options, &state);
        require(strict->dump() == oracle->dump(), "same actors at restart");
    }
    WorldDump step(std::vector<CommandBody> input = {}) {
        const auto actions = admit(std::move(input));
        strict->advance(actions);
        oracle->advance(actions);
        auto state = strict->dump();
        const auto reference = oracle->dump();
        require(state == reference && digest(state) == digest(reference) && strict->trace() == oracle->trace() &&
                strict->events() == oracle->events() && strict->changes() == oracle->changes() &&
                strict->persistence() == oracle->persistence(), "both engines agree");
        return state;
    }
    // A server may save after any tick and must then open what it saved.
    void save(const WorldDump& state) {
        const disk::Checkpoint c{std::string(bundle.id), std::string(portal_rules), 41, state, {}};
        const auto back = disk::decode_checkpoint(disk::encode_checkpoint(c));
        require(back.has_value(), back ? "" : "unreadable checkpoint: " + back.error());
        require(*back == c, "the checkpoint keeps the whole state");
        open(back->state);
    }
    WorldDump with_player(std::uint8_t mode = 0) { return step({PlayerPresence{visitor, feet}, PlayerMode{visitor, mode}}); }
};

// A creature that hangs in the air. One that is `still` has no AI.
inline Entity& put(WorldDump& state, EntityKind kind, Vec3 at, std::int64_t seed = 4411, bool still = false) {
    auto& e = state.level(level).entities.emplace_back(kind);
    e.position = at;
    e.assign_spawn_id({state.next_entity_id++});
    e.uuid = {21, e.id.value};
    e.seeded = true;
    e.own_random = LevelRandom(seed).state();
    const auto rest = [&](auto& body) {
        body.persistent = body.no_gravity = true;
        body.no_ai = still;
    };
    if (e.undead_family()) rest(e.undead());
    else if (e.fish_family()) rest(e.fish());
    else if (e.kind == EntityKind::endermite) rest(e.endermite().traits);
    else if (e.has_ground_body()) rest(e.hostile_mob());
    else if (animal_species(e.kind)) {
        auto& a = e.animal();
        a.no_gravity = true;
        a.timers.no_ai = still;
        if (e.kind == EntityKind::chicken) a.timers.egg_lay_time = 6000;
    }
    return e;
}

inline HostileActivity& activity(Entity& e) {
    return e.undead_family() ? e.undead().activity :
           e.kind == EntityKind::endermite ? e.endermite().activity : e.hostile_mob().activity;
}

} // namespace circuit::test::species
