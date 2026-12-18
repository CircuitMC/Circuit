// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/replay.hpp>

namespace {
using namespace circuit::contracts;
using circuit::test::require;
using M = ScoreMutation;
using Bytes = std::vector<std::byte>;

TickInput request(M change, DimensionId level = DimensionId::overworld) {
    return {1, {{1, std::move(change), level}}};
}

Bytes record(std::initializer_list<std::uint8_t> fields) {
    Bytes out(22, std::byte{0});
    out[0] = out[8] = out[12] = std::byte{1};
    out[20] = std::byte{71};
    for (auto n : fields) out.push_back(std::byte{n});
    return out;
}

CIRCUIT_TEST("score replay uses explicit little-endian mutation fields and rejects all truncated forms") {
    const auto check = [](M change, Bytes raw) {
        const auto input = request(change);
        require(encode_tick_input(input) == raw && decode_tick_input(raw) == input, "independent command vector");
        for (std::size_t n = 0; n < raw.size(); ++n)
            require(!decode_tick_input(std::span(raw).first(n)), "incomplete input");
        ReplayLimits limits;
        limits.max_bytes = raw.size();
        require(encode_tick_input(input, limits) == raw && decode_tick_input(raw, limits) == input, "exact budget");
        --limits.max_bytes;
        require(!encode_tick_input(input, limits) && !decode_tick_input(raw, limits), "one byte over budget");
        require(!decode_tick_input(raw, {}, false) && !decode_tick_input(raw, {}, true, false) &&
                !decode_tick_input(raw, {}, true, true, false) && !decode_tick_input(raw, {}, true, true, true, false),
                "old encodings cannot carry a score mutation");
        raw.push_back(std::byte{0});
        require(!decode_tick_input(raw), "trailing byte");
    };
    check({M::Create{"A", "茶"}}, record({0,1,0,'A',3,0,0xe8,0x8c,0xb6}));
    check({M::Remove{"A"}}, record({1,1,0,'A'}));
    check({M::Rename{"A", ""}}, record({2,1,0,'A',0,0}));
    check({M::Render{"A", true}}, record({3,1,0,'A',1}));
    check({M::Display{18, "A"}}, record({4,18,1,1,0,'A'}));
    check({M::Display{0, {}}}, record({4,0,0}));
    check({M::Set{{"x", "A"}, INT32_MIN}}, record({5,1,0,'x',1,0,'A',0,0,0,128}));
    check({M::Add{{"#", "B"}, -2}}, record({6,1,0,'#',1,0,'B',254,255,255,255}));
    check({M::Reset{"x", "B"}}, record({7,1,0,'x',1,1,0,'B'}));
    check({M::Reset{"x", {}}}, record({7,1,0,'x',0}));
    for (std::uint8_t op = 0; op <= 8; ++op)
        check({M::Operate{{"x", "A"}, static_cast<ScoreOperation>(op), {"y", "B"}}},
              record({8,1,0,'x',1,0,'A',op,1,0,'y',1,0,'B'}));
}

CIRCUIT_TEST("score replay rejects invalid lengths, flags, operators, unresolved names and foreign dimensions") {
    for (auto bytes : {record({9}), record({0,1,0,'x',255,255}), record({1,0,0}), record({1,1,0,' '}),
                       record({2,1,0,'x',2,0,192,128}), record({3,1,0,'A',2}), record({4,19,0}),
                       record({4,1,2,1,0,'x'}), record({4,1,1,0,0}), record({7,1,0,'*',0}), record({7,1,0,'x',2}),
                       record({8,1,0,'x',1,0,'A',9,1,0,'y',1,0,'B'})})
        require(!decode_tick_input(bytes), "invalid body");
    auto wrong = record({1,1,0,'A'});
    wrong[21] = std::byte{1};
    require(!decode_tick_input(wrong), "global root must record overworld");
    CommandQueue queue;
    for (const auto& input : {request({M::Remove{"x"}}, DimensionId::the_nether),
                              request({M::Create{"A", std::string(max_score_display_bytes + 1, 'x')}}),
                              request({M::Remove{std::string(max_score_name_bytes + 1, 'x')}}),
                              request({M::Reset{"@s", {}}})}) {
        const auto& command = input.commands.front();
        require(!queue.admit(command.body, command.dimension) && queue.size() == 0 && queue.next_admission() == 1,
                "queue refuses an invalid normalized mutation before admission");
        require(!encode_tick_input(input, {}), "bounded writer refuses");
        bool rejected = false;
        try { (void)encode_tick_input(input); } catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "unbounded writer refuses");
    }
    const auto full = request({M::Create{std::string(max_score_name_bytes, 'x'), std::string(max_score_display_bytes, '\0')}});
    require(decode_tick_input(encode_tick_input(full)) == full, "full lengths and embedded zero");
}

CIRCUIT_TEST("score records do not reinterpret adjacent animal or item inputs") {
    SpawnAnimal cow{AnimalSpecies::cow, {-0.5, -60, 1.5}, 0, 240};
    SpawnItem item{{}, {}, {1, 1}, 0, 0, true};
    TickInput old{1, {{1, cow}, {2, item}}};
    cow.controlled_cow = true;
    item.no_gravity = true;
    old.commands.push_back({3, cow});
    old.commands.push_back({4, item});
    require(supports_extensions(old.commands, portal_rules), "both existing extensions remain active");
    const auto prior = encode_tick_input(old);
    require(decode_tick_input(prior) == old, "existing ordered input");
    auto mixed = old;
    mixed.commands.insert(mixed.commands.begin() + 3, {4, M{M::Add{{"x", "A"}, -1}}});
    mixed.commands.back().admission = 5;
    const auto next = encode_tick_input(mixed);
    require(decode_tick_input(next) == mixed, "all five record layouts");
    require(!supports_extensions(mixed.commands, player_rules) && !supports_extensions(mixed.commands, identity_rules),
            "a legacy batch must not accept the new histories");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        ReplayLog log{version, std::string(portal_rules), 73, {old}, std::string(bundle.rules->block_registry)};
        const auto prior_log = encode_replay(log).value();
        require(check_replay_rules(log, bundle).has_value(), "prior inputs remain authorized");
        log.ticks = {mixed};
        require(check_replay_rules(log, bundle) && decode_replay(encode_replay(log).value()) == log,
                "mixed replay is active and preserves order");
        log.ticks = {old};
        require(encode_replay(log) == prior_log && encode_tick_input(old) == prior, "no change to the earlier log");
    }
}

CIRCUIT_TEST("tag 71 preserves the existing replay format and cannot enter earlier histories") {
    const auto input = request({M::Set{{"x", "A"}, 0}});
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        ReplayLog log{version, std::string(portal_rules), 73, {input}, std::string(bundle.rules->block_registry)};
        auto bytes = encode_replay(log).value();
        require(bytes[4] == std::byte{25} && decode_replay(bytes) == log, "format 25 accepts offline v15 bytes");
        require(supports_extensions(input.commands, portal_rules) && check_replay_rules(log, bundle),
                "executable under the v15 bundle");
        SpawnItem item{{}, {}, {1, 1}, 0, 0, true, true};
        auto mixed = input;
        mixed.commands.insert(mixed.commands.begin(), {1, item});
        mixed.commands.back().admission = 2;
        require(supports_extensions(mixed.commands, portal_rules), "compatible active item and score commands");
        mixed.commands.back().dimension = DimensionId::the_nether;
        require(!supports_extensions(mixed.commands, portal_rules), "a malformed score still rejects the full batch");
        const auto rules = 8 + log.bundle_id.size() + 2;
        require(portal_rules.size() == player_rules.size(), "equal-sized rules for controlled substitution");
        bytes.at(rules + portal_rules.size() - 1) = std::byte{'4'};
        require(!decode_replay(bytes), "historical log cannot carry the new tag");
        for (auto old : {player_rules, identity_rules}) {
            log.rules_id = old;
            require(!encode_replay(log) && !supports_extensions(input.commands, old), "forbid new input under older rules");
        }
    }
}
} // namespace
