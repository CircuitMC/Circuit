// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/contracts/version.hpp>
#include <algorithm>
#include <limits>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("bow releases record the hand, charge, aim and random stream in their own v15 tag") {
    constexpr PlayerKey owner{45, 678};
    const PlayerBow shot{owner, offhand_slot, 65535, -360.f, 90.f, UINT64_MAX};
    CommandQueue q;
    for (const auto& bad : {PlayerBow{{}, 36}, PlayerBow{owner, 35}, PlayerBow{owner, 46},
                            PlayerBow{owner, 36, 0, 361}, PlayerBow{owner, 36, 1, 0, -91},
                            PlayerBow{owner, 37, 20, std::numeric_limits<float>::quiet_NaN()},
                            PlayerBow{owner, 37, 20, 0, std::numeric_limits<float>::infinity()}})
        require(!q.admit(bad), "reject invalid bow release before admission");
    require(!q.admit(shot, static_cast<DimensionId>(255)) && q.admit(shot, DimensionId::the_nether) == 1,
            "only a valid level allocates an admission");
    TickInput tick{1, q.drain()};
    auto bytes = encode_tick_input(tick);
    require(bytes.size() == 57 && bytes.at(20) == std::byte{85} && bytes.at(38) == std::byte{45} &&
            decode_tick_input(bytes) == tick, "fixed-width bow release");
    const auto original = bytes;
    for (std::size_t n = 0; n < original.size(); ++n)
        require(!decode_tick_input(std::span(original).first(n)), "no partial shot");
    bytes[38] = std::byte{35};
    require(!decode_tick_input(bytes), "inventory slot outside both hands");
    auto old = original;
    old[20] = std::byte{84};
    require(!decode_tick_input(old), "not a forced mode record");
    tick.commands.emplace_back(2, PlayerBow{owner, hotbar_first, 0, 0, -90, 0}, DimensionId::the_end);
    for (auto release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(release, portal_rules);
        ReplayLog log{release, std::string(portal_rules), 0, {tick}, std::string(b.rules->block_registry)};
        require(decode_replay(encode_replay(log).value()) == log, "both release bundles");
        log.rules_id = player_rules;
        require(!encode_replay(log) && !supports_extensions(tick.commands, player_rules), "legacy history rejects the release");
    }
}

CIRCUIT_TEST("a shield held up against arrows is a single tick input with an explicit slot") {
    constexpr PlayerKey target{345, 678};
    CommandQueue queue;
    for (const auto bad : {PlayerShield{{}, 36}, PlayerShield{target, 35}, PlayerShield{target, 46}})
        require(!queue.admit(bad), "only a hand can block a projectile");
    const PlayerShield guard{target, offhand_slot};
    require(!queue.admit(guard, static_cast<DimensionId>(255)) && queue.admit(guard) == 1, "valid input");
    const TickInput tick{1, queue.drain()};
    auto bytes = encode_tick_input(tick);
    require(bytes.size() == 39 && bytes[20] == std::byte{86} && bytes[38] == std::byte{45} &&
            decode_tick_input(bytes) == tick, "compact slot and owner");
    for (std::size_t n = 0; n < bytes.size(); ++n)
        require(!decode_tick_input(std::span(bytes).first(n)), "no partial guard");
    bytes[38] = std::byte{46};
    require(!decode_tick_input(bytes), "only hands");
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(id, portal_rules);
        ReplayLog log{id, std::string(portal_rules), 0, {tick}, std::string(b.rules->block_registry)};
        require(decode_replay(encode_replay(log).value()) == log, "both releases");
        log.rules_id = player_rules;
        require(!encode_replay(log) && !supports_extensions(tick.commands, player_rules), "preserve older histories");
    }
}

CIRCUIT_TEST("a thrown snowball retains its own aim and replay stream even beside a bow release") {
    constexpr PlayerKey owner{87, 47};
    const PlayerSnowball shot{owner, offhand_slot, 360.f, -90.f, UINT64_MAX};
    CommandQueue queue;
    for (const auto& bad : {PlayerSnowball{{}, 36}, PlayerSnowball{owner, 35}, PlayerSnowball{owner, 46},
                            PlayerSnowball{owner, 36, -361}, PlayerSnowball{owner, 36, 45, 91},
                            PlayerSnowball{owner, 38, std::numeric_limits<float>::quiet_NaN()},
                            PlayerSnowball{owner, 36, 0, std::numeric_limits<float>::infinity()}})
        require(!queue.admit(bad), "reject invalid aim, hand or owner");
    require(!queue.admit(shot, static_cast<DimensionId>(255)) && queue.admit(shot, DimensionId::the_end) == 1,
            "invalid commands do not allocate admissions");
    TickInput tick{1, queue.drain()};
    auto bytes = encode_tick_input(tick);
    require(bytes.size() == 55 && bytes[20] == std::byte{91} && bytes[38] == std::byte{45} &&
            decode_tick_input(bytes) == tick, "distinct hand and stream without bow charge");
    for (std::size_t n = 0; n < bytes.size(); ++n)
        require(!decode_tick_input(std::span(bytes).first(n)), "no truncated throw");
    auto bad = bytes;
    bad[38] = std::byte{9};
    require(!decode_tick_input(bad), "inventory slot is not a hand");
    bad = bytes;
    bad[20] = std::byte{85};
    require(!decode_tick_input(bad), "never a shorter bow record");
    require(!supports_extensions(tick.commands, player_rules), "reject a lone throw under legacy rules");
    for (auto release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(release, player_rules);
        ReplayLog old{release, std::string(player_rules), 0, {tick}, std::string(b.rules->block_registry)};
        const auto invalid = encode_replay(old);
        require(!invalid && invalid.error() == ErrorCode::rules_mismatch, "a lone throw cannot enter an older replay");
    }
    tick.commands.emplace_back(2, PlayerBow{owner, hotbar_first, 8, 45, 30, 123}, DimensionId::the_nether);
    tick.commands.emplace_back(3, PlayerSnowball{owner, hotbar_first, -360, 90, 0}, DimensionId::overworld);
    for (auto release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(release, portal_rules);
        ReplayLog log{release, std::string(portal_rules), 0, {tick}, std::string(b.rules->block_registry)};
        require(decode_replay(encode_replay(log).value()) == log, "mixed projectile replay");
        log.rules_id = player_rules;
        require(!encode_replay(log), "v15 inputs only");
    }
}

CIRCUIT_TEST("the thrown egg replay tag changes only the action while preserving the entire aim record") {
    const PlayerKey player{321, 123};
    const PlayerEgg egg{player, 36, -18.f, 76.f, 1234567890123456789ull};
    CommandQueue commands;
    for (const auto& bad : {PlayerEgg{{}, 36}, PlayerEgg{player, 46}, PlayerEgg{player, 35},
                            PlayerEgg{player, 36, 361}, PlayerEgg{player, 45, 33, -91},
                            PlayerEgg{player, 36, std::numeric_limits<float>::infinity()}})
        require(!commands.admit(bad), "no malformed egg launches");
    require(commands.admit(egg, DimensionId::the_nether) == 1, "first valid throw");
    TickInput input{1, commands.drain()};
    auto encoded = encode_tick_input(input);
    require(encoded.size() == 55 && encoded[20] == std::byte{92} && decode_tick_input(encoded) == input, "egg identity");
    for (std::size_t n = 0; n < encoded.size(); ++n)
        require(!decode_tick_input(std::span(encoded).first(n)), "egg stream is never optional");
    auto snow = input;
    snow.commands[0].body = PlayerSnowball{player, egg.slot, egg.yaw, egg.pitch, egg.stream};
    encoded[20] = std::byte{91};
    require(encode_tick_input(snow) == encoded && decode_tick_input(encoded) == snow, "old snowball frame stays unchanged");
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        ReplayLog log{version, std::string(portal_rules), 0, {input}, std::string(bundle.rules->block_registry)};
        require(decode_replay(encode_replay(log).value()) == log, "egg history");
        log.rules_id = player_rules;
        require(!encode_replay(log) && !supports_extensions(input.commands, player_rules), "extension requires v15");
    }
}

CIRCUIT_TEST("experience bottle replay keeps all aim bits and identifies v15 launches independently of eggs") {
    constexpr PlayerKey key{413, 224};
    const PlayerBottle bottle{key, offhand_slot, -360.f, 90.f, UINT64_MAX};
    CommandQueue q;
    for (const auto& bad : {PlayerBottle{{}, 36}, PlayerBottle{key, 35}, PlayerBottle{key, 46},
                            PlayerBottle{key, 36, -361}, PlayerBottle{key, 36, 0, 91},
                            PlayerBottle{key, 36, std::numeric_limits<float>::quiet_NaN()}})
        require(!q.admit(bad), "malformed launch rejected before assigning an admission");
    require(q.admit(bottle, DimensionId::the_end) == 1, "offhand at both angle limits");
    TickInput frame{1, q.drain()};
    auto bytes = encode_tick_input(frame);
    require(bytes.size() == 55 && bytes[20] == std::byte{93} && bytes[38] == std::byte{45} &&
            decode_tick_input(bytes) == frame, "bottle identity, dimension and stream");
    for (std::size_t n = 0; n < bytes.size(); ++n)
        require(!decode_tick_input(std::span(bytes).first(n)), "truncated bottle action");
    bytes[38] = std::byte{46};
    require(!decode_tick_input(bytes), "invalid hand on disk");
    bytes[38] = std::byte{45};
    auto old = frame;
    old.commands[0].body = PlayerEgg{key, bottle.slot, bottle.yaw, bottle.pitch, bottle.stream};
    bytes[20] = std::byte{92};
    require(encode_tick_input(old) == bytes && decode_tick_input(bytes) == old, "prior tag keeps its wire image");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        ReplayLog log{version, std::string(portal_rules), 0, {frame}, std::string(bundle.rules->block_registry)};
        require(decode_replay(encode_replay(log).value()) == log, "bottle replay");
        log.rules_id = player_rules;
        require(!encode_replay(log) && !supports_extensions(frame.commands, player_rules), "no bottle before v15");
    }
}

CIRCUIT_TEST("ender pearl throws replay the accepted hand and aim with their own v15 action") {
    constexpr PlayerKey key{91, 333};
    const PlayerPearl use{key, 36, 77.25f, -89.5f, UINT64_MAX};
    CommandQueue q;
    for (const auto& bad : {PlayerPearl{{}, 36}, PlayerPearl{key, 35}, PlayerPearl{key, 46},
                            PlayerPearl{key, 45, 361}, PlayerPearl{key, 36, 0, -91},
                            PlayerPearl{key, 45, 0, std::numeric_limits<float>::quiet_NaN()}})
        require(!q.admit(bad), "require an owner, active hand and valid angles");
    require(q.admit(use, DimensionId::the_nether) == 1, "bad throws did not spend admissions");
    TickInput frame{1, q.drain()};
    auto bytes = encode_tick_input(frame);
    require(bytes.size() == 55 && bytes[20] == std::byte{94} && decode_tick_input(bytes) == frame, "pearl action");
    for (std::size_t n = 0; n < bytes.size(); ++n)
        require(!decode_tick_input(std::span(bytes).first(n)), "reject truncated launches");
    bytes[38] = std::byte{0};
    require(!decode_tick_input(bytes), "bad hand in replay");
    bytes[38] = std::byte{36};
    auto previous = frame;
    previous.commands.front().body = PlayerBottle{key, use.slot, use.yaw, use.pitch, use.stream};
    bytes[20] = std::byte{93};
    require(encode_tick_input(previous) == bytes && decode_tick_input(bytes) == previous, "bottle encoding is unchanged");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        ReplayLog log{version, std::string(portal_rules), 13, {frame}, std::string(bundle.rules->block_registry)};
        require(decode_replay(encode_replay(log).value()) == log, "pearl and stream survive replay");
        log.rules_id = player_rules;
        require(!encode_replay(log) && !supports_extensions(frame.commands, player_rules), "a v15 input only");
    }
}

CIRCUIT_TEST("splash potion input has a distinct v15 replay tag and leaves other launches unchanged") {
    const PlayerKey actor{101, 727};
    CommandQueue queue;
    for (const auto& invalid : {PlayerSplash{{}, 36}, PlayerSplash{actor, 35}, PlayerSplash{actor, 46},
                                PlayerSplash{actor, 45, -361}, PlayerSplash{actor, 36, 30, 91},
                                PlayerSplash{actor, 36, std::numeric_limits<float>::infinity()}})
        require(!queue.admit(invalid), "invalid aim or hand");
    const PlayerSplash use{actor, 45, -22.5f, 61.75f, UINT64_MAX};
    require(queue.admit(use, DimensionId::the_end) == 1, "first accepted throw");
    const TickInput frame{1, queue.drain()};
    auto bytes = encode_tick_input(frame);
    require(bytes.size() == 55 && bytes[20] == std::byte{97} && decode_tick_input(bytes) == frame,
            "retain offhand, end dimension, aim and random stream");
    for (std::size_t n = 0; n < bytes.size(); ++n)
        require(!decode_tick_input(std::span(bytes).first(n)), "incomplete launch");
    bytes[38] = std::byte{46};
    require(!decode_tick_input(bytes), "invalid saved hand");
    bytes[38] = std::byte{45};
    bytes[20] = std::byte{94};
    auto old = frame;
    old.commands.front().body = PlayerPearl{actor, use.slot, use.yaw, use.pitch, use.stream};
    require(encode_tick_input(old) == bytes && decode_tick_input(bytes) == old, "unchanged pearl layout");
    for (auto release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(release, portal_rules);
        ReplayLog log{release, std::string(portal_rules), 1, {frame}, std::string(bundle.rules->block_registry)};
        require(decode_replay(encode_replay(log).value()) == log, "both release histories accept the throw");
        log.rules_id = player_rules;
        require(!supports_extensions(frame.commands, player_rules) && !encode_replay(log), "reject before v15");
    }
}


CIRCUIT_TEST("crossbow replay distinguishes a completed charge from firing and preserves the bow tag") {
    constexpr PlayerKey user{31, 403};
    CommandQueue q;
    for (const auto& invalid : {PlayerCrossbow{{}, 36}, PlayerCrossbow{user, 35}, PlayerCrossbow{user, 46},
                                PlayerCrossbow{user, 44, 10, 361}, PlayerCrossbow{user, 36, 0, 0, -91},
                                PlayerCrossbow{user, 36, 1, std::numeric_limits<float>::quiet_NaN()},
                                PlayerCrossbow{user, 36, 0, 0, std::numeric_limits<float>::infinity()}})
        require(!q.admit(invalid), "reject invalid crossbow hand or aim before admission");
    const PlayerCrossbow load{user, offhand_slot, 65535, 360, -90, UINT64_MAX};
    require(!q.admit(load, static_cast<DimensionId>(255)) && q.admit(load, DimensionId::the_nether) == 1,
            "only an admissible level spends an admission");
    TickInput tick{1, q.drain()};
    auto bytes = encode_tick_input(tick);
    require(bytes.size() == 57 && bytes[20] == std::byte{104} && bytes[38] == std::byte{45} &&
            decode_tick_input(bytes) == tick, "dedicated crossbow opcode");
    for (std::size_t n = 0; n < bytes.size(); ++n)
        require(!decode_tick_input(std::span(bytes).first(n)), "no partial weapon input");
    bytes[20] = std::byte{85};
    const auto prior = decode_tick_input(bytes).value();
    require(circuit::contracts::get<PlayerBow>(prior.commands.at(0).body) ==
            PlayerBow{user, offhand_slot, 65535, 360, -90, UINT64_MAX}, "ordinary bow layout is unchanged");
    bytes[20] = std::byte{104};
    bytes[38] = std::byte{35};
    require(!decode_tick_input(bytes), "recheck crossbow hand on decode");
    tick.commands.emplace_back(2, PlayerCrossbow{user, hotbar_first, 0, -180, 45, 123}, DimensionId::the_end);
    for (auto release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(release, portal_rules);
        ReplayLog log{release, std::string(portal_rules), 19, {tick}, std::string(b.rules->block_registry)};
        require(decode_replay(encode_replay(log).value()) == log, "both release histories retain charge and shot");
        log.rules_id = player_rules;
        require(!encode_replay(log) && !supports_extensions(tick.commands, player_rules), "reject under older rules");
    }
}

CIRCUIT_TEST("a frozen player spin tick replays on its original level with an independent player identity") {
    constexpr PlayerKey user{45, 911};
    CommandQueue q;
    require(!q.admit(PlayerSpinTick{}) && !q.admit(PlayerSpinTick{user}, static_cast<DimensionId>(255)),
            "a spin tick needs a player and an active dimension");
    require(q.admit(PlayerSpinTick{user}, DimensionId::the_nether) == 1, "admission after rejection");
    TickInput input{1, q.drain()};
    auto bytes = encode_tick_input(input);
    require(bytes.size() == 38 && bytes.at(20) == std::byte{109} && decode_tick_input(bytes) == input,
            "the spin tick carries only the player after the command header");
    for (std::size_t n = 0; n < bytes.size(); ++n)
        require(!decode_tick_input(std::span(bytes).first(n)), "reject truncated spin tick");
    std::fill(bytes.begin() + 22, bytes.end(), std::byte{});
    require(!decode_tick_input(bytes), "reject a missing player");
    input.commands.emplace_back(2, PlayerTrident{user, offhand_slot, 18, 180, -15, 5}, DimensionId::overworld);
    input.commands.emplace_back(3, PlayerSpinTick{user}, DimensionId::overworld);
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(game, portal_rules);
        ReplayLog log{game, std::string(portal_rules), 9, {input}, std::string(b.rules->block_registry)};
        require(decode_replay(encode_replay(log).value()) == log, "tag 109 stays distinct from tag 108");
        auto& list = log.ticks.front().commands;
        list.erase(list.begin() + 1, list.end());
        log.rules_id = player_rules;
        require(!encode_replay(log), "older rules cannot represent a frozen spin tick");
    }
}

CIRCUIT_TEST("trident release preserves both hands, held duration and stream independently of other weapons") {
    constexpr PlayerKey user{45, 911};
    CommandQueue q;
    for (const auto& bad : {PlayerTrident{{}, hotbar_first}, PlayerTrident{user, 35}, PlayerTrident{user, 46},
                            PlayerTrident{user, 44, 10, -361}, PlayerTrident{user, 36, 10, 0, 91},
                            PlayerTrident{user, 36, 0, std::numeric_limits<float>::quiet_NaN()}})
        require(!q.admit(bad), "invalid release cannot consume an admission");
    const PlayerTrident release{user, offhand_slot, 65535, -360, 90, UINT64_MAX};
    require(!q.admit(release, static_cast<DimensionId>(255)) && q.admit(release, DimensionId::the_end) == 1,
            "admit a valid held input after a rejected level");
    TickInput input{1, q.drain()};
    auto bytes = encode_tick_input(input);
    require(bytes.size() == 57 && bytes.at(20) == std::byte{108} && decode_tick_input(bytes) == input,
            "one complete versioned trident input");
    for (std::size_t n = 0; n < bytes.size(); ++n)
        require(!decode_tick_input(std::span(bytes).first(n)), "reject truncated spear records");
    bytes[38] = std::byte{46};
    require(!decode_tick_input(bytes), "check hand after decoding");
    input.commands.emplace_back(2, PlayerTrident{user, hotbar_first, 9, 180, -45, 0}, DimensionId::overworld);
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(game, portal_rules);
        ReplayLog log{game, std::string(portal_rules), 9, {input}, std::string(b.rules->block_registry)};
        require(decode_replay(encode_replay(log).value()) == log, "preserve early release and a zero stream");
        log.rules_id = player_rules;
        require(!encode_replay(log), "older rules cannot represent a trident launch");
    }
}

CIRCUIT_TEST("a frozen player turn is distinct from a spin and cannot be imported under old avatar rules") {
    constexpr PlayerKey key{33, 17};
    CommandQueue queue;
    require(!queue.admit(PlayerFrozenTick{}) && !queue.admit(PlayerFrozenTick{key}, static_cast<DimensionId>(255)),
            "reject an anonymous turn or an absent level");
    require(queue.admit(PlayerFrozenTick{key}, DimensionId::overworld) == 1, "valid frozen clock");
    TickInput input{1, queue.drain()};
    auto bytes = encode_tick_input(input);
    require(bytes.size() == 38 && bytes.at(20) == std::byte{117} && decode_tick_input(bytes) == input,
            "one 128-bit player identity, with ordering supplied by admission");
    for (std::size_t n = 0; n < bytes.size(); ++n)
        require(!decode_tick_input(std::span(bytes).first(n)), "reject truncated player turn");
    std::fill(bytes.begin() + 22, bytes.end(), std::byte{});
    require(!decode_tick_input(bytes), "reject a missing player");
    input.commands.emplace_back(2, PlayerSpinTick{key}, DimensionId::overworld);
    input.commands.emplace_back(3, PlayerFrozenTick{key}, DimensionId::overworld);
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(game, portal_rules);
        ReplayLog log{game, std::string(portal_rules), 9, {input}, std::string(b.rules->block_registry)};
        require(decode_replay(encode_replay(log).value()) == log, "two turns and one spin retain their admission order");
        log.rules_id = player_rules;
        require(!encode_replay(log), "the early rule set has no persisted player clock");
    }
}
} // namespace
