// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/replay.hpp>
#include <algorithm>
#include <array>
#include <limits>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

StoredPlacement sample() {
    return {{1, 0, 1}, {2, 1, 1}, 3, true, {},
            {{false, std::vector<ScoreKey>{{"A", "B"}}}, {true, StorePath{"p:q", "x", StoreNumber::byte_, -0.0}}}};
}

CIRCUIT_TEST("stored placement tag 122 retains the box and destination order without changing previous tags") {
    TickInput input{1, {{1, sample()}}};
    auto bytes = encode_tick_input(input);
    require(bytes.size() == 79 && bytes[20] == std::byte{122} && bytes[50] == std::byte{1} &&
            bytes[51] == std::byte{2} && bytes[52] == std::byte{0} && bytes[61] == std::byte{3} &&
            bytes[70] == std::byte{1} && bytes.back() == std::byte{128}, "tag, ordered destinations and negative zero");
    require(decode_tick_input(bytes) == input, "exact record");
    for (std::size_t size = 0; size < bytes.size(); ++size)
        require(!decode_tick_input(std::span(bytes).first(size)), "incomplete result group");
    for (auto i : {21, 50, 51, 52, 54, 57, 60, 61, 63, 65, 68, 70}) {
        auto bad = bytes;
        bad.at(i) = std::byte{255};
        require(!decode_tick_input(bad), "invalid dimension, flags, bounds, name or numeric type");
    }
    auto bad = bytes;
    bad.at(77) = std::byte{240};
    bad.at(78) = std::byte{127};
    require(!decode_tick_input(bad), "non-finite scale");
    require(!decode_tick_input(bytes, {}, false) && !decode_tick_input(bytes, {}, true, false) &&
            !decode_tick_input(bytes, {}, true, true, false) && !decode_tick_input(bytes, {}, true, true, true, false),
            "no historical layout accepts a stored group");

    PassiveSpawner cage{AnimalSpecies::pig};
    auto configured = sample();
    configured.fill = false;
    configured.to = configured.from;
    configured.spawner = cage;
    input.commands.push_back({2, SetBlock{{1, 2, 3}, 3, {}, true, cage}});
    input.commands.push_back({3, configured});
    input.commands.push_back({4, sample(), DimensionId::the_end});
    require(decode_tick_input(encode_tick_input(input)) == input, "old and new cages and a second world");
    for (auto name : {"java-1.21.4", "java-1.21.8"}) {
        const auto& version = **BundleRegistry::select_for_replay(name, portal_rules);
        ReplayLog log{name, std::string(portal_rules), 1, {input}, std::string(version.rules->block_registry)};
        const auto saved = encode_replay(log).value();
        require(decode_replay(saved) == log && check_replay_rules(log, version), "current replay");
        for (auto old : {player_rules, identity_rules}) {
            log.rules_id = old;
            require(!encode_replay(log) && !supports_extensions(input.commands, old), "old rules reject the new tag");
        }
    }
}

CIRCUIT_TEST("stored placement validates dimensions, volume and all linked destinations before admission") {
    CommandQueue queue;
    const auto reject = [&](auto mutate) {
        auto command = sample();
        mutate(command);
        require(!queue.admit(command) && queue.size() == 0, "invalid command not queued");
        require(!encode_tick_input({1, {{1, command}}}, ReplayLimits{}), "invalid command not recorded");
    };
    reject([](auto& v) { v.from.x = INT32_MIN; v.to.x = INT32_MAX; });
    reject([](auto& v) { v.from.y = INT32_MAX; v.to.y = INT32_MIN; });
    reject([](auto& v) { v.from = {}; v.to = {46340, 46340, 0}; });
    reject([](auto& v) { v.fill = false; });
    reject([](auto& v) { v.spawner.emplace(); });
    reject([](auto& v) { v.stores.clear(); });
    reject([](auto& v) { v.stores.resize(17, v.stores.front()); });
    reject([](auto& v) { std::get<std::vector<ScoreKey>>(v.stores.front().target).clear(); });
    reject([](auto& v) { v.stores.front().target = std::vector<ScoreKey>(4096, {"A", "B"}); });
    reject([](auto& v) { std::get<StorePath>(v.stores.back().target).path.clear(); });
    reject([](auto& v) { std::get<StorePath>(v.stores.back().target).scale = std::numeric_limits<double>::infinity(); });
    auto command = sample();
    command.from = {-1, 4, -17};
    command.to = {-17, 3, -1};
    TickInput input{1, {{1, command}}};
    require(command.volume() == 578 && decode_tick_input(encode_tick_input(input)) == input,
            "preserve reversed corners on a diagonal crossing negative chunk boundaries");
    command.from = {0, 0, 0};
    command.to = {31, 31, 31};
    require(command.volume() == 32768 && command.work() == 32768 && queue.admit(command).has_value(),
            "the usual limit of the game rule");
    constexpr int most = StoredPlacement::max_fill;
    command.to = {most - 1, 0, 0};
    require(command.volume() == most && command.work() == most && queue.admit(command).has_value(), "exact volume boundary");
    for (int length : {most + 1, 30'000'000, INT32_MAX}) {
        command.to = {length - 1, 0, 0};
        const TickInput dry{1, {{1, command}}};
        require(command.volume() == static_cast<std::size_t>(length) && command.work() == 1 &&
                queue.admit(command).has_value() && decode_tick_input(encode_tick_input(dry)) == dry,
                "one bounded endpoint and rule check preserves the entire count");
    }
}
CIRCUIT_TEST("conditional placements preserve 122 bytes and validate both arms of tag 124") {
    using enum StoreWhen;
    using enum StoreEdit::Kind;
    const std::array scalar{std::byte{3}, std::byte{}, std::byte{}, std::byte{}, std::byte{40}};
    const auto literal = StorageLiteral::read(scalar).value();
    const auto edit = [&](StorageLiteral value) {
        StorePath path{"probe:fun", "trace"};
        path.edit = StoreEdit{insert, -1, std::move(value)};
        return StoreDestination{false, path, unchanged};
    };
    require(literal == StorageLiteral::read(scalar).value() && literal != StorageLiteral{},
            "separately allocated values compare by contents");
    auto command = sample();
    command.stores.push_back({false, std::vector<ScoreKey>{{"dest", "v"}}, changed, 55});
    command.stores.push_back(edit(literal));
    command.stores.push_back({false, StorePath{"probe:fun", "X", StoreNumber::int_, 1.0}, unchanged, -21});
    command.stores.push_back({false, StorePath{"probe:fun", "Z", {}, 0., StoreEdit{remove}}, changed});
    const TickInput regular{1, {{1, sample()}}};
    const auto old = encode_tick_input(regular);
    auto response = sample();
    response.return_only = true;
    require(!encode_tick_input({1, {{1, response}}}, ReplayLimits{}), "one encoding for non-empty lists");
    response.stores.clear();
    const TickInput empty{1, {{1, response}}};
    auto signal = encode_tick_input(empty);
    require(signal.size() == 52 && signal[20] == std::byte{124} && signal[51] == std::byte{} &&
            decode_tick_input(signal) == empty, "an explicit function receipt without any stores");
    signal[20] = std::byte{122};
    require(!decode_tick_input(signal), "ordinary placements always need a callback");
    response.return_only = false;
    require(!encode_tick_input({1, {{1, response}}}, ReplayLimits{}), "an accidental empty callback list is invalid");
    const TickInput input{1, {{1, command}}};
    const auto bytes = encode_tick_input(input);
    require(bytes[20] == std::byte{124} && old[20] == std::byte{122} && old.size() == 79, "separate tags");
    for (std::size_t i = 0; i < old.size(); ++i)
        if (i != 20 && i != 51) require(bytes[i] == old[i], "unchanged header and ordinary callbacks");
    require(decode_tick_input(bytes) == input && encode_tick_input(*decode_tick_input(bytes)) == bytes,
            "canonical encoding and independently allocated literals");
    require(command.stores[2].active(1) && !command.stores[2].active(0) && command.stores[2].value(9) == 55 &&
            !command.stores[3].active(9) && command.stores[3].active(0) && command.stores[4].value(0) == -21,
            "branch predicates are evaluated on actual changed cells");
    for (std::size_t n = 0; n < bytes.size(); ++n)
        require(!decode_tick_input(std::span(bytes).first(n)), "all operands are required");
    for (auto corrupted : {bytes, old}) {
        corrupted[20] ^= std::byte{122 ^ 124};
        require(!decode_tick_input(corrupted), "neither placement format can impersonate the other");
    }
    for (auto flag : {5, 12, 20, 32, 255}) {
        auto bad = bytes;
        bad.at(79) = static_cast<std::byte>(flag);
        require(!decode_tick_input(bad), "reserved predicates, success flags and literal targets");
    }
    for (auto name : {"java-1.21.4", "java-1.21.8"}) {
        const auto& version = **BundleRegistry::select_for_replay(name, portal_rules);
        ReplayLog log{name, std::string(portal_rules), 1, {input}, std::string(version.rules->block_registry)};
        require(decode_replay(encode_replay(log).value()) == log, "v15 round trip");
        for (auto prior : {identity_rules, player_rules}) {
            log.rules_id = prior;
            require(!encode_replay(log) && !supports_extensions(input.commands, prior), "older rule sets reject 124");
        }
    }
    auto invalid = [&](StoreDestination target) {
        auto bad = sample();
        bad.stores.push_back(std::move(target));
        CommandQueue queue;
        require(!queue.admit(bad) && !queue.size() &&
                !encode_tick_input({1, {{1, bad}}}, ReplayLimits{}), "validate both arms before recording");
    };
    invalid({true, std::vector<ScoreKey>{{"T", "v"}}, changed});
    invalid({false, std::vector<ScoreKey>{{"T", "v"}}, always, 1});
    invalid({false, std::vector<ScoreKey>{{"T", "v"}}, static_cast<StoreWhen>(3)});
    invalid({false, StorePath{"p:q", "", {}, 0., StoreEdit{merge, 0, literal}}, changed});
    invalid({false, StorePath{"p:q", "x", {}, 0., StoreEdit{set, -1, literal}}, unchanged});
    invalid({false, StorePath{"p:q", "x", {}, 0., StoreEdit{set, 0, literal}}});
    invalid({false, StorePath{"p:q", "x", {}, 0., StoreEdit{remove, 0, literal}}, changed});
    invalid({false, StorePath{"p:q", "x", {}, -0., StoreEdit{remove}}, changed});
    invalid(edit({}));
    auto partial = command;
    partial.stores[1].success = false;
    CommandQueue gate;
    TickInput mixed{1, {{1, partial}}};
    const auto record = encode_tick_input(mixed);
    require(gate.admit(partial).has_value() && record.size() > 20 && record[20] == std::byte{124} && decode_tick_input(record) == mixed,
            "record the numeric fill destination and defer its projection to execution");
    partial.to = partial.from;
    require(gate.admit(partial).has_value(), "single-cell storage has exactly two possible outcomes");
    partial = command;
    partial.stores.resize(2);
    partial.stores[1].success = false;
    require(gate.admit(partial).has_value(), "plain tag 122 still supports numeric fill destinations");
    std::vector<std::byte> raw(scalar.begin(), scalar.end());
    raw.push_back(std::byte{});
    require(!StorageLiteral::read(raw), "trailing bytes cannot hide another value");
    raw.assign({std::byte{7}, std::byte{}, std::byte{2}, std::byte{}, std::byte{}});
    raw.resize((1u << 17) + 5);
    const auto large = edit(StorageLiteral::read(raw).value());
    auto over = sample();
    over.stores.push_back(large);
    over.stores.push_back(large);
    require(!encode_tick_input({1, {{1, over}}}, ReplayLimits{}), "cumulative literal byte limit");
    auto single = sample();
    single.stores.push_back(large);
    auto duplicate = encode_tick_input({1, {{1, single}}});
    const auto end = duplicate.size();
    duplicate[51] = std::byte{4};
    duplicate.resize(end + end - old.size());
    std::copy_n(duplicate.begin() + old.size(), end - old.size(), duplicate.begin() + end);
    require(!decode_tick_input(duplicate), "reject the second literal before allocation");
}



CIRCUIT_TEST("a stored placement with block callbacks has its own canonical history tag") {
    auto copy = sample();
    StoreBlock target{{2, 73, 1}, 41, StoreBlock::Field::success_count, StoreNumber::double_, -1.1};
    copy.stores.push_back({false, target});
    for (auto branch : {StoreWhen::always, StoreWhen::changed, StoreWhen::unchanged}) {
        copy.stores.back().when = branch;
        copy.stores.back().constant = branch == StoreWhen::always ? 0 : -7;
        TickInput input{1, {{1, copy}}};
        const auto bytes = encode_tick_input(input);
        require(bytes.at(20) == std::byte{197} && decode_tick_input(bytes) == input, "mixed destinations");
        for (auto tag : {122, 124, 171}) {
            auto invalid = bytes;
            invalid[20] = static_cast<std::byte>(tag);
            require(!decode_tick_input(invalid), "the extra header cannot be read as a previous record");
        }
        auto invalid = bytes;
        invalid[invalid.size() - 9] = std::byte{7};
        require(!decode_tick_input(invalid), "unknown store type");
        invalid = bytes;
        invalid[invalid.size() - 10] = std::byte{};
        require(!decode_tick_input(invalid), "unknown destination field");
    }
}
} // namespace
