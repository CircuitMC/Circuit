// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/replay.hpp>

namespace {
using namespace circuit::contracts;
using circuit::test::require;
using B = BossMutation;
using Bytes = std::vector<std::byte>;

Bytes fields(std::uint8_t code, std::initializer_list<std::uint8_t> tail) {
    Bytes bytes(22);
    bytes[0] = bytes[8] = bytes[12] = std::byte{1};
    bytes[20] = std::byte{72};
    bytes.push_back(std::byte{code});
    for (auto b : {3, 0, int('a'), int(':'), int('b')}) bytes.push_back(static_cast<std::byte>(b));
    for (auto b : tail) bytes.push_back(std::byte{b});
    return bytes;
}

CIRCUIT_TEST("boss bar input records normalized ids, typed writes and resolved membership") {
    const auto check = [](B write, Bytes bytes) {
        const TickInput input{1, {{1, std::move(write)}}};
        require(encode_tick_input(input) == bytes && decode_tick_input(bytes) == input, "explicit field order");
        for (std::size_t cut = 0; cut < bytes.size(); ++cut)
            require(!decode_tick_input(std::span(bytes).first(cut)), "truncated body");
        ReplayLimits cap;
        cap.max_bytes = bytes.size();
        require(encode_tick_input(input, cap) == bytes && decode_tick_input(bytes, cap) == input, "exact bound");
        --cap.max_bytes;
        require(!encode_tick_input(input, cap) && !decode_tick_input(bytes, cap), "one byte short");
        require(!decode_tick_input(bytes, {}, false) && !decode_tick_input(bytes, {}, true, false) &&
                !decode_tick_input(bytes, {}, true, true, false) && !decode_tick_input(bytes, {}, true, true, true, false),
                "old layouts cannot carry global writes");
        bytes.push_back(std::byte{1});
        require(!decode_tick_input(bytes), "trailing byte");
    };
    check({"a:b", B::Create{{"茶", "red", 3, 2}}}, fields(0, {3,0,0xe8,0x8c,0xb6,3,0,'r','e','d',3,2}));
    check({"a:b", B::Remove{}}, fields(1, {}));
    check({"a:b", B::Rename{{""}}}, fields(2, {0,0,0,0,0,0}));
    check({"a:b", B::Value{0}}, fields(3, {0,0,0,0}));
    check({"a:b", B::Maximum{INT32_MAX}}, fields(4, {255,255,255,127}));
    check({"a:b", B::Color{BossColor::white}}, fields(5, {6}));
    check({"a:b", B::Overlay{BossOverlay::notched_20}}, fields(6, {4}));
    check({"a:b", B::Visible{false}}, fields(7, {0}));
    check({"a:b", B::Visible{true}}, fields(7, {1}));
    check({"a:b", B::Players{}}, fields(8, {0,0}));
    check({"a:b", B::Players{{{0x102, 0x304}, {0x10000, 0x506}}}},
          fields(8, {2,0,2,1,0,0,0,0,0,0,4,3,0,0,0,0,0,0,0,0,1,0,0,0,0,0,6,5,0,0,0,0,0,0}));
}

CIRCUIT_TEST("boss bar input rejects invalid component data, memberships and dimensions at both boundaries") {
    for (auto bad : {fields(9, {}), fields(0, {2,0,0xc0,0x80,0,0,0,0}), fields(2, {0,0,0,0,1,2}),
                     fields(3, {0,0,0,128}), fields(4, {0,0,0,0}), fields(5, {7}), fields(6, {5}),
                     fields(7, {2}), fields(8, {1,4}), fields(8, {1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0})})
        require(!decode_tick_input(bad), "reject malformed fields");
    auto repeated = fields(8, {2,0,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0});
    repeated.resize(62);
    repeated[46] = std::byte{1};
    require(!decode_tick_input(repeated), "membership list cannot contain duplicates");
    auto wrong = fields(1, {});
    wrong[21] = std::byte{1};
    require(!decode_tick_input(wrong), "the boss registry has a single global command owner");
    CommandQueue queue;
    for (const B& body : {B{"a:", B::Remove{}}, B{"a:b", B::Players{{{1,2},{1,1}}}},
                          B{"a:b", B::Create{{std::string(max_boss_text_bytes + 1, 'a')}}},
                          B{"a:b", B::Maximum{-1}}}) {
        require(!queue.admit(body) && queue.next_admission() == 1, "reject invalid data before reservation");
        const TickInput rejected{1, {{1, body}}};
        require(!encode_tick_input(rejected, {}), "bounded writer");
        bool refused{};
        try { (void)encode_tick_input(rejected); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "unbounded writer");
    }
    require(!queue.admit(B{"a:b", B::Remove{}}, DimensionId::the_end) && queue.size() == 0, "refuse non-primary owner");
}

CIRCUIT_TEST("boss bar tag 72 keeps score tag 71 in mixed records and rejects historical execution") {
    const TickInput input{1, {{1, ScoreMutation{ScoreMutation::Set{{"x","a"}, 3}}},
                              {2, B{"a:b", B::Create{{"Name"}}}}}};
    const auto body = encode_tick_input(input);
    require(body[20] == std::byte{71} && body[41] == std::byte{72} && decode_tick_input(body) == input,
            "two distinct admission positions and tags");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        ReplayLog log{version, std::string(portal_rules), 1, {input}, std::string(bundle.rules->block_registry)};
        auto raw = encode_replay(log).value();
        require(raw[4] == std::byte{25} && decode_replay(raw) == log, "v15 history round trip");
        require(supports_extensions(input.commands, portal_rules) && check_replay_rules(log, bundle),
                "both writes are executable in the current rules");
        const auto offset = 8 + log.bundle_id.size() + 2 + portal_rules.size() - 1;
        raw.at(offset) = std::byte{'4'};
        require(!decode_replay(raw), "do not relabel the record as a player history");
        for (auto old : {player_rules, identity_rules}) {
            log.rules_id = old;
            require(!encode_replay(log) && !supports_extensions(input.commands, old), "reject the mixed batch");
        }
    }
}
} // namespace
