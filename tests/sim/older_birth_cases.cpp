// SPDX-License-Identifier: AGPL-3.0-only
// The gear, attributes, effects and draws that v15 gives to births cannot reach
// a world of an older rule set: it has none of the creatures that get them.
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "older_births.hpp"
#include <circuit/storage/checkpoint.hpp>
#include <format>

namespace circuit::test::older {
namespace {
constexpr std::array games{"java-1.21.4", "java-1.21.8"};
constexpr std::array older_rules{identity_rules, player_rules};

bool refused(const auto& action) {
    try {
        action();
    } catch (const std::exception&) {
        return true;
    }
    return false;
}

storage::Checkpoint saved(const VersionBundle& bundle, const WorldDump& state) {
    return {std::string(bundle.id), std::string(bundle.rules->id), 41, state, {}};
}

CIRCUIT_TEST("no older rule set can hold a creature that v15 gives gear, leaders, effects or doors") {
    for (const auto* game : games)
        for (const auto kind : kinds)
            for (const std::uint8_t difficulty : {1, 3}) {
                Admissions admit;
                const auto seed = empty_world();
                const auto& now = **BundleRegistry::select_for_replay(game, portal_rules);
                const auto engine = rt::strict_engine_factory()(now, 41, options(), &seed);
                engine->advance(admit({ticket(11, {3, 0}, 1), SetDifficulty{difficulty}, SetDayTime{64 * 24000 + 18000}}));
                engine->advance(admit({born(kind, {56.5, 64., 8.5})}));
                const auto state = engine->dump();
                const auto what = std::format("{} kind {} difficulty {}", game, static_cast<int>(kind), difficulty);
                require(state.level(DimensionId::overworld).entities.size() == 1, what + ": born under v15");
                for (const auto rules : older_rules) {
                    const auto& bundle = **BundleRegistry::select_for_replay(game, rules);
                    for (const auto& make : {rt::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
                        const auto old = make(bundle, 41, options(), &seed);
                        require(refused([&] { old->advance(admit({born(kind, {56.5, 64., 8.5})})); }), what + ": no command spawns it");
                        // An empty world opens, and one with the creature does not.
                        auto world = seed;
                        (void)make(bundle, 41, options(), &world);
                        world.next_entity_id = state.next_entity_id;
                        world.level(DimensionId::overworld).entities = state.level(DimensionId::overworld).entities;
                        require(refused([&] { (void)make(bundle, 41, options(), &world); }), what + ": no world opens with it");
                    }
                }
            }
}

// Digests of the same scene at 681aa646. Only v14 of the older rule sets has animals.
constexpr std::array<std::uint64_t, 2> before{0x6cecc828550fff6fU, 0xcf5f31d825cf3effU};

CIRCUIT_TEST("animals of rule set v14 live, breed and are saved as before the births of v15") {
    std::string wrong;
    for (std::size_t g = 0; g < games.size(); ++g) {
        const auto& bundle = **BundleRegistry::select_for_replay(games[g], player_rules);
        const auto strict = animals(rt::strict_engine_factory(), bundle), oracle = animals(circuit::oracle::oracle_engine_factory(), bundle);
        const auto state = strict->dump();
        require(state == oracle->dump(), "both engines agree");
        if (digest(state) != before[g])
            wrong += std::format("\n  {}: 0x{:016x} instead of 0x{:016x}", games[g], digest(state), before[g]);
        const auto back = storage::decode_checkpoint(storage::encode_checkpoint(saved(bundle, state)));
        require(back.has_value(), back ? "" : "unreadable checkpoint: " + back.error());
        require(*back == saved(bundle, state), "the checkpoint keeps the whole state");
        const auto opened = rt::strict_engine_factory()(bundle, 41, options(), &back->state);
        strict->advance({});
        opened->advance({});
        require(strict->dump() == opened->dump(), "the saved world goes on alike");
    }
    require(wrong.empty(), wrong);
}
} // namespace
} // namespace circuit::test::older
