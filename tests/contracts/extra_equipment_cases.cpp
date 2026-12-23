// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/contracts/version.hpp>
#include <cstring>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("command transports distinguish raw rotation, facing and relative player movement") {
    using Mode = PlayerTransport::Mode;
    constexpr PlayerKey actor{1, 5};
    const PlayerTransport::Look look{{5, 71, .5}, {1, 7}, true};
    for (const auto& move : {PlayerTransport{actor, Mode::teleport, {.5, 70, .5}, -180, -91, 7},
                             PlayerTransport{actor, Mode::teleport, {-1, 50, .5}, 0, 0, 24, look},
                             PlayerTransport{actor, Mode::face, {}, 35, 65, 0, look},
                             PlayerTransport{actor, Mode::rotate, {}, 390, 120}}) {
        TickInput input{1, {{1, move, DimensionId::the_nether}}};
        auto bytes = encode_tick_input(input);
        require(bytes.at(20) == std::byte{208} && decode_tick_input(bytes) == input &&
                supports_extensions(input.commands, portal_rules, "java-1.21.4") &&
                supports_extensions(input.commands, portal_rules, "java-1.21.8") &&
                !supports_extensions(input.commands, player_rules, "java-1.21.8"), "v15 movement journal");
        for (std::size_t n = 0; n < bytes.size(); ++n)
            require(!decode_tick_input(std::span(bytes).first(n)), "truncated motion");
        // Tag, dimension, player key, operation, position and two angles precede the flags.
        constexpr auto flag_offset = 20 + 1 + 1 + 16 + 1 + 24 + 8;
        bytes.at(flag_offset) |= std::byte{128};
        require(!decode_tick_input(bytes), "reserved motion flag");
    }
    require(!PlayerTransport{actor, Mode::face}.valid() &&
            !PlayerTransport{actor, Mode::rotate, {1, 0, 0}}.valid() &&
            !PlayerTransport{actor, Mode::teleport, {}, 180}.valid(), "mode-specific fields");
}

CIRCUIT_TEST("shared spawn overrides are overworld-only v15 inputs with a canonical yaw") {
    constexpr SetWorldSpawn home{{-17, 600, 33}, -180};
    TickInput input{1, {{1, home, DimensionId::overworld}}};
    auto bytes = encode_tick_input(input);
    require(bytes.at(20) == std::byte{203} && decode_tick_input(bytes) == input &&
            supports_extensions(input.commands, portal_rules, "java-1.21.4") &&
            supports_extensions(input.commands, portal_rules, "java-1.21.8") &&
            !supports_extensions(input.commands, player_rules, "java-1.21.8"), "one shared location");
    for (std::size_t n = 0; n < bytes.size(); ++n)
        require(!decode_tick_input(std::span(bytes).first(n)), "truncated spawn point");
    for (const float bad : {-0.f, -181.f, 180.f}) {
        input.commands.front().body = SetWorldSpawn{home.position, bad};
        require(encode_tick_input(input, {}) == std::unexpected(ErrorCode::malformed_record), "no noncanonical angle");
        auto forged = bytes;
        std::memcpy(&forged.at(forged.size() - sizeof(bad)), &bad, sizeof(bad));
        require(!decode_tick_input(forged), "nor in a record");
    }
    input.commands.front().body = home;
    input.commands.front().dimension = DimensionId::the_end;
    require(encode_tick_input(input, {}) == std::unexpected(ErrorCode::malformed_record), "cannot set a level-local spawn");
    bytes.at(21) = static_cast<std::byte>(DimensionId::the_end);
    require(!decode_tick_input(bytes), "nor from a record");
}

CIRCUIT_TEST("forced game modes require an enabled overworld command interpreter") {
    for (const bool force : {false, true}) {
        TickInput tick{1, {{1, SetCommandBlocks{true, force}, DimensionId::overworld}}};
        const auto bytes = encode_tick_input(tick);
        require(bytes.at(20) == (force ? std::byte{202} : std::byte{168}) &&
                decode_tick_input(bytes) == tick, "distinct switch tags");
        require(!valid_player_extension(tick.commands.front().body, DimensionId::the_end), "global switch");
        tick.commands.front().body = SetCommandBlocks{false, force};
        require(encode_tick_input(tick, {}).has_value() == !force, "no orphan mode override");
        auto forged = bytes;
        forged.back() = std::byte{}; // enabled
        require(decode_tick_input(forged).has_value() == !force, "nor in a record");
    }
}

CIRCUIT_TEST("dispenser equipment keeps the old inventory and hand tags distinct from the extra slots") {
    constexpr PlayerKey key{83, 9};
    const auto verify = [](auto body, std::byte original, std::byte extension) {
        TickInput tick{1, {{1, body, DimensionId::the_end}}};
        auto bytes = encode_tick_input(tick);
        require(bytes.at(20) == original && decode_tick_input(bytes) == tick, "unaltered old tag");
        body.extra = true;
        tick.commands.front().body = body;
        bytes[20] = extension;
        require(encode_tick_input(tick) == bytes && decode_tick_input(bytes) == tick, "only the tag changes");
        for (std::size_t n = 0; n < bytes.size(); ++n)
            require(!decode_tick_input(std::span(bytes).first(n)), "truncated extra slot input");
        require(supports_extensions(tick.commands, portal_rules, "java-1.21.8") &&
                !supports_extensions(tick.commands, player_rules, "java-1.21.8") &&
                !supports_extensions(tick.commands, portal_rules, "java-1.21.4"), "only v15 and protocol 772");
    };
    for (unsigned i = 0; i < 256; ++i) {
        SetPlayerSlot set{key, static_cast<std::uint8_t>(i), {}};
        require(valid_player_extension(set, DimensionId::overworld), "legacy slot is checked during execution");
        set.extra = true;
        require(valid_player_extension(set, DimensionId::overworld) == (i == 106 || i == 107), "separate slot range");
    }
    for (unsigned i = 0; i < 256; ++i) {
        SetPlayerSlot set{key, static_cast<std::uint8_t>(i), {}, false, true};
        const bool legal = i >= ender_first && i < ender_first + ender_slots;
        require(valid_player_extension(set, DimensionId::the_end) == legal, "personal storage has a disjoint range");
        if (legal) {
            TickInput tick{1, {{1, set, DimensionId::the_end}}};
            auto bytes = encode_tick_input(tick);
            require(bytes.at(20) == std::byte{198} && decode_tick_input(bytes) == tick &&
                    supports_extensions(tick.commands, portal_rules, "java-1.21.4") &&
                    supports_extensions(tick.commands, portal_rules, "java-1.21.8") &&
                    !supports_extensions(tick.commands, player_rules, "java-1.21.8"), "two v15 profiles");
            bytes.at(20) = std::byte{127};
            require(!decode_tick_input(bytes), "not an equipment command");
        }
        set.extra = true;
        require(!valid_player_extension(set, DimensionId::the_end), "cannot name two ranges");
    }
    verify(SetPlayerSlot{key, 106, {}}, std::byte{10}, std::byte{127});
    verify(SetPlayerSlot{key, 107, {1, 2}}, std::byte{10}, std::byte{127});
    PlayerUseItem use{key, 36, {.5, 30, -4}, 180, 0, 4.5, true, {}, true};
    verify(use, std::byte{67}, std::byte{128});
    use.extra = true;
    use.trace_view = false;
    require(!valid_player_extension(use, DimensionId::the_end), "a live eye is required");
    use.trace_view = true;
    use.fish_bucket = true;
    require(!valid_player_extension(use, DimensionId::the_end), "bucket and equipment are mutually exclusive");
}

CIRCUIT_TEST("a loot frame encodes its origin, absent source, recipients and ordered callbacks") {
    StoredPlacement body{};
    body.from = body.to = {4, 8, -2};
    auto& grant = body.loot.emplace();
    grant.mode = LootGrant::Mode::give;
    grant.recipients.push_back({8, 7});
    grant.tables.push_back("lab:gift");
    body.return_only = true;
    TickInput input{3, {{4, body, DimensionId::the_end}}};
    auto bytes = encode_tick_input(input);
    require(bytes.at(20) == std::byte{199} && decode_tick_input(bytes) == input &&
            !grant.valid() && grant.valid(true), "no implicit player on the standalone grant path");
    bytes.pop_back();
    require(!decode_tick_input(bytes), "destination count is mandatory");
    body.state = 1;
    require(!body.valid(DimensionId::the_end), "cannot combine a block action with a loot action");
    body.state = 0;
    grant.mode = LootGrant::Mode::reward;
    require(!body.valid(DimensionId::the_end), "advancement delivery requires the original player");
}


CIRCUIT_TEST("a stored summon admits a single typed spawn in its own dimension") {
    constexpr auto level = DimensionId::overworld;
    StoredPlacement job;
    job.from = job.to = {7, 8, 2};
    job.return_only = true;
    const SummonEntity actor{"minecraft:minecart", {7.5, 8., 2.5}, {}};
    require(!job.summon.assign({1, actor, level}) && !job.summon.assign({0, RemoveEntity{1}, level}) &&
            !job.summon.assign({0, job, level}), "forbid an admission, unrelated action or nested destination");
    require(job.summon.assign({0, actor, level}) && job.valid(level) && !job.valid(DimensionId::the_end),
            "the inner request has no independent execution context");
    TickInput input{1, {{1, job, level}}};
    auto bytes = encode_tick_input(input);
    require(bytes.at(20) == std::byte{209} && decode_tick_input(bytes) == input, "stored actor history");
    constexpr auto child = 20 + 2 + 12;
    bytes.at(child) = std::byte{1};
    require(!decode_tick_input(bytes), "a child cannot claim a separate admission");
    bytes.at(child) = std::byte{};
    bytes.at(child + 8) = std::byte{209};
    require(!decode_tick_input(bytes), "reject a nested stored summon before reading children");
}


CIRCUIT_TEST("selector results bind each kill target to one identity and level") {
    StoredPlacement job;
    job.return_only = true;
    job.actors = {{{5}, 1, 2, DimensionId::the_nether}, {{}, 2, 2, DimensionId::overworld},
                {{}, 2, 3, DimensionId::the_end}, {{7}, 8, 9, DimensionId::the_end}};
    const auto level = DimensionId::overworld;
    require(job.valid(level) && job.work() == 4, "the visit charge covers both kinds of targets");
    TickInput input{1, {{1, job, level}}};
    auto bytes = encode_tick_input(input);
    require(bytes.at(20) == std::byte{210} && decode_tick_input(bytes) == input, "bound victim history");
    constexpr auto first = 20 + 2 + 12 + 2;
    auto bad = bytes;
    bad.at(first + 24) = std::byte{3};
    require(!decode_tick_input(bad), "invalid target dimension");
    bad = bytes;
    bad.at(first + 3 * 25) = std::byte{5};
    require(!decode_tick_input(bad), "a distinct UUID cannot repeat an entity key");
    bad = bytes;
    bad.at(first + 2 * 25 + 16) = std::byte{2};
    require(!decode_tick_input(bad), "a player cannot be repeated in another dimension");
    job.actors.back().high = job.actors.back().low = 0;
    require(!job.valid(level), "no wildcard identity");
}


CIRCUIT_TEST("actor effects have their own unambiguous receipt and canonical clear operation") {
    const auto level = DimensionId::the_end;
    StoredPlacement job;
    job.return_only = true;
    job.effect = ActorEffect{5, 0, 1, true};
    require(!job.valid(level), "the operation requires a recipient");
    job.actors = {{{9}, 2, 3, level}};
    TickInput input{1, {{1, job, level}}};
    auto bytes = encode_tick_input(input);
    require(bytes.at(20) == std::byte{211} && decode_tick_input(bytes) == input, "live effect receipt");
    constexpr auto hidden = 20 + 2 + 12 + 2 + 25 + 2 + 4;
    bytes.at(hidden) = std::byte{2};
    require(!decode_tick_input(bytes), "noncanonical visibility");
    job.effect = ActorEffect{ActorEffect::clear_all};
    require(job.valid(level), "clear all");
    job.effect->duration = 1;
    require(!job.valid(level), "no wildcard grants");
    job.effect = ActorEffect{6, 0, 1000001};
    require(!job.valid(level), "instant effect durations are tick counts");
}

CIRCUIT_TEST("team edits own names, use a distinct replay tag and reject unrecognized options") {
    TeamWrite rule{TeamWrite::Action::friendly_fire, "amber", {}, {}, 1};
    TickInput input{1, {{1, ScoreMutation{rule}, DimensionId::overworld}}};
    auto bytes = encode_tick_input(input);
    require(bytes.at(20) == std::byte{212} && decode_tick_input(bytes) == input, "team receipt");
    bytes.at(22) = std::byte{255};
    require(!decode_tick_input(bytes), "bad operation");
    rule.option = 2;
    require(!rule.valid(), "noncanonical boolean");
    rule.action = TeamWrite::Action::join;
    rule.option = 0;
    rule.member = "@a";
    require(!rule.valid(), "selectors must be resolved first");
}
} // namespace
