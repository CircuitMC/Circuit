// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/contracts/version.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

using Bytes = std::vector<std::byte>;

Bytes record(std::uint8_t tag, std::initializer_list<std::uint8_t> data) {
    const std::uint8_t header[]{1,0,0,0,0,0,0,0, 1,0,0,0, 1,0,0,0,0,0,0,0, tag,0};
    const auto prefix = std::as_bytes(std::span(header));
    Bytes result(prefix.begin(), prefix.end());
    for (const auto n : data) result.push_back(static_cast<std::byte>(n));
    return result;
}

void check_bytes(CommandBody body, const Bytes& bytes) {
    const TickInput one{1, {{1, body}}};
    require(encode_tick_input(one) == bytes && decode_tick_input(bytes) == one, "stable tag and payload");
    require(encode_tick_input(one, {.max_bytes = bytes.size()}) == bytes, "exact byte budget");
    require(encode_tick_input(one, {.max_bytes = bytes.size() - 1}) == std::unexpected(ErrorCode::record_too_large),
            "all bytes count");
    const auto part = std::span(bytes);
    for (std::size_t i = 0; i < part.size(); ++i)
        require(!decode_tick_input(part.first(i)), "truncated body");
    auto longer = bytes;
    longer.push_back(std::byte{});
    require(!decode_tick_input(longer), "trailing byte");
    const bool extension = player_extension(body);
    require(decode_tick_input(bytes, {}, true, true, true, false).has_value() != extension, "historical tick input");
    if (extension)
        require(!decode_tick_input(bytes, {}, false) && !decode_tick_input(bytes, {}, true, false) &&
                !decode_tick_input(bytes, {}, true, true, false), "older tick encodings cannot carry reserved inputs");

    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {portal_rules, player_rules, identity_rules, (*BundleRegistry::select_for_simulation(id))->rules->id}) {
            const auto& bundle = **BundleRegistry::select_for_replay(id, rules);
            ReplayLog log{id, std::string(rules), 17, {one}, std::string(bundle.rules->block_registry)};
            const auto encoded = encode_replay(log);
            if (!has_player_rules(rules) && extension) {
                require(encoded == std::unexpected(ErrorCode::rules_mismatch), "no historical downgrade");
                require(check_replay_rules(log, bundle) == std::unexpected(ErrorCode::unsupported),
                        "a hand-built log cannot bypass the rule gate");
                continue;
            }
            require(encoded && encoded->at(4) == static_cast<std::byte>(has_player_rules(rules) ? 25 : 24) &&
                    std::ranges::equal(std::span(*encoded).last(bytes.size()), bytes) && decode_replay(*encoded) == log,
                    "replay and tick encodings agree");
            require(check_replay_rules(log, bundle).has_value(), "the selected history authorizes these tags");
            if (extension) {
                auto legacy = *encoded;
                legacy[4] = std::byte{24};
                require(!decode_replay(legacy), "player input requires format 25");
            }
        }
    }
}

void malformed(CommandBody body) {
    CommandQueue queue;
    require(queue.admit(body) == std::unexpected(ErrorCode::invalid_argument) && queue.next_admission() == 1,
            "reject a malformed extension before numbering");
    const TickInput input{1, {{1, body}}};
    const ReplayLog log{"java-1.21.4", std::string(player_rules), 0, {input}, "blocks"};
    require(encode_replay(log) == std::unexpected(ErrorCode::malformed_record) &&
            encode_tick_input(input, {}) == std::unexpected(ErrorCode::malformed_record), "refuse malformed input");
    bool refused = false;
    try { (void)encode_tick_input(input); }
    catch (const std::invalid_argument&) { refused = true; }
    require(refused, "an unchecked writer cannot silently change this command");
}

CIRCUIT_TEST("view use distinguishes a ray from a missing click at every history boundary") {
    PlayerUseItem ray{{7, 19}, 36, {0.5, 1.62, -3}, 0, 0, 5.0, false, {}, true};
    auto bytes = record(67, {7,0,0,0,0,0,0,0, 19,0,0,0,0,0,0,0, 36,
                             0,0,0,0,0,0,224,63, 236,81,184,30,133,235,249,63, 0,0,0,0,0,0,8,192,
                             0,0,0,0, 0,0,0,0, 0,0,0,0,0,0,20,64, 0,0});
    check_bytes(ray, bytes);
    auto old = ray;
    old.trace_view = false;
    bytes[20] = std::byte{26};
    check_bytes(old, bytes);
    old.hit = BlockHit{{0, 1, 0}, Direction::north, 0.5f, 0.62f, 0};
    auto click = encode_tick_input({1, {{1, old}}});
    check_bytes(old, click);
    click[20] = std::byte{67};
    require(!decode_tick_input(click), "a complete recorded click cannot be reinterpreted as a ray");
    ray.survival = true;
    ray.reach = 4.5;
    ray.slot = offhand_slot;
    bytes[20] = std::byte{67};
    bytes[38] = std::byte{45};
    bytes[77] = std::byte{18};
    bytes[79] = std::byte{1};
    check_bytes(ray, bytes);
    for (const auto index : {21, 38, 46, 54, 62, 66, 70, 78, 79, 80}) {
        auto bad = bytes;
        bad[index] = std::byte{255};
        require(!decode_tick_input(bad), "invalid dimension, slot, coordinates, angles, reach or flags");
    }
    bytes[79] = std::byte{0};
    require(!decode_tick_input(bytes), "survival reach in creative");
    const auto reject = [&](auto set) {
        auto copy = ray;
        set(copy);
        malformed(copy);
    };
    reject([](auto& r) { r.player = {}; });
    reject([](auto& r) { r.slot = 35; });
    reject([](auto& r) { r.slot = 46; });
    reject([](auto& r) { r.yaw = std::numeric_limits<float>::quiet_NaN(); });
    reject([](auto& r) { r.yaw = 361; });
    reject([](auto& r) { r.pitch = -91; });
    reject([](auto& r) { r.eye.x = world_border; });
    reject([](auto& r) { r.eye.z = -world_border - 1; });
    reject([](auto& r) { r.eye.y = 4099; });
    reject([](auto& r) { r.eye.y = -4097; });
    reject([](auto& r) { r.reach = 5; });
    reject([](auto& r) { r.hit = BlockHit{}; });
}

CIRCUIT_TEST("knot commands have no transient id and preserve the exact fence and interaction") {
    for (const std::uint8_t flags : {0, 1, 2, 4, 5}) {
        PlayerUseAnimal input{{7,19}, {}, 0, true, bool(flags & 1), {}, BlockPos{-2, 64, 18},
                              flags == 2, bool(flags & 4)};
        auto bytes = record(253, {7,0,0,0,0,0,0,0, 19,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,
                                  254,255,255,255, 64,0,0,0, 18,0,0,0, flags});
        TickInput one{1, {{1, input}}};
        require(encode_tick_input(one) == bytes && decode_tick_input(bytes) == one, "knot action and signed cell");
        for (std::size_t n = 46; n < bytes.size(); ++n)
            require(!decode_tick_input(std::span(bytes).first(n)), "truncated cell or action");
        bytes.back() = std::byte{3};
        require(!decode_tick_input(bytes), "punch is distinct from secondary use");
        bytes.back() = std::byte{8};
        require(!decode_tick_input(bytes), "reserved bit");
        input.target = {4};
        require(!valid_player_extension(input, DimensionId::overworld), "a body and a knot are mutually exclusive");
    }
}

CIRCUIT_TEST("automatic animal interaction keeps its own tag and exactly one target and hand") {
    for (std::uint8_t hand : {0, 1}) {
        const PlayerUseAnimal use{{7, 19}, {1}, hand, true};
        auto bytes = record(68, {7,0,0,0,0,0,0,0, 19,0,0,0,0,0,0,0, 1,0,0,0,0,0,0,0, hand});
        check_bytes(use, bytes);
        bytes[46] = std::byte{2};
        require(!decode_tick_input(bytes), "no third hand");
    }
    malformed(PlayerUseAnimal{{}, {1}, 0, true});
    malformed(PlayerUseAnimal{{7, 19}, {}, 0, true});
    malformed(PlayerUseAnimal{{7, 19}, {UINT64_MAX}, 0, true});
    malformed(PlayerUseAnimal{{7, 19}, {1}, 2, true});
}

CIRCUIT_TEST("animal feeding and bucket use have separate action tags with identical target and hand fields") {
    for (std::uint8_t hand : {0, 1}) {
        PlayerFeedAnimal feed{{7, 19}, {1}, hand};
        auto bytes = record(65, {7,0,0,0,0,0,0,0, 19,0,0,0,0,0,0,0, 1,0,0,0,0,0,0,0, hand});
        check_bytes(feed, bytes);
        bytes[20] = std::byte{64};
        check_bytes(PlayerUseAnimal{feed.player, feed.target, hand}, bytes);
        bytes[20] = std::byte{65};
        for (const auto index : {21, 46}) {
            auto invalid = bytes;
            invalid[index] = std::byte{255};
            require(!decode_tick_input(invalid), "bad dimension or hand");
        }
        for (auto fill : {std::byte{0}, std::byte{255}}) {
            auto invalid = bytes;
            std::fill(invalid.end() - 9, invalid.end() - 1, fill);
            require(!decode_tick_input(invalid), "reserved target");
        }
        std::fill(bytes.begin() + 22, bytes.begin() + 38, std::byte{});
        require(!decode_tick_input(bytes), "missing player");
    }
    malformed(PlayerFeedAnimal{{}, {1}});
    malformed(PlayerFeedAnimal{{7, 19}, {}});
    malformed(PlayerFeedAnimal{{7, 19}, {UINT64_MAX}});
    malformed(PlayerFeedAnimal{{7, 19}, {1}, 2});
}

CIRCUIT_TEST("animal use records the resolved entity and hand only in player histories") {
    for (std::uint8_t hand : {0, 1}) {
        PlayerUseAnimal command{{7, 19}, {0x1020304050607080ULL}, hand};
        auto bytes = record(64, {7,0,0,0,0,0,0,0, 19,0,0,0,0,0,0,0, 128,112,96,80,64,48,32,16, hand});
        check_bytes(command, bytes);
        bytes.back() = std::byte{2};
        require(!decode_tick_input(bytes), "invalid hand");
        bytes.back() = std::byte{hand};
        for (auto fill : {std::byte{0}, std::byte{255}}) {
            std::fill(bytes.end() - 9, bytes.end() - 1, fill);
            require(!decode_tick_input(bytes), "invalid simulation ID");
        }
        std::fill(bytes.begin() + 22, bytes.end(), std::byte{});
        bytes[38] = std::byte{1};
        require(!decode_tick_input(bytes), "invalid player");
    }
    malformed(PlayerUseAnimal{{7, 19}, {1}, 2});
    malformed(PlayerUseAnimal{{7, 19}, {0}});
    malformed(PlayerUseAnimal{{7, 19}, {UINT64_MAX}});
    malformed(PlayerUseAnimal{{}, {1}});
}

CIRCUIT_TEST("operator item summons distinguish zero counters and explicit counters from ordinary drops") {
    for (bool counters : {false, true}) {
        SpawnItem command{{}, {}, {1, 1}};
        if (counters) {
            command.pickup_delay = 10000;
            command.age = 101;
        }
        auto bytes = record(counters ? 22 : 3, {});
        bytes.resize(bytes.size() + 48);
        bytes.insert(bytes.end(), {std::byte{1}, std::byte{}, std::byte{1}});
        bytes.resize(bytes.size() + 6);
        if (counters) bytes.insert(bytes.end(), {std::byte{16}, std::byte{39}, std::byte{101}, std::byte{}, std::byte{}, std::byte{}});
        check_bytes(command, bytes);
        command.command_summon = true;
        bytes.at(20) = std::byte{63};
        if (!counters) bytes.resize(bytes.size() + 6);
        check_bytes(command, bytes);
        // Three double-precision components start at offset 46.
        command.velocity = {1., -1., 0.125};
        bytes[52] = bytes[60] = std::byte{0xf0};
        bytes[53] = bytes[69] = std::byte{0x3f};
        bytes[61] = std::byte{0xbf};
        bytes[68] = std::byte{0xc0};
        check_bytes(command, bytes);
        bytes[72] = std::byte{65};
        require(!decode_tick_input(bytes), "over the ordinary count bound");
        bytes[72] = std::byte{1};
        bytes[46] = std::byte{1};
        require(!decode_tick_input(bytes), "one bit above the launch bound");
        bytes[46] = std::byte{};
        bytes[53] = std::byte{0x7f};
        require(!decode_tick_input(bytes), "infinite launch");
        bytes[46] = std::byte{1};
        require(!decode_tick_input(bytes), "NaN launch");
        bytes[46] = bytes[52] = std::byte{};
        bytes[53] = std::byte{0x80};
        require(!decode_tick_input(bytes), "noncanonical negative zero");
        command.command_summon = false;
        command.velocity.x = -0.0;
        bytes[20] = counters ? std::byte{22} : std::byte{3};
        if (!counters) bytes.resize(bytes.size() - 6);
        check_bytes(command, bytes);
        command.velocity.x = 2.;
        bytes[53] = std::byte{0x40};
        check_bytes(command, bytes);
    }
    SpawnItem item{{}, {}, {1, 1}, 0, 0, true};
    const auto reject = [&](auto update) {
        auto changed = item;
        update(changed);
        malformed(changed);
    };
    reject([](auto& v) { v.stack.count = 0; });
    reject([](auto& v) { v.stack.count = 65; });
    reject([](auto& v) { v.stack.damage = 1; });
    reject([](auto& v) { v.velocity.x = std::nextafter(1., 2.); });
    reject([](auto& v) { v.velocity.y = std::nextafter(-1., -2.); });
    reject([](auto& v) { v.velocity.z = -0.; });
    reject([](auto& v) { v.velocity.z = std::numeric_limits<double>::quiet_NaN(); });
    reject([](auto& v) { v.velocity.x = std::numeric_limits<double>::infinity(); });
    reject([](auto& v) { v.position.x = std::numeric_limits<double>::infinity(); });
    reject([](auto& v) { v.pickup_delay = 32768; });
    reject([](auto& v) { v.age = 32768; });
    reject([](auto& v) { v.age = -32769; });
}

CIRCUIT_TEST("gravity-free item records share the command layout without changing historical drops") {
    for (bool timers : {false, true}) {
        SpawnItem item{{}, {1., -1., 0.125}, {1, 1}, 0, 0, true};
        if (timers) {
            item.pickup_delay = 32767;
            item.age = -32768;
        }
        auto bytes = record(63, {});
        bytes.resize(85);
        bytes[52] = bytes[60] = std::byte{0xf0};
        bytes[53] = bytes[69] = std::byte{0x3f};
        bytes[61] = std::byte{0xbf};
        bytes[68] = std::byte{0xc0};
        bytes[70] = bytes[72] = std::byte{1};
        if (timers) {
            bytes[79] = bytes[83] = bytes[84] = std::byte{0xff};
            bytes[80] = std::byte{0x7f};
            bytes[82] = std::byte{0x80};
        }
        check_bytes(item, bytes);
        const TickInput old{1, {{1, item}}};
        item.no_gravity = true;
        const TickInput input{1, {{1, item}}};
        bytes.at(20) = std::byte{70};
        require(encode_tick_input(input) == bytes && decode_tick_input(bytes) == input, "only the tag changes");
        require(encode_tick_input(input, {.max_bytes = 85}) == bytes &&
                encode_tick_input(input, {.max_bytes = 84}) == std::unexpected(ErrorCode::record_too_large),
                "both counters remain mandatory");
        for (std::size_t n = 0; n < bytes.size(); ++n)
            require(!decode_tick_input(std::span(bytes).first(n)), "truncated command");
        require(!decode_tick_input(bytes, {}, true, true, true, false) && !decode_tick_input(bytes, {}, false) &&
                !decode_tick_input(bytes, {}, true, false) && !decode_tick_input(bytes, {}, true, true, false),
                "earlier tick formats reject tag 70");
        const TickInput mixed{1, {{1, old.commands[0].body}, {2, item, DimensionId::the_end}, {3, old.commands[0].body}}};
        require(decode_tick_input(encode_tick_input(mixed)) == mixed, "neither direction shifts the next record");
        for (auto id : {"java-1.21.4", "java-1.21.8"}) {
            for (auto rules : {portal_rules, player_rules, identity_rules, (*BundleRegistry::select_for_simulation(id))->rules->id}) {
                const auto& bundle = **BundleRegistry::select_for_replay(id, rules);
                ReplayLog log{id, std::string(rules), 17, {input}, std::string(bundle.rules->block_registry)};
                if (rules != portal_rules) {
                    require(encode_replay(log) == std::unexpected(ErrorCode::rules_mismatch) &&
                            check_replay_rules(log, bundle) == std::unexpected(ErrorCode::unsupported) &&
                            !supports_extensions(mixed.commands, rules), "no older history can carry this command");
                    if (rules != player_rules) continue;
                }
                log.ticks = {old};
                auto expected = encode_replay(log).value();
                require(expected.at(4) == std::byte{25} && expected.at(expected.size() - bytes.size() + 20) == std::byte{63},
                        "both player histories retain the ordinary summon");
                expected[expected.size() - bytes.size() + 20] = std::byte{70};
                log.ticks = {input};
                if (rules == portal_rules) {
                    require(encode_replay(log) == expected && decode_replay(expected) == log, "v15 retains tag 70");
                } else {
                    require(decode_replay(expected) == std::unexpected(ErrorCode::rules_mismatch),
                            "changing only the tag cannot smuggle a new input into an older history");
                }
            }
        }
        bytes[72] = std::byte{65};
        require(!decode_tick_input(bytes), "stack size validation is shared with tag 63");
        bytes[72] = std::byte{1};
        bytes[46] = std::byte{1};
        require(!decode_tick_input(bytes), "out-of-range launch is still invalid");
        bytes[46] = std::byte{};
        bytes[80] = std::byte{0x80};
        require(!decode_tick_input(bytes), "out-of-range pickup delay");
        bytes[80] = std::byte{};
        bytes.push_back(std::byte{1});
        require(!decode_tick_input(bytes), "there is no extra gravity byte");
        item.command_summon = false;
        malformed(item);
    }
}

CIRCUIT_TEST("gravity-free item summons require the exact portal rules for execution") {
    const SpawnItem item{{}, {}, {1, 1}, 0, 0, true, true};
    const TickInput input{1, {{1, item}}};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const ReplayLog log{id, std::string(portal_rules), 17, {input}, std::string(bundle.rules->block_registry)};
        require(decode_replay(encode_replay(log).value()) == log, "explicit gravity flag round trip");
        require(supports_extensions(input.commands, portal_rules) && check_replay_rules(log, bundle).has_value() &&
                !supports_extensions(input.commands, "circuit-reference-rules-v15-extra"), "only the exact rule ID");
    }
}

CIRCUIT_TEST("reserved command placement reuses direct set bytes and the optional generation") {
    const std::array<std::optional<Generation>, 4> generations{
        std::nullopt, Generation{0}, Generation{0x08070605}, Generation{UINT32_MAX}};
    for (auto generation : generations) {
        const SetBlock direct{{-1, 2, 3}, 0x04030201, generation};
        auto placed = direct;
        placed.command_placement = true;
        require(!player_extension(direct) && player_extension(placed) && direct != placed, "only explicit placement needs a player history");
        auto bytes = record(0, {255,255,255,255, 2,0,0,0, 3,0,0,0, 1,2,3,4, 0});
        const auto flag = bytes.size() - 1;
        if (generation) {
            bytes.at(flag) = std::byte{1};
            for (unsigned shift = 0; shift < 32; shift += 8)
                bytes.push_back(static_cast<std::byte>((generation->value >> shift) & 255));
        }
        check_bytes(direct, bytes);
        bytes.at(20) = std::byte{62};
        check_bytes(placed, bytes);
        const TickInput mixed{1, {{1, direct}, {2, placed, DimensionId::the_end}, {3, direct}}};
        require(decode_tick_input(encode_tick_input(mixed)) == mixed, "a placement cannot shift the next record");
        for (auto tag : {std::byte{0}, std::byte{62}}) {
            bytes.at(20) = tag;
            bytes.at(flag) = std::byte{2};
            require(!decode_tick_input(bytes), "the generation marker must be boolean");
            bytes.at(flag) = generation ? std::byte{0} : std::byte{1};
            require(!decode_tick_input(bytes), "missing generation or trailing generation bytes");
        }
    }
}

CIRCUIT_TEST("reserved animal inputs require a finite position and the matching signed timer") {
    const SpawnAnimal first{AnimalSpecies::chicken, {1, 0, -2}, -1, 2, -3};
    const auto chicken = record(59, {1, 0,0,0,0,0,0,240,63, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,192,
                                    255,255,255,255, 2,0,0,0, 1, 253,255,255,255});
    check_bytes(first, chicken);
    for (auto species : {AnimalSpecies::cow, AnimalSpecies::sheep}) {
        auto data = chicken;
        data.at(22) = static_cast<std::byte>(species);
        require(!decode_tick_input(data), "non-chicken with a timer");
        data.erase(data.end() - 4, data.end());
        data.back() = std::byte{};
        check_bytes(SpawnAnimal{species, first.position, first.age, first.in_love}, data);
        data.at(22) = std::byte{1};
        require(!decode_tick_input(data), "chicken without timer");
        malformed(SpawnAnimal{species, {}, 0, 0, 0});
    }
    malformed(SpawnAnimal{AnimalSpecies::chicken, {}});
    malformed(SpawnAnimal{});
    auto bad = first;
    bad.position.y = std::numeric_limits<double>::infinity();
    malformed(bad);
    bad.position = {world_border, 0, 0};
    malformed(bad);
    for (const auto index : {22U, 55U}) {
        auto damaged = chicken;
        damaged.at(index) = std::byte{255};
        require(!decode_tick_input(damaged), "unknown species or non-boolean presence");
    }
}

CIRCUIT_TEST("reserved wear streams retain zero and preserve legacy use break and spare tags") {
    PlayerUse use;
    use.player = {1, 2};
    use.slot = 36;
    use.survival = true;
    PlayerBreak mine{{1,2}, {}, true};
    auto clicked = record(25, {1,0,0,0,0,0,0,0, 2,0,0,0,0,0,0,0, 36, 0,0,0,0, 0,0,0,0, 0,0,0,0,
                               0,2,2,0,1,0,0, 0,0,0,63, 0,0,0,63, 0,0,0,63, 0,0,0,0});
    auto broken = record(8, {1,0,0,0,0,0,0,0, 2,0,0,0,0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0, 1,36});
    check_bytes(use, clicked);
    check_bytes(mine, broken);
    use.spared = mine.spared = true;
    clicked.at(20) = std::byte{47};
    broken.at(20) = std::byte{46};
    check_bytes(use, clicked);
    check_bytes(mine, broken);
    use.wear_stream = mine.wear_stream = 0;
    malformed(use);
    malformed(mine);
    use.spared = mine.spared = false;
    clicked.at(20) = std::byte{60};
    broken.at(20) = std::byte{61};
    for (const std::uint64_t value : std::array<std::uint64_t, 3>{0, 0x0807060504030201ULL, UINT64_MAX}) {
        use.wear_stream = mine.wear_stream = value;
        auto a = clicked;
        auto b = broken;
        for (unsigned shift = 0; shift < 64; shift += 8) {
            const auto octet = static_cast<std::byte>((value >> shift) & 255);
            a.push_back(octet);
            b.push_back(octet);
        }
        check_bytes(use, a);
        check_bytes(mine, b);
    }
    use.yaw = std::numeric_limits<float>::quiet_NaN();
    malformed(use);
    use.wear_stream.reset();
    const auto legacy = encode_tick_input({1, {{1, use}}});
    require(!decode_tick_input(legacy), "legacy malformed angles still reach the reader");
}

CIRCUIT_TEST("firework launch intent is distinct from ordinary block use even with zero wear seed") {
    PlayerUse use;
    use.player = {1, 2};
    use.slot = 36;
    use.survival = true;
    use.reach = 1;
    use.launch_only = true;
    const auto plain = record(105, {1,0,0,0,0,0,0,0, 2,0,0,0,0,0,0,0, 36, 0,0,0,0, 0,0,0,0, 0,0,0,0,
                                    0,2,2,0,1,1,0, 0,0,0,63, 0,0,0,63, 0,0,0,63, 0,0,0,0});
    for (bool cooling : {false, true}) for (bool stream : {false, true}) {
        use.cooling = cooling;
        use.wear_stream = stream ? std::optional<std::uint64_t>{0} : std::nullopt;
        auto bytes = plain;
        bytes.push_back(std::byte((stream ? 1 : 0) | (cooling ? 2 : 0)));
        if (stream) bytes.resize(bytes.size() + 8);
        const TickInput one{1, {{1, use}}};
        require(player_extension(use) && encode_tick_input(one) == bytes && decode_tick_input(bytes) == one,
                "launch intent, optional wear seed and cooling round trip together");
        require(!decode_tick_input(bytes, {}, true, true, true, false), "no launch in historical tick records");
        for (std::size_t i = plain.size(); i < bytes.size(); ++i)
            require(!decode_tick_input(std::span{bytes}.first(i)), "truncated flags or wear stream");
        auto broken = bytes;
        broken[plain.size()] |= std::byte{4};
        require(!decode_tick_input(broken), "reserved launch flag");
        broken = bytes;
        broken[38] = std::byte{35};
        require(!decode_tick_input(broken), "only the hotbar or offhand can launch");
        for (auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& current = **BundleRegistry::select_for_replay(version, portal_rules);
            ReplayLog log{version, std::string(portal_rules), 17, {one}, std::string(current.rules->block_registry)};
            require(decode_replay(encode_replay(log).value()) == log && check_replay_rules(log, current), "v15");
            log.rules_id = player_rules;
            const auto& earlier = **BundleRegistry::select_for_replay(version, player_rules);
            require(encode_replay(log) == std::unexpected(ErrorCode::rules_mismatch) &&
                    check_replay_rules(log, earlier) == std::unexpected(ErrorCode::unsupported), "no downgrade");
        }
    }
    use.wear_stream.reset();
    use.cooling = false;
    use.spared = true;
    malformed(use);
    use.spared = false;
    use.player = {};
    malformed(use);
}

CIRCUIT_TEST("played horn tag 147 binds a player and an equipped hand") {
    for (std::uint8_t slot : {36, 44, 45}) {
        TickInput sample{1, {{1, PlayerHorn{{3, 7}, slot}}}};
        auto bytes = encode_tick_input(sample);
        require(bytes.at(20) == std::byte{147} && decode_tick_input(bytes) == sample, "horn");
        require(!decode_tick_input(bytes, {}, true, true, true, false), "old rule set");
        bytes.back() = std::byte{46};
        require(!decode_tick_input(bytes), "cursor");
        bytes.pop_back();
        require(!decode_tick_input(bytes), "missing hand");
    }
    malformed(PlayerHorn{{}, hotbar_first});
    malformed(PlayerHorn{{3, 7}, 20});
}

CIRCUIT_TEST("sign interactions and the four submitted lines have separate v15 records") {
    PlayerUse use{};
    use.player = {73, 48};
    use.slot = hotbar_first;
    use.reach = 3;
    for (bool placing : {false, true}) {
        use.sign_only = !placing;
        use.place_sign_only = placing;
        TickInput sample{1, {{1, use}}};
        auto bytes = encode_tick_input(sample);
        require(bytes[20] == std::byte{145} && bytes.back() == std::byte(placing ? 4 : 0) &&
                decode_tick_input(bytes) == sample, "sign operation");
        require(!decode_tick_input(bytes, {}, true, true, true, false), "v14 rejects the sign operation");
        bytes.back() |= std::byte{8};
        require(!decode_tick_input(bytes), "reserved sign flag");
    }
    use.sign_only = true;
    malformed(use);
    PlayerSignUpdate update{{9, 12}, {11, -61, 3}, true, {"uno", "", "three", "four"}};
    TickInput input{1, {{1, update}}};
    auto bytes = encode_tick_input(input);
    require(bytes[20] == std::byte{146} && decode_tick_input(bytes) == input, "four lines");
    require(!decode_tick_input(bytes, {}, true, true, true, false), "no sign data in old records");
    bytes.pop_back();
    require(!decode_tick_input(bytes), "partial sign");
    update.lines[0].assign(385, 'x');
    malformed(update);
    update.lines[0].assign(1, char(0xc0));
    malformed(update);
}

CIRCUIT_TEST("scaffolding tag 141 accepts only the ordinary restricted flags") {
    PlayerUse use{};
    use.player = {7, 9};
    use.slot = hotbar_first;
    use.reach = 3;
    use.face = Direction::up;
    use.survival = true;
    use.sponge_only = true;
    auto expected = encode_tick_input(TickInput{1, {{1, use}}});
    auto tag = std::ranges::find(expected, std::byte{137});
    require(tag != expected.end(), "sponge control");
    use.scaffold_only = true;
    malformed(use);
    use.sponge_only = false;
    const TickInput input{1, {{1, use}}};
    *tag = std::byte{141};
    require(encode_tick_input(input) == expected && decode_tick_input(expected) == input, "the operation is explicit");
    require(!decode_tick_input(expected, {}, true, true, true, false), "v14 rejects the new operation");
    for (bool sneaking : {false, true}) {
        use.sneaking = sneaking;
        for (bool inside : {false, true}) {
            use.scaffold_inside = inside;
            TickInput sample{1, {{1, use}}};
            auto encoded = encode_tick_input(sample);
            require(encoded.back() == std::byte(inside ? 4 : 0) && decode_tick_input(encoded) == sample,
                    "the client inside bit is independent of the secondary action");
            require(!decode_tick_input(encoded, {}, true, true, true, false), "no inside bit on old rules");
            encoded.back() |= std::byte{8};
            require(!decode_tick_input(encoded), "other flags reserved");
        }
    }
    use.scaffold_only = false;
    malformed(use);
    use.sponge_only = true;
    malformed(use);
}

CIRCUIT_TEST("restricted placement 167 pins one item without changing older block inputs") {
    PlayerUse use{};
    use.player = {18, 22};
    use.slot = offhand_slot;
    use.face = Direction::up;
    use.horizontal = Direction::west;
    use.reach = use.free = 3;
    use.survival = true;
    use.wear_stream = 0x1020304;
    use.cooling = true;
    use.launch_only = true;
    const auto firework = encode_tick_input(TickInput{1, {{1, use}}});
    require(firework.at(20) == std::byte{105}, "preexisting restricted hand tag");
    use.place_item = 0x121;
    malformed(use);
    use.launch_only = false;
    auto bytes = firework;
    bytes[20] = std::byte{167};
    bytes.insert(bytes.end(), {std::byte{0x21}, std::byte{1}});
    const TickInput one{1, {{1, use}}};
    require(encode_tick_input(one) == bytes && decode_tick_input(bytes) == one,
            "a nonzero little endian item id follows the wear stream");
    require(!decode_tick_input(bytes, {}, true, true, true, false), "old rules decline restricted placement");
    auto bad = bytes;
    bad[bad.size() - 11] |= std::byte{4};
    require(!decode_tick_input(bad), "the reserved bit cannot borrow another action");
    bad = bytes;
    bad.back() = bad[bad.size() - 2] = std::byte{};
    require(!decode_tick_input(bad), "no unbound item");
    bytes.pop_back();
    require(!decode_tick_input(bytes), "item id is required in full");
    use.cooling = false;
    use.wear_stream.reset();
    use.slot = hotbar_first;
    use.mount_bell_only = true;
    malformed(use);
    use.mount_bell_only = false;
    use.place_item = 0;
    auto unrestricted = encode_tick_input(TickInput{1, {{1, use}}});
    require(unrestricted.at(20) != std::byte{167}, "normal uses keep the original encoding");
}

CIRCUIT_TEST("campfire insertion and placement use tag 140 with a distinct placement bit") {
    for (bool mounting : {false, true}) {
        PlayerUse use{};
        use.player = {9, 7};
        use.slot = offhand_slot;
        use.face = Direction::west;
        use.reach = 3;
        use.survival = true;
        use.ring_bell_only = !mounting;
        use.mount_bell_only = mounting;
        auto expected = encode_tick_input(TickInput{1, {{1, use}}});
        auto tag = std::ranges::find(expected, std::byte{138});
        require(tag != expected.end() && expected.back() == (mounting ? std::byte{4} : std::byte{}),
                "the existing bell flag stays independent");
        use.cook_only = !mounting;
        use.place_campfire_only = mounting;
        malformed(use);
        use.ring_bell_only = use.mount_bell_only = false;
        const TickInput input{1, {{1, use}}};
        const auto encoded = encode_tick_input(input);
        *tag = std::byte{140};
        require(encoded == expected && decode_tick_input(encoded) == input, "the two action forms are distinct");
        require(!decode_tick_input(encoded, {}, true, true, true, false), "old rules cannot accept this tag");
        expected.back() |= std::byte{8};
        require(!decode_tick_input(expected), "no other high flags");
        use.cook_only = use.place_campfire_only = true;
        malformed(use);
    }
}

CIRCUIT_TEST("sponge and bell inputs 137 and 138 preserve the older restricted use payload") {
    for (int kind : {0, 1, 2}) {
        PlayerUse use{};
        use.player = {8, 7};
        use.slot = hotbar_first;
        use.face = Direction::west;
        use.reach = 3;
        use.survival = true;
        use.cooling = true;
        use.decorated_pot_only = true;
        auto expected = encode_tick_input(TickInput{1, {{1, use}}});
        use.sponge_only = kind == 0;
        use.ring_bell_only = kind == 1;
        use.mount_bell_only = kind == 2;
        malformed(use);
        use.decorated_pot_only = false;
        const TickInput input{1, {{1, use}}};
        const auto encoded = encode_tick_input(input);
        auto tag = std::ranges::find(expected, std::byte{134});
        require(tag != expected.end() && expected.back() == std::byte{2}, "the control carries its cooldown bit");
        expected.back() |= kind == 2 ? std::byte{4} : std::byte{};
        *tag = kind == 0 ? std::byte{137} : std::byte{138};
        require(encoded == expected && decode_tick_input(encoded) == input, "distinct intended actions");
        require(!decode_tick_input(encoded, {}, true, true, true, false), "old reader rejects both tags");
        expected.back() |= kind == 0 ? std::byte{4} : std::byte{8};
        require(!decode_tick_input(expected), "reject reserved flag bits");
        use.sponge_only = use.mount_bell_only = true;
        malformed(use);
    }
}

CIRCUIT_TEST("decorated pot use has its own v15 replay tag and cannot request a second action") {
    PlayerUse use;
    use.player = {5, 9};
    use.slot = offhand_slot;
    use.face = Direction::west;
    use.reach = 3;
    use.survival = true;
    use.wear_stream = 0;
    use.tripwire_only = true;
    auto expected = encode_tick_input(TickInput{1, {{1, use}}});
    use.decorated_pot_only = true;
    malformed(use);
    use.tripwire_only = false;
    const TickInput input{1, {{1, use}}};
    auto encoded = encode_tick_input(input);
    const auto tag = std::ranges::find(expected, std::byte{133});
    require(tag != expected.end(), "tripwire tag");
    *tag = std::byte{134};
    require(encoded == expected && decode_tick_input(encoded) == input, "only the tag changes");
    require(!decode_tick_input(encoded, {}, true, true, true, false), "old replay rejects decorated pot use");
    encoded.pop_back();
    require(!decode_tick_input(encoded), "truncated decorated pot use");
    use.flower_pot_only = true;
    malformed(use);
    use.flower_pot_only = false;
    use.launch_only = true;
    malformed(use);
}

CIRCUIT_TEST("tripwire placement has an exclusive v15 discriminant and the restricted use payload") {
    PlayerUse use;
    use.player = {5, 9};
    use.slot = offhand_slot;
    use.face = Direction::west;
    use.reach = 3;
    use.survival = true;
    use.wear_stream = 0;
    use.flower_pot_only = true;
    auto expected = encode_tick_input(TickInput{1, {{1, use}}});
    use.tripwire_only = true;
    malformed(use);
    use.flower_pot_only = false;
    const TickInput input{1, {{1, use}}};
    auto encoded = encode_tick_input(input);
    const auto tag = std::ranges::find(expected, std::byte{132});
    require(tag != expected.end(), "flower pot tag");
    *tag = std::byte{133};
    require(encoded == expected && decode_tick_input(encoded) == input, "only the tag changes");
    require(!decode_tick_input(encoded, {}, true, true, true, false), "old replay cannot wrap a wire placement");
    encoded.pop_back();
    require(!decode_tick_input(encoded), "truncated tripwire placement");
    use.jukebox_only = true;
    malformed(use);
    use.jukebox_only = false;
    use.launch_only = true;
    malformed(use);
}

CIRCUIT_TEST("flower pot replay 132 excludes launch and jukebox flags and leaves tag 129 unchanged") {
    PlayerUse use;
    use.player = {3, 5};
    use.slot = offhand_slot;
    use.survival = true;
    use.jukebox_only = true;
    use.cooling = true;
    use.wear_stream = 0;
    const auto music = encode_tick_input(TickInput{1, {{1, use}}});
    use.flower_pot_only = true;
    malformed(use);
    use.jukebox_only = false;
    const TickInput input{1, {{1, use}}};
    auto encoded = encode_tick_input(input);
    auto expected = music;
    auto tag = std::ranges::find(expected, std::byte{129});
    require(tag != expected.end(), "jukebox discriminant");
    *tag = std::byte{132};
    require(encoded == expected && decode_tick_input(encoded) == input, "only the discriminant changes");
    require(!decode_tick_input(encoded, {}, true, true, true, false), "old encoding excludes pot intent");
    encoded.pop_back();
    require(!decode_tick_input(encoded), "truncated wear stream");
    use.launch_only = true;
    malformed(use);
}

CIRCUIT_TEST("restricted jukebox use keeps the exact hand, cooling and optional stream") {
    PlayerUse use;
    use.player = {1, 2};
    use.slot = 36;
    use.survival = true;
    use.reach = 1;
    use.jukebox_only = true;
    const auto plain = record(129, {1,0,0,0,0,0,0,0, 2,0,0,0,0,0,0,0, 36, 0,0,0,0, 0,0,0,0, 0,0,0,0,
                                    0,2,2,0,1,1,0, 0,0,0,63, 0,0,0,63, 0,0,0,63, 0,0,0,0});
    for (bool cooling : {false, true}) for (bool stream : {false, true}) {
        use.cooling = cooling;
        use.wear_stream = stream ? std::optional<std::uint64_t>{0} : std::nullopt;
        auto bytes = plain;
        bytes.push_back(std::byte((stream ? 1 : 0) | (cooling ? 2 : 0)));
        if (stream) bytes.resize(bytes.size() + 8);
        const TickInput one{1, {{1, use}}};
        require(player_extension(use) && encode_tick_input(one) == bytes && decode_tick_input(bytes) == one,
                "jukebox call intent, optional wear seed and cooling round trip together");
        require(!decode_tick_input(bytes, {}, true, true, true, false), "no jukebox call in historical tick records");
        for (std::size_t i = plain.size(); i < bytes.size(); ++i)
            require(!decode_tick_input(std::span{bytes}.first(i)), "truncated flags or wear stream");
        auto broken = bytes;
        broken[plain.size()] |= std::byte{4};
        require(!decode_tick_input(broken), "reserved jukebox call flag");
        broken = bytes;
        broken[38] = std::byte{35};
        require(!decode_tick_input(broken), "only the hotbar or offhand can interact");
        for (auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& current = **BundleRegistry::select_for_replay(version, portal_rules);
            ReplayLog log{version, std::string(portal_rules), 17, {one}, std::string(current.rules->block_registry)};
            require(decode_replay(encode_replay(log).value()) == log && check_replay_rules(log, current), "v15");
            log.rules_id = player_rules;
            const auto& earlier = **BundleRegistry::select_for_replay(version, player_rules);
            require(encode_replay(log) == std::unexpected(ErrorCode::rules_mismatch) &&
                    check_replay_rules(log, earlier) == std::unexpected(ErrorCode::unsupported), "no downgrade");
        }
    }
    use.wear_stream.reset();
    use.cooling = false;
    use.launch_only = true;
    malformed(use);
    use.launch_only = false;
    use.spared = true;
    malformed(use);
    use.spared = false;
    use.player = {};
    malformed(use);
}

CIRCUIT_TEST("shared cooldown block inputs retain the old use and wear tags and require the current player rules") {
    PlayerUse use;
    use.player = {1, 2};
    use.slot = 36;
    use.survival = true;
    auto plain = record(25, {1,0,0,0,0,0,0,0, 2,0,0,0,0,0,0,0, 36, 0,0,0,0, 0,0,0,0, 0,0,0,0,
                             0,2,2,0,1,0,0, 0,0,0,63, 0,0,0,63, 0,0,0,63, 0,0,0,0});
    check_bytes(use, plain);
    use.spared = true;
    plain[20] = std::byte{47};
    check_bytes(use, plain);
    use.cooling = true;
    malformed(use);
    use.spared = false;
    for (auto stream : std::array<std::optional<std::uint64_t>, 3>{std::nullopt, 0, UINT64_MAX}) {
        use.wear_stream = stream;
        auto bytes = plain;
        bytes[20] = std::byte{99};
        bytes.push_back(static_cast<std::byte>(stream.has_value()));
        if (stream) {
            for (unsigned shift = 0; shift < 64; shift += 8)
                bytes.push_back(static_cast<std::byte>((*stream >> shift) & 255));
            auto old = bytes;
            old[20] = std::byte{60};
            old.erase(old.begin() + plain.size());
            auto ordinary = use;
            ordinary.cooling = false;
            check_bytes(ordinary, old);
        }
        const TickInput one{1, {{1, use}}};
        require(player_extension(use) && encode_tick_input(one) == bytes && decode_tick_input(bytes) == one,
                "cooldown and optional stream survive independently");
        require(!decode_tick_input(bytes, {}, true, true, true, false), "no extension in old tick records");
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& current = **BundleRegistry::select_for_replay(version, portal_rules);
            ReplayLog log{version, std::string(portal_rules), 17, {one}, std::string(current.rules->block_registry)};
            const auto encoded = encode_replay(log).value();
            require(decode_replay(encoded) == log && check_replay_rules(log, current), "current player history");
            log.rules_id = player_rules;
            const auto& earlier = **BundleRegistry::select_for_replay(version, player_rules);
            require(encode_replay(log) == std::unexpected(ErrorCode::rules_mismatch) &&
                    check_replay_rules(log, earlier) == std::unexpected(ErrorCode::unsupported), "no downgrade");
        }
        auto invalid = bytes;
        invalid[plain.size()] = std::byte{2};
        require(!decode_tick_input(invalid), "wear presence must be boolean");
        invalid = bytes;
        invalid[38] = std::byte{35};
        require(!decode_tick_input(invalid), "not a hand");
        bytes.pop_back();
        require(!decode_tick_input(bytes), "missing presence or truncated stream");
    }
    use.slot = 46;
    malformed(use);
    use.slot = 45;
    use.player = {};
    malformed(use);
}

CIRCUIT_TEST("sneak release uses a distinct player tag with the original UUID payload") {
    constexpr PlayerKey player{7, 19};
    auto bytes = record(66, {7,0,0,0,0,0,0,0, 19,0,0,0,0,0,0,0});
    check_bytes(PlayerSneak{player, false}, bytes);
    bytes.at(20) = std::byte{58};
    const TickInput press{1, {{1, PlayerSneak{player}}}};
    require(press == TickInput{1, {{1, PlayerSneak{player, true}}}} &&
            encode_tick_input(press) == bytes && decode_tick_input(bytes) == press, "tag 58 still presses");
    std::fill(bytes.begin() + 22, bytes.end(), std::byte{});
    require(decode_tick_input(bytes) == TickInput{1, {{1, PlayerSneak{}}}}, "preserve legacy zero-key decoding");
    bytes.at(20) = std::byte{66};
    require(!decode_tick_input(bytes), "tag 66 needs a player");
    malformed(PlayerSneak{{}, false});
    CommandQueue queue;
    require(!queue.admit(PlayerSneak{player, false}, static_cast<DimensionId>(255)) && queue.next_admission() == 1,
            "invalid dimension cannot consume an admission");
}

CIRCUIT_TEST("a portal history is distinct before it records a single entity or interaction") {
    static_assert(!has_player_rules(identity_rules));
    static_assert(has_player_rules(player_rules) && has_player_rules(portal_rules));
    static_assert(persistent_rules(portal_rules) && player_rules != portal_rules);
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& legacy = **BundleRegistry::select_for_simulation(id);
        const auto& players = **BundleRegistry::select_for_replay(id, player_rules);
        const auto& travel = **BundleRegistry::select_for_replay(id, portal_rules);
        require(travel.rules->id == portal_rules && players.rules->id == player_rules &&
                !persistent_rules(legacy.rules->id), "selecting one history cannot mutate the other variants");
        require(travel.protocol == legacy.protocol && travel.data_version == legacy.data_version &&
                travel.rules->block_registry == players.rules->block_registry, "retain the same content revision");
        const auto history = [&](const VersionBundle& b) {
            return ReplayLog{id, std::string(b.rules->id), 41, {{1, {}}}, std::string(b.rules->block_registry)};
        };
        const auto a = history(players), b = history(travel);
        const auto first = encode_replay(a).value(), second = encode_replay(b).value();
        require(first != second && first.at(4) == std::byte{25} && second.at(4) == std::byte{25},
                "identical contents use the same wire layout with distinct identities");
        require(decode_replay(first) == a && decode_replay(second) == b && check_replay_rules(b, travel).has_value(),
                "retain both distinct replay headers");
        require(check_replay_rules(a, travel) == std::unexpected(ErrorCode::rules_mismatch) &&
                check_replay_rules(b, players) == std::unexpected(ErrorCode::rules_mismatch),
                "do not reinterpret an ordinary tick under the other rule set");
        require(!BundleRegistry::select_for_replay(id, "circuit-reference-rules-v15-extra"),
                "only the complete id selects the new rules");
    }
}

CIRCUIT_TEST("admission preflight checks the whole batch before a session changes state") {
    CommandQueue queue(2);
    const auto& view = queue;
    require(view.can_admit(2) && !view.can_admit(3) && !view.can_admit(SIZE_MAX) &&
            view.size() == 0 && view.next_admission() == 1, "checking a batch must not reserve slots or IDs");
    require(queue.admit(SetDayTime{18}) == 1 && !view.can_admit(2) && view.can_admit(1) &&
            queue.admit(SetDayTime{23}) == 2 && !view.can_admit(1) && view.can_admit(0),
            "a pending command counts against subsequent checks");
    require(queue.cancel(1) && view.can_admit(1) && !view.can_admit(2) && view.next_admission() == 3,
            "cancellation frees one slot without returning a used ID");
    require(queue.drain().size() == 1 && view.can_admit(2), "draining restores capacity");

    CommandQueue edge(4, UINT64_MAX - 1);
    require(edge.can_admit(1) && !edge.can_admit(2) && edge.admit(SetDayTime{9}) == UINT64_MAX - 1 &&
            edge.cancel(UINT64_MAX - 1) && !edge.can_admit(1) && edge.can_admit(0) &&
            edge.admit(SetDayTime{10}) == std::unexpected(ErrorCode::counter_overflow),
            "unused capacity cannot extend an exhausted ID sequence");
    require(!CommandQueue(0).can_admit(1), "an empty queue may have no capacity");
}
} // namespace
