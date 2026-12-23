// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/replay.hpp>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

Knowledge profile() {
    KnowledgeData input;
    input.settings[2] = input.settings[7] = true;
    input.recipes = {{"minecraft:bread", true}, {"example:second", false}};
    input.advancements["minecraft:story/root"] = {{"crafting_table", 1722452608099}};
    input.advancements["example:nested/path"] = {{"multi word", 0}, {"雪", 1583122320000}};
    return Knowledge::make(std::move(input)).value();
}

CIRCUIT_TEST("named recipes and advancement criteria use a canonical bounded representation") {
    const auto initial = profile();
    const auto bytes = initial.bytes();
    require(!bytes.empty() && Knowledge::read(bytes).value() == initial, "full millisecond and UTF-8 round trip");
    require(Knowledge::make({})->empty() && Knowledge::read({})->empty(), "canonical reset");
    for (std::size_t size = 1; size < bytes.size(); ++size)
        require(!Knowledge::read(bytes.first(size)), "reject every nonempty truncated prefix");
    std::vector<std::byte> copy(bytes.begin(), bytes.end());
    copy.push_back(std::byte{});
    require(!Knowledge::read(copy), "exact record consumption");
    copy.pop_back();
    copy[0] = std::byte{2};
    require(!Knowledge::read(copy), "unknown nested version");
    auto bad = initial.data();
    bad.recipes["Bad Key"] = false;
    require(!Knowledge::make(bad), "registry keys require canonical names");
    for (const std::string& name : {std::string{}, std::string(1025, 'X'), std::string("\xc0\xaf")}) {
        bad = initial.data();
        bad.advancements["example:test"][name] = 0;
        require(!Knowledge::make(bad), "reject invalid criterion names");
    }
    bad = initial.data();
    bad.advancements["example:test"] = {};
    require(!Knowledge::make(std::move(bad)), "unstarted nodes have no record");
}

CIRCUIT_TEST("named grants share a replay admission with crafting ordinals and preserve explicit resets") {
    const PlayerKey key{22, 44};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const TickInput tick{1, {{1, KnowRecipes{key, {4, 18}, true, false}},
                                 {2, KnowRecipes{key, {7}, true, false, profile()}, DimensionId::the_nether},
                                 {3, KnowRecipes{key, {}, true, false, Knowledge{}}}}};
        ReplayLog log{version, std::string(portal_rules), 33, {tick}, std::string(bundle.rules->block_registry)};
        auto encoded = encode_replay(log).value();
        require(decode_replay(encoded).value() == log && check_replay_rules(log, bundle).has_value(),
                "old crafting input and named inputs in one tick");
        encoded.pop_back();
        require(!decode_replay(encoded), "truncated reset");
        require(!supports_extension(tick.commands[1], player_rules, version) &&
                supports_extension(tick.commands[0], player_rules, version), "earlier rules stay crafting-only");
        CommandQueue queue(1);
        require(!queue.admit(KnowRecipes{{}, {}, true, false, profile()}) && !queue.size(), "missing player");
        require(queue.admit(tick.commands[1].body).has_value() && !queue.admit(tick.commands[2].body),
                "one admission stores both projections");
    }
}
} // namespace
