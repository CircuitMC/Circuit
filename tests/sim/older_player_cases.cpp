// SPDX-License-Identifier: AGPL-3.0-only
// The attributes of players belong to v15. A world of an older rule set keeps
// every tick it had before them, takes no write and holds none.
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "older_players.hpp"
#include <circuit/contracts/world_operation.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <format>

namespace circuit::test::older {
namespace {
constexpr std::array games{"java-1.21.4", "java-1.21.8"};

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

// Every tick of the scene, folded at 1b0d20dc, the last code without the attributes.
constexpr std::uint64_t before = 0x5f8199f2ad012d7bU;

CIRCUIT_TEST("players of rule set v14 walk, fall, eat, fight and die as before the attributes of v15") {
    std::string wrong;
    for (const auto* game : games) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, player_rules);
        WorldDump last;
        for (const auto& make : {rt::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
            std::uint64_t all = 0xcbf29ce484222325ULL;
            last = players(make, bundle, [&](std::uint64_t tick) { all = (all ^ tick) * 0x100000001b3ULL; })->dump();
            if (all != before) wrong += std::format("\n  {}: 0x{:016x} instead of 0x{:016x}", game, all, before);
        }
        const auto bytes = storage::encode_checkpoint(saved(bundle, last));
        const auto back = storage::decode_checkpoint(bytes);
        require(back && *back == saved(bundle, last), "the checkpoint keeps the whole state");
    }
    require(wrong.empty(), wrong);
}

CIRCUIT_TEST("no older rule set takes or keeps an attribute of a player") {
    for (const auto* game : games) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, player_rules);
        const PlayerKey who{17, 20};
        WorldDump seed;
        seed.entity_namespace = circuit::entity::Uuid{161, 83};
        seed.next_entity_id = 1;
        for (const auto& make : {rt::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
            Admissions admit;
            const auto engine = make(bundle, 41, {}, &seed);
            engine->advance(admit({ticket(11, {0, 0}, 1), PlayerPresence{who, {8.5, 64., 8.5}}, PlayerMode{who, 0}}));
            StoredPlacement write{{8, 64, 8}, {8, 64, 8}, 0, false, {}, {}};
            write.return_only = true;
            write.operation = SetAttribute{{{}, who.hi, who.lo, DimensionId::overworld}, AttributeKey::scale, SetAttribute::Write::base_set, 2};
            require(refused([&] { engine->advance(admit({write})); }), "the write is no command of the older rules");

            const auto plain = engine->dump();
            for (const bool item : {false, true}) {
                auto state = plain;
                auto& life = state.players.front().avatar->living;
                if (item) life.worn.push_back({equipment::Slot::head, attributes::Attribute::luck, {"t:one", 2, {}}});
                else life.attributes = *SavedAttributes{}.with_base(AttributeKey::scale, 2.);
                require(digest(state) != digest(plain), "the state counts");
                require(refused([&] {
                    const auto back = storage::decode_checkpoint(storage::encode_checkpoint(saved(bundle, state)));
                    if (!back) throw std::runtime_error(back.error());
                }), "no save holds it");
            }
            require(storage::decode_checkpoint(storage::encode_checkpoint(saved(bundle, plain))).has_value(), "and one without it is fine");
        }
    }
}
} // namespace
} // namespace circuit::test::older
