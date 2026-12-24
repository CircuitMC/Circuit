// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/contracts/trace.hpp>
#include <circuit/contracts/version.hpp>
#include <utility>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("spawner inputs are separate from raw and ordinary operator setblock records") {
    static_assert(static_cast<unsigned>(TraceKind::spawner_reset) == 46);
    const TraceRecord action{{17, Phase::block_events, 2, 4}, TraceKind::spawner_reset, {14, -59, 6}, 1, 1};
    require(describe(action) == "t=17 block_events root=2 seq=4 spawner_reset pos=(14,-59,6) a=1 b=1 c=0",
            "describe the queued cage action");
    TickInput tick{42, {{18, SetBlock{{14, -59, 6}, 1741, Generation{77}, true}}}};
    auto& body = circuit::contracts::get<SetBlock>(tick.commands.front().body);
    const auto plain = encode_tick_input(tick);
    require(plain.at(20) == std::byte{62} && decode_tick_input(plain) == tick, "plain operator");
    body.command_placement = false;
    auto raw = plain;
    raw[20] = std::byte{0};
    require(encode_tick_input(tick) == raw && decode_tick_input(raw) == tick, "old direct set");
    body.command_placement = true;
    for (auto kind : {AnimalSpecies::cow, AnimalSpecies::sheep, AnimalSpecies::chicken, AnimalSpecies::pig}) {
        body.spawner = PassiveSpawner{kind, -1, 200, 200, 4, 6, 16, 4};
        auto bytes = encode_tick_input(tick);
        require(bytes.at(20) == std::byte{81} && bytes.size() == plain.size() + 15 &&
                decode_tick_input(bytes) == tick, "configured cage");
        for (std::size_t n = plain.size(); n < bytes.size(); ++n)
            require(!decode_tick_input(std::span(bytes).first(n)), "truncated cage");
        const auto rejects = [&](std::size_t i, unsigned value) {
            auto changed = bytes;
            changed[i] = static_cast<std::byte>(value);
            require(!decode_tick_input(changed), "invalid payload");
        };
        rejects(20, 62);
        for (const auto level : {DimensionId::the_nether, DimensionId::the_end}) {
            auto other = tick;
            other.commands.front().dimension = level;
            const auto moved = encode_tick_input(other);
            require(moved.at(21) == static_cast<std::byte>(level) && decode_tick_input(moved) == other,
                    "a cage in any dimension");
        }
        rejects(21, 3);
        rejects(plain.size(), 0);
        rejects(plain.size(), 5);
        rejects(plain.size() + 1, 254);
        rejects(plain.size() + 3, 201);
        rejects(plain.size() + 7, 17);
        rejects(plain.size() + 9, 65);
        rejects(plain.size() + 11, 33);
        rejects(plain.size() + 13, 9);
        for (auto release : {"java-1.21.4", "java-1.21.8"}) {
            const auto& b = **BundleRegistry::select_for_replay(release, portal_rules);
            ReplayLog log{release, std::string(portal_rules), 42, {tick}, std::string(b.rules->block_registry)};
            require(decode_replay(encode_replay(log).value()) == log, "both bundles accept a configured cage");
            log.rules_id = player_rules;
            require(!encode_replay(log) && !supports_extensions(tick.commands, player_rules), "v14 must not replay tag 81");
        }
    }
}

CIRCUIT_TEST("single-species spawner work is bounded before consuming an admission") {
    CommandQueue queue;
    SetBlock set{{0, 0, 0}, 1, std::nullopt, true};
    set.spawner = PassiveSpawner{AnimalSpecies::cow, 32767, 1, 32767, 16, 64, 32, 8};
    require(set.spawner->valid() && !queue.admit(set, static_cast<DimensionId>(3)), "only in a known dimension");
    set.command_placement = false;
    require(!queue.admit(set), "not a raw write");
    set.command_placement = true;
    for (auto field : {&PassiveSpawner::min_delay, &PassiveSpawner::max_delay, &PassiveSpawner::count,
                       &PassiveSpawner::nearby, &PassiveSpawner::activation_range, &PassiveSpawner::spawn_range}) {
        auto invalid = set;
        (*invalid.spawner).*field = 0;
        require(!queue.admit(invalid) && !encode_tick_input(TickInput{1, {{1, invalid}}}, {}), "positive bounds");
    }
    require(queue.admit(set).value() == 1 && queue.admit(set, DimensionId::the_nether).value() == 2 &&
            queue.admit(set, DimensionId::the_end).value() == 3, "valid cages in each dimension");
}

constexpr unsigned last_mob = std::to_underlying(SpawnerMob::creaking);

CIRCUIT_TEST("spawner targets never reinterpret an animal or a reserved code as a mob") {
    for (unsigned raw = 0; raw <= 255; ++raw) {
        PassiveSpawner old{static_cast<AnimalSpecies>(raw)};
        PassiveSpawner mob{static_cast<SpawnerMob>(raw)};
        require(old.valid() == (raw >= 1 && raw <= 4) && mob.valid() == (raw >= 5 && raw <= last_mob),
                "the two code ranges are disjoint");
        if (mob.valid()) require(mob.code() == raw && mob.extended(), "stable mob code");
        if (old.valid()) require(old.code() == raw && !old.extended(), "original species code");
        mob.species = AnimalSpecies::cow;
        require(mob.valid() == (raw == 0), "a mob discriminator cannot accompany a farm animal");
    }
}

CIRCUIT_TEST("spawner mob tag 125 preserves the old cage layout and rejects mismatched tags") {
    TickInput input{83, {{7, SetBlock{{0, -59, 0}, 1741, Generation{21}, true}}}};
    auto& set = circuit::contracts::get<SetBlock>(input.commands.front().body);
    set.spawner.emplace(AnimalSpecies::cow, -1, 15, 20, 11, 6, 16, 3);
    const auto old = encode_tick_input(input);
    const auto pos = old.size() - 15;
    require(old.at(20) == std::byte{81} && old.at(pos) == std::byte{2}, "the previous unsigned type byte");
    set.spawner->species = {};
    for (unsigned code = 5; code <= last_mob; ++code) {
        set.spawner->mob = static_cast<SpawnerMob>(code);
        auto expected = old;
        expected.at(20) = std::byte{125};
        expected.at(pos) = static_cast<std::byte>(code);
        require(encode_tick_input(input) == expected && decode_tick_input(expected) == input, "only tag and target change");
        for (auto release : {"java-1.21.4", "java-1.21.8"}) {
            const auto& bundle = **BundleRegistry::select_for_replay(release, portal_rules);
            ReplayLog log{release, std::string(portal_rules), 83, {input}, std::string(bundle.rules->block_registry)};
            if (set.spawner->mob == SpawnerMob::happy_ghast && bundle.protocol == 769) {
                require(!encode_replay(log) && !supports_extensions(input.commands, portal_rules, release), "added in 1.21.6");
                continue;
            }
            require(decode_replay(encode_replay(log).value()) == log, "both v15 bundles");
            log.rules_id = player_rules;
            require(!encode_replay(log) && !supports_extensions(input.commands, player_rules), "v14 rejects mob cages");
        }
        expected.at(20) = std::byte{81};
        require(!decode_tick_input(expected), "no reinterpretation through the earlier tag");
    }
    auto bytes = encode_tick_input(input);
    for (std::size_t size = pos; size < bytes.size(); ++size)
        require(!decode_tick_input(std::span(bytes).first(size)), "incomplete tag 125");
    for (unsigned code : {0u, 1u, 4u, last_mob + 1U, 255u}) {
        bytes.at(pos) = static_cast<std::byte>(code);
        require(!decode_tick_input(bytes), "unallocated and old targets cannot use tag 125");
    }
    CommandQueue queue;
    require(queue.admit(set, DimensionId::the_nether).has_value(), "a mob cage in the Nether");
    StoredPlacement stored{{}, {}, 1741, false, set.spawner, {{false, std::vector<ScoreKey>{{"A", "B"}}}}};
    require(!queue.admit(stored), "stored and conditional placements keep their passive-only field");
    set.spawner->species = AnimalSpecies::pig;
    require(!queue.admit(set) && !encode_tick_input(input, {}), "no dual targets at admission");
}

} // namespace
