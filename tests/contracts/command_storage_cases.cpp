// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/replay.hpp>

namespace {
using namespace circuit::contracts;
using circuit::test::require;
using Bytes = std::vector<std::byte>;

Bytes raw(std::initializer_list<std::uint8_t> octets) {
    Bytes result;
    for (auto octet : octets) result.push_back(std::byte{octet});
    return result;
}

CIRCUIT_TEST("command storage tag 95 owns an entire named assignment and checks both record boundaries") {
    for (auto data : {raw({10, 1, 0, 1, 'x', 7, 0}), raw({10, 0})}) {
        auto value = StorageValue::read(data).value();
        const TickInput input{1, {{1, CommandStorage{"a:b", value}}}};
        Bytes expected(22);
        expected[0] = expected[8] = expected[12] = std::byte{1};
        expected[20] = std::byte{95};
        const auto fields = raw({3, 0, 'a', ':', 'b', static_cast<std::uint8_t>(data.size()), 0, 0, 0});
        expected.insert(expected.end(), fields.begin(), fields.end());
        expected.insert(expected.end(), data.begin(), data.end());
        data.front() = std::byte{};
        require(encode_tick_input(input) == expected && decode_tick_input(expected) == input, "independent ownership");
        for (std::size_t i = 0; i < expected.size(); ++i)
            require(!decode_tick_input(std::span(expected).first(i)), "truncation");
        ReplayLimits limit;
        limit.max_bytes = expected.size();
        require(encode_tick_input(input, limit) == expected && decode_tick_input(expected, limit) == input, "exact limit");
        --limit.max_bytes;
        require(!encode_tick_input(input, limit) && !decode_tick_input(expected, limit), "enforce preflight");
        require(!decode_tick_input(expected, {}, false) && !decode_tick_input(expected, {}, true, false) &&
                !decode_tick_input(expected, {}, true, true, false) && !decode_tick_input(expected, {}, true, true, true, false),
                "old record layouts");
        for (auto i : {21, 22, 24, 27, 30, 31}) {
            auto bad = expected;
            bad[i] = std::byte{0xff};
            require(!decode_tick_input(bad), "dimension, lengths, key and root type");
        }
        for (auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
            ReplayLog log{version, std::string(portal_rules), 1, {input}, std::string(bundle.rules->block_registry)};
            auto saved = encode_replay(log).value();
            require(saved[4] == std::byte{25} && decode_replay(saved) == log && check_replay_rules(log, bundle), "v15 replay");
            saved.at(8 + log.bundle_id.size() + 2 + portal_rules.size() - 1) = std::byte{'4'};
            require(!decode_replay(saved), "cannot relabel a v15 record");
            for (auto old : {player_rules, identity_rules}) {
                log.rules_id = old;
                require(!encode_replay(log) && !supports_extensions(input.commands, old), "only current rules");
            }
        }
    }
}

CIRCUIT_TEST("command storage accepts qualified resource ids and losslessly readable bounded compounds only") {
    CommandQueue queue;
    for (auto id : {"", "example", ":test", "test:", "bad/namespace:path", "a:b:c", "Bad:key", "a:with space"}) {
        const CommandStorage write{id, {}};
        require(!queue.admit(write) && !encode_tick_input({1, {{1, write}}}, {}), "invalid key");
    }
    const auto longest = "a:" + std::string(max_storage_id_bytes - 2, 'x');
    require(!queue.admit(CommandStorage{longest + "y", {}}) &&
            !queue.admit(CommandStorage{"a:b", {}}, DimensionId::the_end) && !queue.size(), "no invalid admissions");
    require(queue.admit(CommandStorage{longest, {}}) && queue.admit(CommandStorage{"demo:sub/test-1.0", {}}),
            "inclusive key bound and slash path");
    for (const auto& bytes : {raw({}), raw({10}), raw({10, 0, 0}), raw({3, 0, 0, 0, 1}), raw({10, 13, 0, 0, 0}),
             raw({10, 1, 0, 0, 1, 1, 0, 0, 2, 0}), raw({10, 7, 0, 0, 255, 255, 255, 255, 0}),
             raw({10, 9, 0, 0, 0, 0, 0, 0, 1, 0}), raw({10, 9, 0, 0, 13, 0, 0, 0, 0, 0}),
             raw({10, 8, 0, 0, 0, 1, 0, 0}), raw({10, 8, 0, 0, 0, 2, 0xc0, 0x81, 0}),
             raw({10, 8, 0, 0, 0, 3, 0xed, 0xa0, 0x80, 0}), raw({10, 1, 0, 3, 0xed, 0xb0, 0x80, 1, 0})})
        require(!StorageValue::read(bytes), "bad type, size, repeated key, invalid modified UTF-8 or trailing input");
    const auto text = raw({10, 8, 0, 0, 0, 8, 0xc0, 0x80, 0xed, 0xa0, 0xbd, 0xed, 0xb8, 0x80, 0});
    require(std::ranges::equal(StorageValue::read(text).value().bytes(), text), "NUL and supplementary character");
}

CIRCUIT_TEST("command storage bounds every nested payload and consumes exactly one saved entry") {
    const auto payload = [](std::size_t fields, std::size_t elements, std::size_t depth) {
        Bytes data{std::byte{10}};
        for (std::size_t i = 0; i < depth; ++i)
            data.insert(data.end(), {std::byte{10}, std::byte{0}, std::byte{0}});
        for (std::size_t i = 0; i < fields; ++i) {
            const auto name = std::to_string(i);
            data.insert(data.end(), {std::byte{1}, std::byte{0}, std::byte(name.size())});
            for (char c : name) data.push_back(std::byte(c));
            data.push_back(std::byte{1});
        }
        if (elements) {
            data.insert(data.end(), {std::byte{9}, std::byte{0}, std::byte{0}, std::byte{1},
                                    std::byte{0}, std::byte{0}, std::byte(elements >> 8), std::byte(elements & 255)});
            data.resize(data.size() + elements);
        }
        data.resize(data.size() + depth + 1);
        return data;
    };
    require(StorageValue::read(payload(0, 0, StorageValue::max_depth)) &&
            !StorageValue::read(payload(0, 0, StorageValue::max_depth + 1)), "root depth zero");
    require(StorageValue::read(payload(StorageValue::max_fields, 0, 0)) &&
            !StorageValue::read(payload(StorageValue::max_fields + 1, 0, 0)), "per compound field limit");
    require(StorageValue::read(payload(0, StorageValue::max_tags - 2, 0)) &&
            !StorageValue::read(payload(0, StorageValue::max_tags - 1, 0)), "root and list charge one tag each");
    const auto sequence = raw({1, 0, 1, 'n', 42, 0, 0, 1});
    auto remaining = std::span<const std::byte>(sequence);
    const auto head = StorageValue::read_payload(remaining).value();
    require(std::ranges::equal(head.bytes(), raw({10, 1, 0, 1, 'n', 42, 0})) && remaining.size() == 2 &&
            StorageValue::read_payload(remaining).value().empty() && remaining.size() == 1 &&
            !StorageValue::read_payload(remaining) && remaining.size() == 1, "consume only complete payloads");
}
} // namespace
