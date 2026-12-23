// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/contracts/version.hpp>
#include <circuit/contracts/villager.hpp>
#include <algorithm>
#include <limits>
#include <stdexcept>

namespace {
using namespace circuit::contracts;
static_assert(villager_type("plains") == VillagerType::plains);
static_assert(villager_type("minecraft:swamp") == VillagerType::swamp);
static_assert(profession("minecraft:cleric") == Profession::cleric);
static_assert(!profession("guild:cleric") && !villager_type("plains:"));

using circuit::test::require;

template<class Body>
TickInput input(const Body& body, DimensionId dim = DimensionId::overworld) {
    return {1, {{1, body, dim}}};
}

template<class Body>
void check(const Body& body, const std::vector<std::byte>& expected) {
    const auto tick = input(body);
    const auto bytes = encode_tick_input(tick);
    require(bytes == expected && decode_tick_input(bytes) == tick, "exact bytes");
    require(encode_tick_input(tick, {.max_bytes = bytes.size()}) == bytes &&
            encode_tick_input(tick, {.max_bytes = bytes.size() - 1}) == std::unexpected(ErrorCode::record_too_large),
            "bounded encoding counts each equipment stack");
    for (std::size_t i = 0; i < bytes.size(); ++i)
        require(!decode_tick_input(std::span(bytes).first(i)), "no prefix is a full record");
    auto tail = bytes;
    tail.push_back(std::byte{});
    require(!decode_tick_input(tail), "no redundant fields");
    require(!decode_tick_input(bytes, {}, false) && !decode_tick_input(bytes, {}, true, false) &&
            !decode_tick_input(bytes, {}, true, true, false) && !decode_tick_input(bytes, {}, true, true, true, false),
            "older encodings reject zombie commands");
    for (const auto id : {"java-1.21.4", "java-1.21.8"}) {
        for (const auto rules : {identity_rules, player_rules, portal_rules}) {
            const auto& bundle = **BundleRegistry::select_for_replay(id, rules);
            ReplayLog log{id, std::string(rules), 23, {tick}, std::string(bundle.rules->block_registry)};
            const auto encoded = encode_replay(log);
            if (rules == portal_rules) {
                require(encoded && encoded->at(4) == std::byte{25} && decode_replay(*encoded) == log &&
                        check_replay_rules(log, bundle).has_value(), "a full log selects the matching rule set");
                auto old = *encoded;
                old[4] = std::byte{24};
                require(!decode_replay(old), "no downgrade");
            } else {
                require(encoded == std::unexpected(ErrorCode::rules_mismatch) &&
                        check_replay_rules(log, bundle) == std::unexpected(ErrorCode::unsupported),
                        "zombie and drowned tags require the current rule set");
            }
        }
    }
}

CIRCUIT_TEST("fish summons retain raw tropical patterns in 769 only") {
    SpawnFish fish;
    fish.species = FishSpecies::tropical_fish;
    fish.variant = -1;
    const auto log = input(fish, DimensionId::the_end);
    require(decode_tick_input(encode_tick_input(log)) == log &&
            supports_extension(log.commands.front(), portal_rules, "java-1.21.4") &&
            !supports_extension(log.commands.front(), portal_rules, "java-1.21.8"),
            "an input file cannot silently change its recorded pattern");
}

CIRCUIT_TEST("fish summons keep UTF-8 tags separate from their displayed name") {
    SpawnFish fish;
    fish.species = FishSpecies::cod;
    fish.tags = {"shoal", "七"};
    auto record = input(fish, DimensionId::overworld);
    auto bytes = encode_tick_input(record);
    require(decode_tick_input(bytes) == record && bytes.at(48) == std::byte{4}, "bit 10 carries the tag list");
    bytes.at(92) = std::byte{0};
    require(!decode_tick_input(bytes), "a marked list cannot be empty");
    fish.tags.emplace_back("shoal");
    require(!fish.valid(), "repeated fish tag");
    fish.tags = {std::string(max_projectile_tag_string, '\0')};
    require(!fish.valid(), "modified UTF-8 byte limit");
    fish.tags = {"explicit"};
    fish.natural = true;
    require(!fish.valid(), "a prepared spawn has no explicit tags");
}

CIRCUIT_TEST("fish summons preserve explicit forms and reject foreign fields in v15") {
    SpawnFish b;
    b.natural = true;
    auto bytes = std::vector<std::byte>(49);
    bytes[0] = bytes[8] = bytes[12] = std::byte{1};
    bytes[20] = std::byte{115};
    bytes[48] = std::byte{128};
    for (unsigned i = 1; i <= 4; ++i) {
        b.species = static_cast<FishSpecies>(i);
        bytes[22] = static_cast<std::byte>(i);
        check(b, bytes);
    }
    bytes[47] = std::byte{1};
    require(!decode_tick_input(bytes), "compact form disallows explicit flags");
    b.velocity.x = -0.;
    require(!b.valid(), "a compact request cannot discard signed zero");
    b.velocity.x = 0.;
    b.natural = false;
    b.no_ai = b.name_visible = true;
    b.puff = 2;
    bytes.resize(92);
    bytes[48] = std::byte{1};
    bytes[83] = bytes[84] = std::byte{64};
    bytes[91] = std::byte{2};
    check(b, bytes);
    for (auto index : {22, 48, 91}) {
        auto bad = bytes;
        bad[index] = std::byte{255};
        require(!decode_tick_input(bad), "foreign species, reserved bits or invalid puff");
    }
    b.species = FishSpecies::salmon;
    require(!b.valid(), "puff belongs to a pufferfish");
    b.puff = 0;
    b.variant = 3;
    require(!b.valid(), "unknown salmon size");
    b.variant = 1;
    b.name = ComponentPatch::make(769, {{5, {std::byte{8}, std::byte{}, std::byte{1}, std::byte{65}}}}, {}, {});
    auto log = input(b, DimensionId::the_end);
    auto raw = encode_tick_input(log);
    require(decode_tick_input(raw) == log &&
            encode_tick_input(log, {.max_bytes = raw.size() - 1}) == std::unexpected(ErrorCode::record_too_large),
            "one complete named fish with bounded bytes");
    require(supports_extension(log.commands.front(), portal_rules, "java-1.21.4") &&
            !supports_extension(log.commands.front(), portal_rules, "java-1.21.8"), "name release mismatch");
    b.name = ComponentPatch::make(769, {{4, {std::byte{1}}}}, {}, {});
    require(!b.valid(), "the name slot cannot carry another component");
}

CIRCUIT_TEST("fish buckets keep an ordinary item ray distinct from the release operation") {
    PlayerUseItem use{{17, 20}, 36, {.5, 65, .5}, 0, 20, 4.5, true, {}, true};
    const auto original = encode_tick_input(input(use));
    require(original.at(20) == std::byte{67}, "the prior trace-view input stays on tag 67");
    use.fish_bucket = true;
    auto expected = original;
    expected[20] = std::byte{116};
    check(use, expected);
    use.trace_view = false;
    require(!valid_player_extension(use, DimensionId::overworld), "release requires the player's live eye");
    use.trace_view = true;
    use.reach = 5.;
    require(!valid_player_extension(use, DimensionId::overworld), "survival reach");
}

CIRCUIT_TEST("zombified piglin input reserves both forms without changing existing zombie and drowned bytes") {
    SpawnZombie body;
    auto bytes = std::vector<std::byte>(47);
    bytes[0] = bytes[8] = bytes[12] = std::byte{1};
    bytes[46] = std::byte{128};
    body.natural = true;
    for (const unsigned tag : {103, 107, 114}) {
        bytes[20] = static_cast<std::byte>(tag);
        body.drowned = tag == 107;
        body.zombified_piglin = tag == 114;
        check(body, bytes);
    }
    body.drowned = true;
    require(!body.valid(), "only one kind can own a summon");
    body.drowned = false;
    body.slots = 1;
    body.equipment = {{1, 1}};
    require(!body.valid(), "no explicit weapon in a compact summon");
    body.natural = false;
    body.baby = body.no_ai = body.no_gravity = true;
    bytes.resize(95);
    bytes[46] = std::byte{7};
    bytes[81] = std::byte{160};
    bytes[82] = std::byte{65};
    bytes[85] = bytes[86] = bytes[88] = std::byte{1};
    check(body, bytes);
    bytes[46] = std::byte{135};
    require(!decode_tick_input(bytes), "compact flag with explicit age and equipment");
}

CIRCUIT_TEST("zombie summons distinguish absent NBT from explicit flags and ordered equipment in replay") {
    SpawnZombie body;
    auto bytes = std::vector<std::byte>(47);
    bytes[0] = bytes[8] = bytes[12] = std::byte{1};
    bytes[20] = std::byte{103};
    body.natural = true;
    bytes[46] = std::byte{128};
    check(body, bytes);
    auto bad = bytes;
    bad[46] = std::byte{129};
    require(!decode_tick_input(bad), "natural and explicit flags are mutually exclusive");
    body.natural = false;
    bytes[46] = std::byte{};
    bytes.resize(86);
    bytes[81] = std::byte{160};
    bytes[82] = std::byte{65};
    check(body, bytes);
    body.baby = body.no_ai = body.no_gravity = body.persistent = body.left_handed = true;
    body.can_pick_up_loot = body.can_break_doors = true;
    body.fire = 32767;
    body.slots = 33;
    body.equipment = {{1, 2}, {513, 1, 257}};
    bytes[46] = std::byte{127};
    bytes[83] = std::byte{255};
    bytes[84] = std::byte{127};
    bytes[85] = std::byte{33};
    for (int v : {1, 0, 2, 0, 0, 0, 0, 0, 0, 1, 2, 1, 1, 1, 0, 0, 0, 0})
        bytes.push_back(static_cast<std::byte>(v));
    check(body, bytes);
    for (auto slot : {1, 35, 64, 129}) {
        bad = bytes;
        bad[85] = static_cast<std::byte>(slot);
        require(!decode_tick_input(bad), "slot count or slot index corrupted");
    }
    bad = bytes;
    bad[88] = std::byte{};
    require(!decode_tick_input(bad), "a selected slot may not contain an empty stack");
    for (unsigned bits = 0; bits < 128; ++bits) {
        bad = bytes;
        bad[46] = static_cast<std::byte>(bits);
        const auto decoded = decode_tick_input(bad);
        require(decoded && encode_tick_input(*decoded) == bad, "every explicit flag is independent");
    }
}

CIRCUIT_TEST("zombie inputs bound all six slots and check the release of their component patches") {
    const auto rejects = [](const SpawnZombie& z) {
        CommandQueue queue;
        require(!z.valid() && queue.admit(z) == std::unexpected(ErrorCode::invalid_argument) &&
                queue.next_admission() == 1, "invalid input has no admission number");
        require(encode_tick_input(input(z), {}) == std::unexpected(ErrorCode::malformed_record), "bounded encoding");
        bool refused = false;
        try { (void)encode_tick_input(input(z)); }
        catch (const std::invalid_argument&) { refused = true; }
        require(refused, "malformed fields cannot be silently discarded");
    };
    SpawnZombie body;
    const auto invalid = [&](auto mutate) { auto bad = body; mutate(bad); rejects(bad); };
    invalid([](auto& z) { z.velocity.x = 64.01; });
    invalid([](auto& z) { z.position.y = std::numeric_limits<double>::infinity(); });
    invalid([](auto& z) { z.position.x = world_border; });
    invalid([](auto& z) { z.yaw = 361; });
    invalid([](auto& z) { z.pitch = -91; });
    invalid([](auto& z) { z.health = -0.f; });
    invalid([](auto& z) { z.health = std::numeric_limits<float>::quiet_NaN(); });
    invalid([](auto& z) { z.fire = 32768; });
    invalid([](auto& z) { z.natural = z.no_ai = true; });
    invalid([](auto& z) { z.natural = true; z.pitch = -0.f; });
    invalid([](auto& z) { z.natural = true; z.velocity.z = -0.; });
    invalid([](auto& z) { z.natural = true; z.health = 0; });
    invalid([](auto& z) { z.slots = 1; });
    invalid([](auto& z) { z.slots = 64; z.equipment = {{1, 1}}; });
    body.position = {-1.25, -60., 2.125};
    body.velocity = {64, -.0, -64};
    body.yaw = -360.f;
    body.pitch = 90.f;
    body.health = 9.75f;
    body.slots = 63;
    body.equipment.assign(6, ItemStack{1, 1});
    invalid([](auto& z) { z.natural = true; });
    invalid([](auto& z) { z.equipment.front() = {}; });
    invalid([](auto& z) { z.equipment.back().count = max_stack_size + 1; });
    invalid([](auto& z) { z.equipment.emplace_back(); });
    for (int release : {769, 772}) {
        body.equipment.back().components = ComponentPatch::make(release, {}, {1}, {});
        invalid([&](auto& z) { z.equipment.front().components = ComponentPatch::make(release == 769 ? 772 : 769, {}, {1}, {}); });
        for (const auto dim : level_order) {
            const auto tick = input(body, dim);
            const auto bytes = encode_tick_input(tick);
            const auto decoded = decode_tick_input(bytes);
            require(decoded == tick && encode_tick_input(*decoded) == bytes, "all fields including negative zero");
            for (const auto id : {"java-1.21.4", "java-1.21.8"}) {
                const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
                ReplayLog log{id, std::string(portal_rules), 23, {tick}, std::string(bundle.rules->block_registry)};
                require(encode_replay(log).has_value() == (bundle.protocol == release) &&
                        check_replay_rules(log, bundle).has_value() == (bundle.protocol == release), "no cross-release stack");
            }
        }
    }
}

CIRCUIT_TEST("drowned summon replay preserves the zombie layout but cannot be mistaken for a zombie") {
    for (bool natural : {true, false}) {
        SpawnZombie body;
        body.position = {.25, -59.5, 2.};
        body.natural = natural;
        if (!natural) {
            body.no_gravity = body.baby = true;
            body.slots = 3;
            body.equipment = {{12, 1}, {512, 1, 45}};
        }
        const auto ordinary = encode_tick_input(input(body));
        require(ordinary[20] == std::byte{103}, "unchanged zombie tag");
        auto expected = ordinary;
        expected[20] = std::byte{107};
        body.drowned = true;
        check(body, expected);
        require(decode_tick_input(ordinary) != input(body), "the species is significant in both forms");
        auto bad = expected;
        bad[46] = std::byte{129};
        require(!decode_tick_input(bad), "a compact drowned has no explicit flags");
        for (auto dimension : {DimensionId::overworld, DimensionId::the_nether, DimensionId::the_end}) {
            const auto tick = input(body, dimension);
            require(decode_tick_input(encode_tick_input(tick)) == tick, "drowned dimension preserved");
        }
    }
}


CIRCUIT_TEST("husk and wither skeleton use separate discriminators within replay tag 144") {
    for (const bool archer : {false, true}) {
        SpawnZombie z{.natural = true, .husk = true};
        SpawnSkeleton s{.species = SkeletonSpecies::wither_skeleton, .natural = true};
        std::vector<std::byte> bytes(48);
        bytes[0] = bytes[8] = bytes[12] = std::byte{1};
        bytes[20] = std::byte{144};
        bytes[22] = archer ? std::byte{4} : std::byte{};
        bytes[47] = std::byte{128};
        if (archer) check(s, bytes);
        else check(z, bytes);
        for (auto invalid : {1, 2, 3, 5, 255}) {
            auto bad = bytes;
            bad[22] = static_cast<std::byte>(invalid);
            require(!decode_tick_input(bad), "no ordinary skeleton or unknown discriminator");
        }
        auto legacy = bytes;
        legacy[20] = std::byte{111};
        require(!decode_tick_input(legacy), "legacy species remain limited to 1 through 3");
        z.natural = s.natural = false;
        z.baby = z.can_break_doors = true;
        bytes.resize(87);
        bytes[47] = archer ? std::byte{} : std::byte{65};
        bytes[82] = std::byte{160};
        bytes[83] = std::byte{65};
        if (archer) check(s, bytes);
        else check(z, bytes);
        bytes[22] = std::byte{4};
        for (auto bad : {1, 64, 65}) {
            bytes[47] = static_cast<std::byte>(bad);
            require(!decode_tick_input(bytes), "no baby, shear or door bit for wither skeleton");
        }
        z.drowned = true;
        require(!z.valid(), "husk is never a drowned request");
        z.drowned = false;
        z.zombified_piglin = true;
        require(!z.valid(), "husk and piglin are exclusive");
    }
}

CIRCUIT_TEST("skeleton summons encode one species and preserve the current log and slot order") {
    for (const auto kind : {SkeletonSpecies::skeleton, SkeletonSpecies::stray, SkeletonSpecies::bogged}) {
        SpawnSkeleton body;
        body.species = kind;
        body.health = skeleton_max_health(kind);
        body.natural = true;
        std::vector<std::byte> bytes(48);
        bytes[0] = bytes[8] = bytes[12] = std::byte{1};
        bytes[20] = std::byte{111};
        bytes[22] = static_cast<std::byte>(kind);
        bytes[47] = std::byte{128};
        check(body, bytes);
        for (auto species : {0, 4, 255}) {
            auto bad = bytes;
            bad[22] = static_cast<std::byte>(species);
            require(!decode_tick_input(bad), "known species required");
        }
        for (auto flags : {129, 130, 192, 255}) {
            auto bad = bytes;
            bad[47] = static_cast<std::byte>(flags);
            require(!decode_tick_input(bad), "natural spawn excludes all explicit flags");
        }
        body.yaw = -0.f;
        require(!body.valid(), "the compact form must not discard signed zero");
        body.yaw = 0.f;
        body.natural = false;
        body.sheared = kind == SkeletonSpecies::bogged;
        body.no_ai = body.no_gravity = body.persistent = body.left_handed = body.can_pick_up_loot = true;
        body.fire = 32767;
        body.slots = 33;
        body.equipment = {{1, 2}, {513, 1, 257}};
        bytes.resize(87);
        bytes[47] = body.sheared ? std::byte{63} : std::byte{62};
        bytes[82] = body.sheared ? std::byte{128} : std::byte{160};
        bytes[83] = std::byte{65};
        bytes[84] = std::byte{255};
        bytes[85] = std::byte{127};
        bytes[86] = std::byte{33};
        for (int v : {1, 0, 2, 0, 0, 0, 0, 0, 0, 1, 2, 1, 1, 1, 0, 0, 0, 0})
            bytes.push_back(static_cast<std::byte>(v));
        check(body, bytes);
        auto bad = bytes;
        bad[47] |= std::byte{64};
        require(!decode_tick_input(bad), "reject the zombie door bit");
        bad = bytes;
        bad[86] = std::byte{64};
        require(!decode_tick_input(bad), "unknown equipment slot");
        if (body.sheared) {
            bad = bytes;
            bad[82] = std::byte{160};
            require(!decode_tick_input(bad), "bogged health bound");
        } else {
            bad = bytes;
            bad[47] |= std::byte{1};
            require(!decode_tick_input(bad), "shearing only applies to a bogged");
        }
    }
}
CIRCUIT_TEST("spider replay separates the species, default attributes and explicit fields") {
    for (bool cave : {false, true}) {
        SpawnSpider b;
        b.natural = true;
        b.cave = cave;
        if (cave) b.health = 12;
        auto bytes = std::vector<std::byte>(49);
        bytes[0] = bytes[8] = bytes[12] = std::byte{1};
        bytes[20] = std::byte{126};
        bytes[22] = std::byte{static_cast<std::uint8_t>(cave)};
        bytes[48] = std::byte{128};
        check(b, bytes);
        bytes[47] = std::byte{1};
        require(!decode_tick_input(bytes), "compact form rejects flags");
        b.no_ai = true;
        require(!b.valid(), "compact form cannot discard an AI override");
        b.natural = false;
        b.health = 8.f;
        bytes.resize(87);
        bytes[48] = std::byte{};
        bytes[84] = std::byte{65};
        check(b, bytes);
        for (auto index : {22, 47, 48, 84, 86}) {
            auto bad = bytes;
            bad[index] = std::byte{255};
            require(!decode_tick_input(bad), "unknown species, flags, health or fire");
        }
        b.name = ComponentPatch::make(772, {{5, {std::byte{8}, std::byte{}, std::byte{1}, std::byte{65}}}}, {}, {});
        b.tags = {"thread", "web"};
        auto log = input(b, DimensionId::the_end);
        require(decode_tick_input(encode_tick_input(log)) == log &&
                supports_extension(log.commands.front(), portal_rules, "java-1.21.8") &&
                !supports_extension(log.commands.front(), portal_rules, "java-1.21.4") &&
                !supports_extension(log.commands.front(), player_rules, "java-1.21.8"), "release and name bounds");
        b.tags.push_back("web");
        require(!b.valid(), "duplicate tag");
    }
}

CIRCUIT_TEST("creeper replay separates compact requests, explicit fuse fields and direct ignition") {
    SpawnCreeper b;
    b.natural = true;
    auto bytes = std::vector<std::byte>(48);
    bytes[0] = bytes[8] = bytes[12] = std::byte{1};
    bytes[20] = std::byte{120};
    bytes[47] = std::byte{128};
    check(b, bytes);
    bytes[46] = std::byte{1};
    require(!decode_tick_input(bytes), "compact form has no explicit flags");
    b.powered = true;
    require(!b.valid(), "compact form cannot silently discard power");
    b.natural = false;
    b.no_ai = b.name_visible = b.ignited = true;
    b.fuse = -2;
    b.explosion_radius = 8;
    bytes.resize(89);
    bytes[46] = std::byte{129};
    bytes[47] = std::byte{9};
    bytes[82] = std::byte{160};
    bytes[83] = std::byte{65};
    bytes[84] = std::byte{254};
    bytes[85] = std::byte{255};
    bytes[88] = std::byte{8};
    check(b, bytes);
    for (auto index : {47, 83, 87, 88}) {
        auto bad = bytes;
        bad[index] = std::byte{255};
        require(!decode_tick_input(bad), "invalid flags, health, fire or explosion radius");
    }
    b.explosion_radius = 9;
    require(!b.valid(), "an unsupported radius cannot be clipped");
    b.explosion_radius = 0;
    b.name = ComponentPatch::make(772, {{5, {std::byte{8}, std::byte{}, std::byte{1}, std::byte{65}}}}, {}, {});
    b.tags = {"one", "two"};
    auto log = input(b, DimensionId::the_end);
    require(decode_tick_input(encode_tick_input(log)) == log &&
            supports_extension(log.commands.front(), portal_rules, "java-1.21.8") &&
            !supports_extension(log.commands.front(), portal_rules, "java-1.21.4"), "release-bound name and tags");
    b.tags.push_back("one");
    require(!b.valid(), "duplicate tag");
    PlayerIgniteCreeper ignite{{1, 2}, {3}, 1};
    const auto old = encode_tick_input(input(PlayerUseAnimal{ignite.player, ignite.target, ignite.hand}));
    require(old[20] == std::byte{64}, "prior contact keeps its encoding");
    auto explicit_use = old;
    explicit_use[20] = std::byte{121};
    check(ignite, explicit_use);
    explicit_use.back() = std::byte{2};
    require(!decode_tick_input(explicit_use), "unknown hand");
    ignite.target = {};
    require(!valid_player_extension(ignite, DimensionId::overworld), "missing target");
}

CIRCUIT_TEST("slime replay 139 separates omission from literal health and old fixed bodies") {
    for (bool hot : {false, true}) {
        SpawnGroundMob request;
        request.species = hot ? GroundSpecies::magma_cube : GroundSpecies::slime;
        request.health = 1.f;
        request.slime_size = 1;
        request.natural = true;
        auto compact = std::vector<std::byte>(50);
        compact[0] = compact[8] = compact[12] = std::byte{1};
        compact[20] = std::byte{139};
        compact[22] = std::byte(hot ? 1 : 0);
        compact[23] = std::byte{1};
        compact[49] = std::byte{128};
        check(request, compact);
        for (auto flag : {2, 4, 8, 128}) {
            auto bad = compact;
            bad[22] |= std::byte(flag);
            require(!decode_tick_input(bad), "natural flags");
        }
        for (auto size : {0, 2, 128, 255}) {
            auto bad = compact;
            bad[23] = std::byte(size);
            require(!decode_tick_input(bad), "natural multiplier");
        }
        request.natural = false;
        request.slime_size = 127;
        request.health = 1024.f;
        request.was_on_ground = request.implicit_health = true;
        const auto log = input(request, DimensionId::the_nether);
        auto bytes = encode_tick_input(log);
        require(decode_tick_input(bytes) == log && supports_extension(log.commands.front(), portal_rules, "java-1.21.4") &&
                !supports_extension(log.commands.front(), "", "java-1.21.4"), "explicit multiplier");
        bytes[20] = std::byte{131};
        require(!decode_tick_input(bytes), "foreign tag");
        request.health = 17.f;
        require(!request.valid(), "omitted health has one canonical representation");
        request.implicit_health = false;
        require(request.valid(), "literal health");
        request.species = GroundSpecies::iron_golem;
        require(!request.valid(), "fixed species cannot carry slime fields");
    }
}

CIRCUIT_TEST("ground mob replay 130 and 131 infer species only from the tag") {
    for (bool golem : {false, true}) {
        SpawnGroundMob request;
        if (golem) request.species = GroundSpecies::iron_golem;
        request.health = ground_max_health(request.species);
        request.natural = true;
        auto compact = std::vector<std::byte>(48);
        compact[0] = compact[8] = compact[12] = std::byte{1};
        compact[20] = golem ? std::byte{131} : std::byte{130};
        compact[47] = std::byte{128};
        check(request, compact);
        compact[46] = std::byte{128};
        require(!decode_tick_input(compact), "natural requests omit all other flags");
        request.player_created = true;
        require(!request.valid(), "natural generation is distinct from player construction");
        request.natural = false;
        require(request.valid() == golem, "only golems can have a builder");
        request.player_created = golem;
        request.health = 8.f;
        compact[46] = golem ? std::byte{128} : std::byte{};
        compact[47] = std::byte{};
        compact.resize(86);
        compact[83] = std::byte{65};
        check(request, compact);
        if (golem) {
            compact[20] = std::byte{130};
            require(!decode_tick_input(compact), "a mismatched species cannot absorb the player flag");
        }
        request.health = ground_max_health(request.species) + 1.f;
        require(!request.valid(), "reject excessive health");
        request.health = ground_max_health(request.species);
        request.tags = {"cave", "pen"};
        request.name = ComponentPatch::make(772, {{5, {std::byte{8}, std::byte{}, std::byte{1}, std::byte{65}}}}, {}, {});
        const auto log = input(request, DimensionId::the_end);
        require(decode_tick_input(encode_tick_input(log)) == log &&
                supports_extension(log.commands.front(), portal_rules, "java-1.21.8") &&
                !supports_extension(log.commands.front(), portal_rules, "java-1.21.4") &&
                !supports_extension(log.commands.front(), player_rules, "java-1.21.8"),
                "match the component protocol before world admission");
        request.species = static_cast<GroundSpecies>(255);
        require(!request.valid(), "unknown species");
    }
}

CIRCUIT_TEST("enderman replay 148 separates carried and anger state from other ground species") {
    SpawnGroundMob request{.species = GroundSpecies::enderman, .health = 40.f, .natural = true};
    auto record = std::vector<std::byte>(48);
    record[0] = record[8] = record[12] = std::byte{1};
    record[20] = std::byte{148};
    record[47] = std::byte{128};
    check(request, record);
    request.carried = 1;
    require(!request.valid(), "natural generation cannot smuggle a block");
    request.natural = false;
    record[47] = std::byte{};
    record.resize(92);
    record[82] = std::byte{32};
    record[83] = std::byte{66};
    record[84] = std::byte{1};
    check(request, record);
    request.angry_at = {12, 4};
    require(!request.valid(), "anger needs a clock");
    request.anger_time = 65;
    record.resize(108);
    record[88] = std::byte{65};
    record[90] = std::byte{12};
    record[98] = std::byte{4};
    check(request, record);
    record[84] = std::byte{255};
    require(!decode_tick_input(record), "reject the unloaded sentinel");
    request.species = GroundSpecies::iron_golem;
    require(!request.valid(), "older ground mob tags have no carried field");
}

CIRCUIT_TEST("cat replay tag 180 keeps raw owner, love cause, collar and signed kitten age") {
    SpawnGroundMob request{.species = GroundSpecies::cat, .health = 10.f, .natural = true};
    auto record = std::vector<std::byte>(48);
    record[0] = record[8] = record[12] = std::byte{1};
    record[20] = std::byte{180};
    record[47] = std::byte{128};
    check(request, record);
    request.cat.variant = CatVariant::all_black;
    require(!request.valid(), "no variant override on a sampled cat");
    request.natural = false;
    request.cat.collar = 5;
    request.cat.sitting = true;
    request.cat.owner.emplace();
    request.cat.love_cause = PlayerKey{1, 2};
    request.cat.age = -1;
    request.cat.forced_age = 7;
    record[47] = std::byte{};
    record.resize(131);
    record[82] = std::byte{32};
    record[83] = std::byte{65};
    record[84] = std::byte{10};
    record[85] = std::byte{5};
    record[86] = record[91] = std::byte{7};
    record[87] = record[88] = record[89] = record[90] = std::byte{255};
    record[113] = std::byte{1};
    record[121] = std::byte{2};
    check(request, record);
    for (auto offset : {84, 85, 86, 94, 96}) {
        auto broken = record;
        broken[offset] = std::byte{255};
        require(!decode_tick_input(broken), "invalid variant, dye, flags, forced age or love interval");
    }
    request.species = GroundSpecies::witch;
    require(!request.valid(), "cat data never crosses species tags");
}

CIRCUIT_TEST("a stand hit retains a fractional height and a mount retains secondary use") {
    const PlayerUseAnimal old{{1, 2}, {10}, 0, true};
    auto bytes = encode_tick_input(input(old));
    require(bytes.size() == 47 && bytes[20] == std::byte{68}, "old tag");
    auto secondary = old;
    secondary.sneaking = true;
    bytes[20] = std::byte{216};
    check(secondary, bytes);
    secondary.hit_height = .5f;
    bytes[20] = std::byte{219};
    bytes.insert(bytes.end(), {std::byte{1}, std::byte{}, std::byte{}, std::byte{}, std::byte{63}});
    check(secondary, bytes);
    bytes[47] = std::byte{2};
    require(!decode_tick_input(bytes), "strict point flags");
    secondary.hit_height = std::numeric_limits<float>::infinity();
    require(!valid_player_extension(CommandBody{secondary}, DimensionId::overworld), "no infinite hit height");
}

CIRCUIT_TEST("extended wild summons distinguish natural and explicit profiles across both projectile tags") {
    for (unsigned i = 0; i < 21; ++i) {
        auto species = static_cast<GroundSpecies>(std::to_underlying(GroundSpecies::bat) + i);
        SpawnGroundMob req{.species = species, .natural = true, .equipment = EquipmentProfile::initial(species)};
        req.health = req.equipment->maximum(species);
        auto bytes = encode_tick_input(input(req));
        require(bytes[20] == std::byte{255} && bytes[21] == static_cast<std::byte>(i + 15) &&
                bytes[22] == std::byte{1}, "independent wild discriminator");
        check(req, bytes);
        req.natural = false;
        auto& p = *req.equipment;
        if (wild_age(species)) p.age = species == GroundSpecies::tadpole ? 98 : -35;
        if (species == GroundSpecies::fox) {
            auto& f = wildlife::as<wildlife::Fox>(p);
            f.trusted = {11, 55};
            f.second = {111, 19};
            f.snow = true;
        }
        if (species == GroundSpecies::turtle) wildlife::as<wildlife::Turtle>(p).home = {133, 64, 4};
        check(req, encode_tick_input(input(req)));
        p.data = MountData{};
        require(!req.valid(), "cannot substitute an unrelated equipment family");
    }
}

CIRCUIT_TEST("extended summon tags keep old records canonical and separate raiders from vexes") {
    for (unsigned i = 0; i < 6; ++i) {
        const auto species = static_cast<GroundSpecies>(std::to_underlying(GroundSpecies::pillager) + i);
        SpawnGroundMob req{.species = species, .health = ground_max_health(species), .natural = true,
                           .equipment = EquipmentProfile::initial(species)};
        auto bytes = encode_tick_input(input(req));
        require(bytes[20] == std::byte{255} && bytes[21] == static_cast<std::byte>(i) &&
                bytes[22] == std::byte{1}, "extended discriminator");
        check(req, bytes);
        bytes[22] = std::byte{};
        require(!decode_tick_input(bytes), "overlong encoding");
        req.natural = false;
        if (species == GroundSpecies::vex) {
            auto& v = std::get<VexData>(req.equipment->data);
            v.life = 0;
            v.bound = {70, -8, -110};
            v.owner = {55, 22};
        } else {
            auto& r = std::get<RaiderData>(req.equipment->data);
            r.patrol = {20, 7, -6};
            r.patrolling = true;
            r.raid = 2;
        }
        check(req, encode_tick_input(input(req)));
        req.equipment->data = MountData{};
        require(!req.valid(), "wrong family");
    }
}

CIRCUIT_TEST("equipped summons use distinct tags and only explicit requests serialize the profile") {
    constexpr unsigned tags[]{215,218,221,224,227,230,233,239};
    for (unsigned i = 0; i < 8; ++i) {
        const auto species = static_cast<GroundSpecies>(std::to_underlying(GroundSpecies::horse) + i);
        SpawnGroundMob request{.species=species, .natural=true, .equipment=EquipmentProfile::initial(species)};
        request.health = request.equipment->maximum(species);
        std::vector<std::byte> natural(48);
        natural[0] = natural[8] = natural[12] = std::byte{1};
        natural[20] = static_cast<std::byte>(tags[i]);
        natural[47] = std::byte{128};
        check(request, natural);
        auto& p = *request.equipment;
        p.gear[0] = {1, 1};
        require(!request.valid(), "a natural summon cannot smuggle equipment");
        request.natural = false;
        request.tags = {"sample"};
        p.attributes = {GearAttribute::speed};
        if (species == GroundSpecies::horse) std::get<MountData>(p.data).variant = 0x305;
        if (species == GroundSpecies::armor_stand) std::get<StandData>(p.data).pose[1][2] = 17.625f;
        if (species == GroundSpecies::piglin) p.inventory.push_back({1, 2});
        if (species == GroundSpecies::allay)
            std::get<AllayData>(p.data).note_block = VillageSite{DimensionId::the_end, {1, 2, -3}};
        if (species == GroundSpecies::piglin_brute)
            std::get<NetherData>(p.data).home = VillageSite{DimensionId::the_nether, {44, 52, -781}};
        const auto literal = encode_tick_input(input(request));
        require(literal.size() > natural.size() && literal[20] == natural[20], "explicit extension");
        check(request, literal);
        p.attributes.push_back(GearAttribute::speed);
        require(!request.valid(), "no duplicate attributes");
        request.equipment.reset();
        require(!request.valid(), "each equipped request must have a typed profile");
    }
}
CIRCUIT_TEST("mount commands preserve the controller, action and conditional motion") {
    using A = PlayerMount::Action;
    PlayerMount ride{{3, 5}, {17}, A::jump, 98};
    auto expected = std::vector<std::byte>(48); // the dimension follows the tag
    expected[0] = expected[8] = expected[12] = std::byte{1};
    expected[20] = std::byte{242};
    expected[22] = std::byte{3};
    expected[30] = std::byte{5};
    expected[38] = std::byte{17};
    expected[46] = std::byte{2};
    expected[47] = std::byte{98};
    check(ride, expected);
    expected[47] = std::byte{101};
    require(!decode_tick_input(expected), "jump strength above full");
    ride.action = A::move;
    ride.data = 1;
    ride.position = {16.5, -60, -2.5};
    ride.yaw = -90;
    ride.pitch = 22;
    const auto movement = encode_tick_input(input(ride));
    require(movement.size() == 80 && movement[46] == std::byte{4} && movement[47] == std::byte{1},
            "ground bit and move extension");
    check(ride, movement);
    ride.action = A::leave;
    require(!ride.valid(), "cannot attach motion to a dismount");
    ride = PlayerMount{{3, 5}, {17}, A::release};
    ride.position.z = -0.;
    require(!ride.valid(), "unused doubles must have canonical zeroes");
}

CIRCUIT_TEST("breeze summon tag 189 cannot alias a resident or a smaller health range") {
    SpawnGroundMob request{.species = GroundSpecies::breeze, .health = 30.f, .natural = true};
    auto record = std::vector<std::byte>(48);
    record[0] = record[8] = record[12] = std::byte{1};
    record[20] = std::byte{189};
    record[47] = std::byte{128};
    check(request, record);
    request.natural = false;
    record[47] = std::byte{};
    record.resize(86);
    record[82] = std::byte{240};
    record[83] = std::byte{65};
    check(request, record);
    record[20] = std::byte{179};
    require(!decode_tick_input(record), "missing raid flag");
    request.can_join_raid = true;
    require(!request.valid(), "reject species-specific bits");
    request.can_join_raid = false;
    request.health = 31.f;
    require(!request.valid(), "breeze maximum");
}

CIRCUIT_TEST("witch summon tag 179 separates natural raid eligibility from an explicit empty tag") {
    SpawnGroundMob request{.species = GroundSpecies::witch, .health = 26.f, .natural = true};
    auto record = std::vector<std::byte>(48);
    record[0] = record[8] = record[12] = std::byte{1};
    record[20] = std::byte{179};
    record[47] = std::byte{128};
    check(request, record);
    request.can_join_raid = true;
    require(!request.valid(), "no independent raid bit on a natural spawn");
    request.natural = request.can_join_raid = false;
    record[47] = std::byte{};
    record.resize(87);
    record[82] = std::byte{208};
    record[83] = std::byte{65};
    check(request, record);
    request.can_join_raid = true;
    record[84] = std::byte{1};
    check(request, record);
    record[84] = std::byte{2};
    require(!decode_tick_input(record), "unknown raid flag");
    request.species = GroundSpecies::iron_golem;
    require(!request.valid(), "the bit cannot alias another ground mob");
}

CIRCUIT_TEST("blaze and ghast summons 162 and 163 encode power on explicit ghasts only") {
    for (bool ghast : {false, true}) {
        SpawnGroundMob request{.species = ghast ? GroundSpecies::ghast : GroundSpecies::blaze,
                               .health = ghast ? 10.f : 20.f, .natural = true};
        auto record = std::vector<std::byte>(48);
        record[0] = record[8] = record[12] = std::byte{1};
        record[20] = ghast ? std::byte{163} : std::byte{162};
        record[47] = std::byte{128};
        check(request, record);
        request.ghast_power = 1;
        require(!request.valid(), "no explicit field on a natural summon");
        request.natural = false;
        request.ghast_power = 0;
        record[47] = std::byte{};
        record.resize(ghast ? 87 : 86);
        record[82] = ghast ? std::byte{32} : std::byte{160};
        record[83] = std::byte{65};
        check(request, record);
        request.ghast_power = 8;
        if (ghast) {
            record[84] = std::byte{8};
            check(request, record);
            record[84] = std::byte{9};
            require(!decode_tick_input(record), "over-cap explosion");
        } else require(!request.valid(), "no ghast data on a blaze");
        request.ghast_power = 0;
        request.warden_dig = 1;
        require(!request.valid(), "no foreign cooldown");
    }
}

CIRCUIT_TEST("warden replay tag 150 rejects foreign state and preserves the explicit dig memory") {
    SpawnGroundMob request{.species = GroundSpecies::warden, .health = 500.f, .natural = true};
    auto record = std::vector<std::byte>(48);
    record[0] = record[8] = record[12] = std::byte{1};
    record[20] = std::byte{150};
    record[47] = std::byte{128};
    check(request, record);
    request.warden_dig = 1200;
    require(!request.valid(), "natural dig memory comes from spawn preparation");
    request.natural = false;
    record[47] = std::byte{};
    record.resize(88);
    record[82] = std::byte{250};
    record[83] = std::byte{67};
    record[84] = std::byte{176};
    record[85] = std::byte{4};
    check(request, record);
    record[84] = std::byte{177};
    require(!decode_tick_input(record), "oversized memory");
    request.species = GroundSpecies::enderman;
    request.health = 40;
    require(!request.valid(), "no warden memory on the older tag");
    request.species = GroundSpecies::warden;
    request.carried = 1;
    require(!request.valid(), "no cargo on a warden");
}


CIRCUIT_TEST("resident history is explicit, bounded and incompatible with a plain summon tag") {
    for (const auto infected : {false,true}) {
        SpawnResident actor;
        actor.infected = infected;
        actor.profile.data = {VillagerType::swamp, Profession::cleric, 2, 18};
        actor.profile.offers.push_back({{1, 2}, {}, {3, 1}, 2, 5, 5, -1, 8, .25f});
        const auto compact = encode_tick_input(input(actor));
        const auto old = infected ? std::byte{184} : std::byte{183};
        const auto tag = infected ? std::byte{237} : std::byte{236};
        require(compact[20] == old && decode_tick_input(compact) == input(actor), "original framing");
        auto& h = actor.history;
        h.gossips.push_back({{7,8}, GossipType::major_positive, 20});
        if (!infected) {
            h.inventory = {{1,5},{3,7}};
            h.home = VillageSite{DimensionId::the_end, {-7, 3, 16}};
            h.work = VillageSite{DimensionId::overworld, {-1,-25,31}};
            h.potential_job = VillageSite{DimensionId::the_nether, {0,0,0}};
            h.meeting = VillageSite{DimensionId::overworld, {1, 64, 3}};
            h.last_slept = 0;
            h.last_work = 999;
            h.last_woken = 1;
            h.restock = 365;
            h.decay = 367;
            h.restocks = 2;
        }
        const auto tick = input(actor);
        auto bytes = encode_tick_input(tick);
        require(bytes[20] == tag && decode_tick_input(bytes) == tick, "all history fields survive");
        require(encode_tick_input(tick, {.max_bytes = bytes.size() - 1}) == std::unexpected(ErrorCode::record_too_large),
                "history counts towards the record limit");
        for (std::size_t n = compact.size(); n < bytes.size(); ++n)
            require(!decode_tick_input(std::span(bytes).first(n)), "reject truncation");
        bytes[20] = old;
        require(!decode_tick_input(bytes), "a compact input may not carry extra data");
        auto missing = compact;
        missing[20] = tag;
        require(!decode_tick_input(missing), "the extended encoding requires history");
        StoredSummon stored;
        const Command valid{0, actor, DimensionId::overworld};
        require(stored.assign(valid) && stored.command() == valid, "saved commands preserve their full summon");
        h.gossips.push_back(h.gossips.front());
        require(!actor.valid() && !stored.assign({0, actor, DimensionId::overworld}) &&
                stored.command() == valid, "duplicate gossip cannot replace a valid command");
        h.gossips.pop_back();
        h.inventory.resize(infected ? 1U : 9U, ItemStack{1,1});
        require(!actor.valid(), "capacity depends on the current form");
    }
}

CIRCUIT_TEST("a trade click preserves its target, bundle highlight, drag, clone and throw fields") {
    using Action = PlayerMerchant::Action;
    const auto click = [](std::uint8_t button, std::uint8_t mode, std::int16_t slot) {
        return PlayerMerchant{{1,2}, {9}, Action::click, 0, button, mode, slot};
    };
    auto bag = click(1,0,35);
    bag.bundle_index = 255;
    auto toss = click(1,4,2);
    toss.sneaking = true;
    for (const auto& request : {bag, toss, click(0,0,-999), click(2,3,2), click(4,5,-999),
                                click(5,5,0), click(6,5,-999), click(0,6,1), click(40,2,0)}) {
        const auto tick = input(request);
        auto encoded = encode_tick_input(tick);
        const auto wide = std::byte{238}, small = std::byte{186};
        require(request.valid() && encoded[20] == (request.extended() ? wide : small) &&
                decode_tick_input(encoded) == tick, "all click shapes keep the original merchant identity");
        encoded[20] = request.extended() ? small : wide;
        require(!decode_tick_input(encoded), "the pose and bundle fields cannot be confused with the next action");
    }
    bag.slot = 2;
    toss.mode = 1;
    require(!bag.valid() && !toss.valid() && !click(5,5,-999).valid() && !click(3,5,1).valid() &&
            !click(0,3,3).valid() && !click(1,0,39).valid() && !click(0,7,1).valid(),
            "reject impossible click and result-slot metadata");
}
} // namespace
