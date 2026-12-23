// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/contracts/version.hpp>
#include <algorithm>
#include <limits>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

SummonEntity egg() {
    SummonEntity summon{"minecraft:egg", {}, {}};
    auto& shot = summon.projectile.emplace();
    shot.item = {443, 1};
    shot.yaw = -0.f;
    shot.pitch = 1.f;
    shot.launched = shot.left_owner = true;
    shot.tags = {"xy", "zz"};
    return summon;
}

TickInput tick(const SummonEntity& body) {
    return {1, {{1, body}}};
}

CIRCUIT_TEST("directional tags 159 to 161, 190 to 191 and 251 reject switched kinds, foreign launch fields and reserved flags") {
    for (unsigned id : {159u, 160u, 161u, 190u, 191u, 251u}) {
        SummonEntity shot{id == 190 ? "minecraft:wind_charge" :
                          id == 191 ? "minecraft:breeze_wind_charge" :
                          id == 251 ? "minecraft:llama_spit" :
                          id == 159 ? "minecraft:dragon_fireball" :
                          id == 160 ? "minecraft:small_fireball" : "minecraft:fireball", {.5, 72., .5}, {0., -.5, 0.}};
        auto& data = shot.projectile.emplace();
        data.tags = {"north", "hot"};
        data.yaw = -0.f;
        data.left_owner = true;
        if (id == 160 || id == 161) data.item = {485, 1};
        auto& f = data.directional.emplace();
        f.owner_high = 0xabcd;
        f.owner_low = UINT64_MAX;
        f.acceleration = id == 251 ? 0. : -.1;
        f.fire = -15;
        f.invulnerable = f.glowing = true;
        if (id == 161) f.power = 3;
        auto bytes = encode_tick_input(tick(shot));
        require(bytes.at(20) == static_cast<std::byte>(id) && decode_tick_input(bytes) == tick(shot) &&
                encode_tick_input(*decode_tick_input(bytes)) == bytes, "independent launch and separation bits");
        auto switched = bytes;
        switched.at(20) = id == 159 ? std::byte{160} : std::byte{159};
        require(!decode_tick_input(switched), "the tag agrees with the type");
        bytes.at(bytes.size() - (id == 161 ? 2 : 1)) |= std::byte{16};
        require(!decode_tick_input(bytes), "unassigned bit");
        f.power = 9;
        require(!encode_tick_input(tick(shot), {}), "unsupported explosion");
        f.power = 0;
        data.flight.emplace();
        require(!encode_tick_input(tick(shot), {}), "no arrow flight alongside acceleration");
    }
}

CIRCUIT_TEST("skull and bullet escapes preserve charge and course without sharing fields") {
    for (bool skull : {false, true}) {
        SummonEntity command{skull ? "minecraft:wither_skull" : "minecraft:shulker_bullet", {.5, 76., .5}, {}};
        auto& launch = command.projectile.emplace().directional.emplace();
        launch.owner_high = 87;
        if (skull) launch.power = 1;
        else {
            launch.acceleration = 0.;
            launch.guidance = {{12, 44}, {.1, 0., -.8}, 18, 3};
        }
        auto bytes = encode_tick_input(tick(command));
        require(bytes.at(20) == std::byte{255} && bytes.at(21) == (skull ? std::byte{13} : std::byte{14}) &&
                bytes.at(22) == std::byte{1} && decode_tick_input(bytes) == tick(command), "escape and payload");
        bytes.at(21) = skull ? std::byte{14} : std::byte{13};
        require(!decode_tick_input(bytes), "projectile tags cannot be swapped");
        launch.guidance.direction = 7;
        require(!encode_tick_input(tick(command), {}), "reject inconsistent guidance");
    }
}

CIRCUIT_TEST("crystal tag 149 carries an optional beam and excludes historical projectile fields") {
    SummonEntity gem{"minecraft:end_crystal", {.5, 76., .5}, {}};
    gem.crystal = CrystalSummon{BlockPos{-14, 43, 99}, -0.f, 5.f, false, true};
    auto bytes = encode_tick_input(tick(gem));
    require(bytes.at(20) == std::byte{149} && bytes.at(bytes.size() - 13) == std::byte{6} &&
            decode_tick_input(bytes) == tick(gem) && encode_tick_input(*decode_tick_input(bytes)) == bytes,
            "signed yaw and beam target survive replay");
    bytes.at(bytes.size() - 13) = std::byte{14};
    require(!decode_tick_input(bytes), "reserved crystal bit");
    gem.crystal->beam.reset();
    const auto compact = encode_tick_input(tick(gem));
    require(compact.size() + 12 == bytes.size() && decode_tick_input(compact) == tick(gem), "beam absent");
    gem.projectile = egg().projectile;
    require(!encode_tick_input(tick(gem), {}), "projectile data on a crystal");
    gem.projectile.reset();
    gem.crystal->pitch = 91;
    require(!encode_tick_input(tick(gem), {}), "unrepresentable pitch");
}

CIRCUIT_TEST("projectile tag 110 records item, separation, signed angles and ordered strings independently of tags 23 and 31") {
    const auto input = tick(egg());
    auto expected = std::vector<std::byte>(112);
    expected[0] = expected[8] = expected[12] = std::byte{1};
    expected[20] = std::byte{110};
    expected[22] = std::byte{13};
    std::size_t offset = 23;
    for (char ch : std::string_view("minecraft:egg")) expected[offset++] = static_cast<std::byte>(ch);
    expected[87] = expected[90] = std::byte{128};
    expected[91] = std::byte{63};
    expected[92] = std::byte{6};
    expected[93] = std::byte{187};
    expected[94] = expected[95] = std::byte{1};
    expected[102] = expected[104] = expected[108] = std::byte{2};
    expected[106] = std::byte{120};
    expected[107] = std::byte{121};
    expected[110] = expected[111] = std::byte{122};
    const auto bytes = encode_tick_input(input);
    require(bytes == expected && decode_tick_input(bytes) == input &&
            encode_tick_input(*decode_tick_input(bytes)) == expected, "stable launch bytes");
    require(encode_tick_input(input, {.max_bytes = bytes.size()}) == bytes &&
            encode_tick_input(input, {.max_bytes = bytes.size() - 1}) == std::unexpected(ErrorCode::record_too_large),
            "both passes include the complete ordered tag list");
    for (std::size_t i = 0; i < bytes.size(); ++i)
        require(!decode_tick_input(std::span(bytes).first(i)), "a truncated launch is malformed");
    require(!decode_tick_input(bytes, {}, false) && !decode_tick_input(bytes, {}, true, false) &&
            !decode_tick_input(bytes, {}, true, true, false) && !decode_tick_input(bytes, {}, true, true, true, false),
            "only the current encoding accepts tag 110");
    for (auto [place, value] : {std::pair{20, 23}, {20, 31}, {92, 16}, {92, 8}, {95, 2}, {103, 5}, {106, 255}}) {
        auto bad = bytes;
        bad.at(place) = static_cast<std::byte>(value);
        require(!decode_tick_input(bad), "reject conflicting lengths, flags, UTF-8 and duplicate representations");
    }
    auto bad = bytes;
    bad[110] = bad[106];
    bad[111] = bad[107];
    require(!decode_tick_input(bad), "a repeated tag cannot be silently erased");
    auto old = egg();
    old.projectile.reset();
    old.type = "minecraft:snowball";
    const auto legacy = encode_tick_input(tick(old));
    require(legacy.at(20) == std::byte{23} && legacy.size() == 97 && decode_tick_input(legacy) == tick(old),
            "unextended snowball remains a tag 23 record");
    old.type = "minecraft:experience_orb";
    old.value = 31;
    const auto orb = encode_tick_input(tick(old));
    require(orb.at(20) == std::byte{31} && decode_tick_input(orb) == tick(old), "historical experience orb");
}

CIRCUIT_TEST("ownerless launch admission checks the rule set, item release, timer defaults and numeric ranges") {
    const auto reject = [](auto change) {
        auto body = egg();
        change(body);
        CommandQueue queue;
        require(queue.admit(body) == std::unexpected(ErrorCode::invalid_argument) && queue.next_admission() == 1 &&
                encode_tick_input(tick(body), {}) == std::unexpected(ErrorCode::malformed_record), "no partial admission");
    };
    reject([](auto& x) { x.projectile->tags.emplace_back("zz"); });
    reject([](auto& x) { x.projectile->item.count = 2; });
    reject([](auto& x) { x.projectile->item = {}; });
    auto departed = egg();
    departed.projectile->launched = false;
    const auto early = tick(departed);
    const auto encoded = encode_tick_input(early);
    require(encoded.at(92) == std::byte{4} && decode_tick_input(encoded) == early,
            "both official summons retain an explicit LeftOwner without HasBeenShot");
    reject([](auto& x) { x.projectile->pitch = 91.f; });
    reject([](auto& x) { x.projectile->yaw = std::numeric_limits<float>::quiet_NaN(); });
    reject([](auto& x) { x.velocity.x = 65; });
    reject([](auto& x) { x.position.z = world_border; });
    reject([](auto& x) { x.type = "minecraft:experience_orb"; });
    reject([](auto& x) { ++x.fuse; });
    reject([](auto& x) { ++x.fire; });
    reject([](auto& x) { ++x.age; });
    reject([](auto& x) { ++x.value; });
    reject([](auto& x) { ++x.count; });
    for (const auto id : {"java-1.21.4", "java-1.21.8"}) {
        for (const auto rules : {identity_rules, player_rules, portal_rules}) {
            const auto& bundle = **BundleRegistry::select_for_replay(id, rules);
            auto splash = egg();
            splash.type = bundle.protocol == 769 ? "minecraft:potion" : "minecraft:splash_potion";
            splash.projectile->item = {1170, 1};
            const auto record = tick(splash);
            require(decode_tick_input(encode_tick_input(record)) == record &&
                    supports_extension(record.commands.front(), rules, id) == (rules == portal_rules) &&
                    !supports_extension(record.commands.front(), rules, bundle.protocol == 769 ? "java-1.21.8" : "java-1.21.4"),
                    "a plain potion uses the release's entity name with a shared item id");
            auto summon = egg();
            auto& p = summon.projectile->item.components;
            p = ComponentPatch::make(bundle.protocol, {{0, {std::byte{10}, std::byte{0}}}}, {}, {});
            ReplayLog log{id, std::string(rules), 5, {tick(summon)}, std::string(bundle.rules->block_registry)};
            auto encoded = encode_replay(log);
            if (rules != portal_rules) {
                require(encoded == std::unexpected(ErrorCode::rules_mismatch) &&
                        check_replay_rules(log, bundle) == std::unexpected(ErrorCode::unsupported), "requires v15");
                continue;
            }
            require(encoded && decode_replay(*encoded) == log && check_replay_rules(log, bundle).has_value(), "matching release");
            (*encoded)[4] = std::byte{24};
            require(!decode_replay(*encoded), "refuse an older replay version");
            p = ComponentPatch::make(bundle.protocol == 769 ? 772 : 769, {{0, {std::byte{10}, std::byte{0}}}}, {}, {});
            log.ticks.front() = tick(summon);
            require(!encode_replay(log), "the item belongs to the other release");
        }
    }
}

CIRCUIT_TEST("projectile tags check both UTF encodings, uniqueness and total bytes before replay") {
    auto body = egg();
    auto& tags = body.projectile->tags;
    tags = {"", std::string("a\0b", 3), "\xf0\x9f\x8c\x8d", "first"};
    require(valid_projectile_tags(tags) && decode_tick_input(encode_tick_input(tick(body))) == tick(body),
            "supplementary code points, embedded NUL and the empty name");
    for (const char* malformed : {"\xc0\x80", "\xed\xa0\x80", "\xf0\x80\x80\xaf", "\xf4\x90\x80\x80", "\xf0\x9f"}) {
        tags = {malformed};
        require(!valid_projectile_tags(tags), "malformed standard UTF-8");
    }
    tags = {std::string(32767, '\0') + "x"};
    require(valid_projectile_tags(tags), "exactly 65535 modified UTF-8 bytes with NUL");
    tags.front() += "y";
    require(!valid_projectile_tags(tags), "one more byte of modified UTF-8");
    tags = {std::string(65529, 'x') + "\xf0\x9f\x8c\x8d"};
    require(valid_projectile_tags(tags), "a surrogate pair costs six bytes");
    tags.front() += "y";
    require(!valid_projectile_tags(tags), "the pair cannot straddle the limit");
    tags.clear();
    for (std::size_t i = 0; i < max_projectile_tags; ++i) {
        auto suffix = std::to_string(i);
        tags.push_back(std::string(1024 - suffix.size(), 'x') + suffix);
    }
    require(valid_projectile_tags(tags) && decode_tick_input(encode_tick_input(tick(body))) == tick(body),
            "the complete 1 MiB and 1024-name boundary");
    tags.emplace_back();
    require(!valid_projectile_tags(tags), "an extra empty tag exceeds the count");
    tags.pop_back();
    tags.back() += "z";
    require(!valid_projectile_tags(tags), "the aggregate byte budget is independent of count");
    tags.back() = tags.front();
    require(!valid_projectile_tags(tags), "duplicate names can be far apart in input order");
}

CIRCUIT_TEST("projectile tag 112 preserves unowned arrow history and bounds the flight suffix") {
    auto body = egg();
    body.type = "minecraft:arrow";
    auto& p = *body.projectile;
    p.item = {45, 3};
    p.launched = false;
    auto& f = p.flight.emplace();
    f.in_ground = f.critical = true;
    f.damage = 14.125;
    f.fire = -1;
    f.pickup = 1;
    f.shake = 5;
    f.life = 20;
    f.weapon = {152, 1, 7};
    const auto input = tick(body);
    const auto bytes = encode_tick_input(input);
    require(bytes.size() == 148 && bytes.at(20) == std::byte{112} && bytes.at(94) == std::byte{4} &&
            bytes.at(114) == std::byte{3} && bytes.at(115) == std::byte{1} && bytes.at(116) == std::byte{5} &&
            bytes.at(117) == std::byte{255} && bytes.at(118) == std::byte{255} && bytes.at(119) == std::byte{20} &&
            bytes.at(127) == std::byte{200} && bytes.at(136) == std::byte{64} && bytes.at(137) == std::byte{44} &&
            bytes.at(138) == std::byte{64} && bytes.at(139) == std::byte{152} && bytes.at(142) == std::byte{7} &&
            decode_tick_input(bytes) == input, "fixed v15 prefix, launch flags, double and bow");
    require(encode_tick_input(input, {.max_bytes = bytes.size()}) == bytes &&
            encode_tick_input(input, {.max_bytes = bytes.size() - 1}) == std::unexpected(ErrorCode::record_too_large),
            "both writer passes include the suffix");
    for (std::size_t i = 0; i < bytes.size(); ++i)
        require(!decode_tick_input(std::span(bytes).first(i)), "truncated flight");
    require(!decode_tick_input(bytes, {}, false) && !decode_tick_input(bytes, {}, true, false) &&
            !decode_tick_input(bytes, {}, true, true, false) && !decode_tick_input(bytes, {}, true, true, true, false),
            "a legacy encoding cannot read 112");
    for (auto [i, value] : {std::pair{20, 23}, {20, 110}, {114, 16}, {114, 7}, {115, 3}, {116, 8}, {119, 255},
                            {123, 1}, {127, 201}, {138, 255}, {141, 0}}) {
        auto bad = bytes;
        bad[i] = std::byte(value);
        // A signed-short life is valid up to 32767.
        if (i == 119) bad[i + 1] = std::byte{128};
        require(!decode_tick_input(bad), "reserved flag, wrong kind or invalid range");
    }
    require(supports_extension(input.commands.front(), portal_rules, "java-1.21.4") &&
            !supports_extension(input.commands.front(), portal_rules, "java-1.21.8") &&
            !supports_extension(input.commands.front(), player_rules, "java-1.21.4"),
            "negative fire belongs only to 769 and v15");
    const auto reject = [&](auto mutate) {
        auto changed = body;
        mutate(*changed.projectile->flight);
        require(!encode_tick_input(tick(changed), {}), "no lossy launch record");
    };
    for (auto value : {-1., -0., 1024.125, std::numeric_limits<double>::infinity(),
                       std::numeric_limits<double>::quiet_NaN()})
        reject([&](auto& flight) { flight.damage = value; });
    reject([](auto& flight) { flight.in_ground = false; });
    reject([](auto& flight) { flight.fire = -2; });
    reject([](auto& flight) { flight.life = 32768; });
    reject([](auto& flight) { flight.angled = true; });
    auto plain = body;
    plain.projectile.reset();
    const auto legacy = encode_tick_input(tick(plain));
    require(legacy.at(20) == std::byte{23} && decode_tick_input(legacy) == tick(plain),
            "legacy unextended arrow still uses tag 23");
}
} // namespace
