// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/trial_cell.hpp>
#include <algorithm>

namespace {
using namespace circuit::contracts;
using namespace circuit::gameplay;
using circuit::test::require;

CIRCUIT_TEST("extended replay 298 carries the eye of ender independent of its displayed item") {
    SummonEntity eye{"minecraft:eye_of_ender",{.5,64.,.5},{.5,.1,-.5}};
    auto& d = eye.eye.emplace();
    d.item = {1,1};
    d.glowing = true;
    d.tags = {"signal"};
    CommandQueue q;
    require(q.admit(eye,DimensionId::overworld) == 1,"eye accepted");
    TickInput tick{15,q.drain()};
    auto bytes = encode_tick_input(tick);
    require(bytes.at(20) == std::byte{255} && bytes.at(21) == std::byte{42} && bytes.at(22) == std::byte{1} &&
            decode_tick_input(bytes) == tick,"eye admission round trip");
    for (std::size_t n = 0; n < bytes.size(); ++n)
        require(!decode_tick_input(std::span(bytes).first(n)),"truncated eye command");
    d.pitch = 91.f;
    require(!q.admit(eye,DimensionId::overworld),"invalid eye rotation");
}

CIRCUIT_TEST("display matrices, stack and tags travel on extended replay 294") {
    SummonEntity display{"minecraft:item_display", {1.,69.,2.}, {.1,.2,.3}};
    auto& e = display.exhibit.emplace();
    e.tags = {"pivot"};
    e.object.item = {1,5};
    auto& d = e.object.transform;
    d.left = {0.f,0.f,1.f,0.f};
    d.translation = {1.f,2.f,-3.f};
    d.scale = {1.f,0.f,4.f};
    d.sky = 15;
    d.light = 0;
    d.start = -3;
    d.teleport = 59;
    CommandQueue q;
    require(q.admit(display,DimensionId::overworld) == 1,"display admission");
    TickInput tick{19,q.drain()};
    auto bytes = encode_tick_input(tick);
    require(bytes.at(20) == std::byte{255} && bytes.at(21) == std::byte{38} && bytes.at(22) == std::byte{1} &&
            decode_tick_input(bytes) == tick,"display projection");
    for (std::size_t n = 0; n < bytes.size(); ++n)
        require(!decode_tick_input(std::span(bytes).first(n)),"truncated exhibit command");
    d.teleport = 60;
    require(!q.admit(display,DimensionId::overworld),"unclamped teleport");
    d.teleport = 0;
    e.object.caption.flags = 4;
    require(!q.admit(display,DimensionId::overworld),"disjoint content");
}

CIRCUIT_TEST("hanging entities use replay extension 293 without dropping frame state") {
    SummonEntity request{"minecraft:item_frame", {1.5,69.,2.5}, {}};
    auto& p = request.hanging.emplace();
    auto& d = p.object;
    d.cell = {1,69,2};
    d.face = Direction::down;
    d.invisible = d.fixed = true;
    d.chance = .375f;
    d.rotation = 7;
    p.tags = {"cell","entry"};
    CommandQueue q;
    require(q.admit(request,DimensionId::overworld) == 1,"admission");
    TickInput tick{91,q.drain()};
    const auto bytes = encode_tick_input(tick);
    require(bytes.at(20) == std::byte{255} && bytes.at(21) == std::byte{37} && bytes.at(22) == std::byte{1} &&
            decode_tick_input(bytes) == tick && !supports_extensions(tick.commands,player_rules),"empty frame with rotation");
    for (std::size_t n = 0; n < bytes.size(); ++n)
        require(!decode_tick_input(std::span(bytes).first(n)),"truncated hanging command");
    d.rotation = 8;
    require(!q.admit(request,DimensionId::overworld),"invalid rotation");
    d.rotation = 0;
    request.fangs.emplace();
    require(!q.admit(request,DimensionId::overworld),"incompatible summon payload");
}

CIRCUIT_TEST("evoker fangs preserve negative warmup, flags and UUID in extended command 262") {
    SummonEntity bite{"minecraft:evoker_fangs", {1.5, 69., 2.5}, {.25, .2, 0.}};
    auto& j = bite.fangs.emplace();
    j.owner = {0x8123456789abcdefULL, 11};
    j.warmup = -7;
    j.yaw = -20.5f;
    j.pitch = -8.f;
    j.tags = {"claw", "jaw"};
    j.no_gravity = j.on_ground = true;
    bite.fire = -1;
    CommandQueue q;
    require(q.admit(bite, DimensionId::overworld) == 1, "admission");
    TickInput tick{11, q.drain()};
    const auto bytes = encode_tick_input(tick);
    require(bytes.at(20) == std::byte{255} && bytes.at(21) == std::byte{6} && bytes.at(22) == std::byte{1} &&
            decode_tick_input(bytes) == tick, "signed fields and full key");
    for (std::size_t n = 0; n < bytes.size(); ++n)
        require(!decode_tick_input(std::span(bytes).first(n)), "truncated fang command");
    require(!supports_extensions(tick.commands, player_rules), "portal rules only");
    j.tags.push_back("jaw");
    require(!q.admit(bite), "duplicate tags");
    j.tags.clear();
    bite.ominous_item.emplace();
    require(!q.admit(bite), "disjoint payloads");
}

CIRCUIT_TEST("brush strokes use tag 254 and configured excavations use the canonical wide tag") {
    constexpr BlockPos at{3, 5, 7};
    PlayerUse hand{{8, 91}, offhand_slot, at, Direction::north, Direction::south, Direction::south, false, true, 1, 0};
    hand.brush_only = true;
    hand.wear_stream = 0;
    SetBlock set{at, 2, {}, true};
    set.treasure = Brushable{Excavation{{}, "minecraft:archaeology/desert_well", -179}};
    for (bool placement : {false, true}) {
        CommandQueue q;
        require(q.admit(placement ? CommandBody{set} : CommandBody{hand}, DimensionId::the_end) == 1, "admitted");
        TickInput tick{501, q.drain()};
        auto bytes = encode_tick_input(tick);
        require(bytes.at(20) == (placement ? std::byte{255} : std::byte{254}) && decode_tick_input(bytes) == tick,
                "independent layout with position and hand state");
        for (std::size_t n = 0; n < bytes.size(); ++n)
            require(!decode_tick_input(std::span(bytes).first(n)), "truncated excavation");
        if (placement) {
            require(bytes[21] == std::byte{255} && bytes[22] == std::byte{}, "little endian extension id");
            bytes[21] = std::byte{254};
            require(!decode_tick_input(bytes), "reject an escaped one-byte tag");
        }
        require(!supports_extensions(tick.commands, player_rules), "previous rules have no brush action");
    }
    CommandQueue invalid;
    hand.sign_only = true;
    require(!invalid.admit(hand), "a stroke cannot fall back to a sign");
    set.treasure = Brushable{Excavation{{}, {}, 0, 1, Direction::up, 11, 41}};
    require(!invalid.admit(set), "operator input cannot manufacture accumulated strokes");
}

CIRCUIT_TEST("trial commands keep constrained hands, configured cells and suspended items in distinct replay tags") {
    const auto single = [](const CommandBody& body, std::byte tag) {
        CommandQueue q;
        require(q.admit(body, DimensionId::the_nether) == 1, "trial command admitted");
        TickInput tick{1, q.drain()};
        const auto bytes = encode_tick_input(tick);
        require(bytes.at(20) == tag && decode_tick_input(bytes) == tick, "dedicated trial replay tag");
        for (std::size_t n = 0; n < bytes.size(); ++n)
            require(!decode_tick_input(std::span(bytes).first(n)), "incomplete trial command");
        require(!supports_extensions(tick.commands, player_rules), "legacy rules reject new operation");
        for (auto release : {"java-1.21.4", "java-1.21.8"}) {
            const auto& b = **BundleRegistry::select_for_replay(release, portal_rules);
            ReplayLog log{release, std::string(portal_rules), 12, {tick}, std::string(b.rules->block_registry)};
            require(decode_replay(encode_replay(log).value()) == log, "both current releases");
        }
    };
    constexpr PlayerKey user{8, 91};
    constexpr BlockPos at{2, 65, 4};
    PlayerUse use{user, offhand_slot, at, Direction::up, Direction::east, Direction::east, false, true, 3, 3};
    use.trial_egg_only = true;
    single(use, std::byte{174});
    use.trial_egg_only = false;
    use.vault_key_only = true;
    single(use, std::byte{175});
    use.trial_egg_only = true;
    CommandQueue invalid;
    require(!invalid.admit(use), "two mutually exclusive item actions");
    SetBlock set{at, 2, {}, true};
    set.trial = trial_cell::empty(trial_cell::Kind::spawner);
    single(set, std::byte{176});
    set.trial = trial_cell::empty(trial_cell::Kind::vault);
    single(set, std::byte{177});
    set.command_placement = false;
    require(!invalid.admit(set), "raw writes cannot smuggle vault state");
    SummonEntity drop{"minecraft:ominous_item_spawner", {1.5, 69., 2.5}, {.25, .2, 0.}};
    auto& o = drop.ominous_item.emplace();
    o.item = {items::egg, 2};
    o.tags = {"one", "two"};
    o.after = -9;
    o.yaw = 45.f;
    o.pitch = 8.f;
    o.silent = o.glowing = o.no_gravity = true;
    single(drop, std::byte{187});
    o.tags.push_back("one");
    require(!invalid.admit(drop), "duplicate tags");
    o.tags.clear();
    drop.type = "minecraft:arrow";
    require(!invalid.admit(drop), "mismatched actor type");
}

CIRCUIT_TEST("trial records reject duplicate players, invalid weight ranges, and ambiguous trailing bytes") {
    trial::Spawner s;
    s.players = {{2, 1}, {2, 1}};
    require(!trial::Record(s).valid(), "unique registration");
    s.players.pop_back();
    s.items = {{{items::arrow, 1}, INT32_MAX}, {{items::egg, 1}, 1}};
    require(!trial::Record(s).valid(), "selection fits a signed draw");
    s.items.front().weight = 0;
    require(!trial::Record(s).valid(), "zero weight");
    s.items.clear();
    const trial::Record r(s);
    auto bytes = trial::encode(r);
    require(trial::decode(bytes, false) == r, "default config and player list");
    bytes.push_back(std::byte{});
    require(!trial::decode(bytes, false), "trailing data");
    trial::Vault vault;
    vault.activation = 4.5001;
    require(!trial::Record(vault).valid(), "activation cannot exceed deactivation");
    vault.activation = 4;
    vault.rewarded.resize(trial::max_players + 1);
    require(!trial::Record(vault).valid(), "bounded history");
}
} // namespace
