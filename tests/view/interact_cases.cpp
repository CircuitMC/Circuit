// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/server/refusal.hpp"

namespace circuit::test::avatar {
namespace {
constexpr auto releases = {"java-1.21.4", "java-1.21.8"};

// This connection has no entity with this network number.
void unknown(Host& h, bool point) {
    auto w = h.play("interact");
    w.varint(321).varint(point ? 2 : 0);
    if (point) w.f32(-0.5f).f32(1.5f).f32(0);
    h.input(w.varint(point ? 1 : 0).boolean(true).take());
}

CIRCUIT_TEST("entity interaction with no target keeps arrival order and stays out of fallback") {
    for (auto version : releases) for (const auto rules : {identity_rules, player_rules}) {
        Host h(version, rules);
        h.network.ready_clients = false; // every packet counts here
        h.join();
        h.tick();
        h.command("first");
        unknown(h, true);
        h.input(h.play("client_information").string("en_us").i8(2).varint(0).boolean(true)
                   .u8(17).varint(1).boolean(false).boolean(true).varint(0).take());
        unknown(h, false);
        h.command("last");
        std::vector<std::uint64_t> arrivals;
        const auto dispatch = [&](std::uint64_t arrival, const auto& p, const server::Intent& intent) {
            const auto* command = std::get_if<server::intent::Command>(&intent);
            require(command && command->text == (arrivals.empty() ? "first" : "last"), "only original commands dispatched");
            require(!p.sneaking && p.allow_server_listings == !arrivals.empty(), "settings applied in order without a pose change");
            arrivals.push_back(arrival);
        };
        require(h.sessions.process(h.network, h.out, *h.engine, dispatch) == 7 &&
                arrivals == decltype(arrivals){3, 7} && !h.queue.size(), "cutoff includes both ignored packets");
        require(h.sessions.process(h.network, h.out, *h.engine, dispatch) == 7 && arrivals.size() == 2, "no deferred dispatch");
    }
}

CIRCUIT_TEST("malformed entity interaction closes the session before any following input") {
    for (auto version : releases) for (int action : {0, 1, 2}) {
        Host h(version, identity_rules);
        h.join();
        h.tick();
        auto w = h.play("interact");
        w.varint(1).varint(action);
        if (action == 2) w.f32(0).f32(0).f32(0);
        if (action != 1) w.varint(0);
        h.input(w.boolean(false).u8(0).take());
        h.command("not dispatched");
        bool seen = false;
        h.sessions.process(h.network, h.out, *h.engine, [&](auto, const auto&, const auto&) { seen = true; });
        h.out.flush();
        require(!seen && !h.sessions.find(h.id) && h.network.delivered(h.id).kicked ==
                    server::refusal::generic(server::refusal::oversized("play", "interact", 1)),
                "trailing data is rejected on all three forms");
    }
}

CIRCUIT_TEST("unknown entity interaction between paired bucket inputs does not consume the block hit") {
    for (auto version : releases) for (auto rules : {identity_rules, player_rules}) {
        Host h(version, rules, nullptr, 1, true);
        h.join();
        h.tick();
        h.give(36, items::water_bucket);
        h.tick();
        h.command("gamemode survival");
        h.tick();
        h.input(h.play("use_item_on").varint(0).position({0, -1, 2}).varint(1).f32(0.5f).f32(1).f32(0.5f)
                   .boolean(false).boolean(false).varint(1).take());
        h.tick();
        unknown(h, true);
        unknown(h, false);
        h.input(h.play("use_item").varint(0).varint(2).f32(0).f32(rules == player_rules ? 39 : 0).take());
        h.tick();
        require(h.engine->block(level, {0, 0, 2})->is(BlockType::water) &&
                h.engine->player(player)->slots[36].item == items::bucket, "same-hand use across one cutoff");
    }
}

CIRCUIT_TEST("unknown entity interaction preserves cancellation and delayed digging under identity rules") {
    for (auto version : releases) {
        Host h(version, identity_rules, nullptr, 1, true);
        h.join();
        h.tick();
        const BlockPos at{0, 0, 2};
        const auto web = registry_block("cobweb");
        h.give(36, items::shears);
        h.tick({place(at, web)});
        h.command("gamemode survival");
        h.tick();
        int sequence{};
        const auto dig = [&](int status) {
            h.input(h.play("player_action").varint(status).position({at.x, at.y, at.z}).i8(1).varint(++sequence).take());
        };
        for (bool cancel : {true, false}) {
            dig(0);
            unknown(h, true);
            dig(2);
            h.tick();
            require(h.engine->block(level, at) == web, "early finish waits for progress");
            unknown(h, false);
            if (cancel) dig(1);
            for (int i = 0; i < 16; ++i) h.tick();
            require(h.engine->block(level, at) == (cancel ? web : blocks::air()) &&
                    h.engine->player(player)->slots[36].damage == (cancel ? 0 : 1), "exactly one break and one wear");
        }
    }
}

CIRCUIT_TEST("entity interaction attack flag does not replace the effective player state") {
    constexpr PlayerKey other{2, 9};
    for (auto version : releases) {
        const auto strike = [&](bool reported) {
            Host h(version, player_rules);
            h.join();
            auto peer = h.network.connect(h.bundle.protocol);
            const auto bob = peer->id();
            h.network.admit({peer, {protocol::Uuid{other.hi, other.lo}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
            h.network.receive(bob, h.play("accept_teleportation").varint(1).take());
            h.tick({SetPlayerSlot{other, 45, {items::by_name("minecraft:shield").value(), 1}}});
            h.network.receive(bob, h.play("move_player_pos_rot").f64(2.5).f64(0).f64(0.5).f32(90).f32(0).u8(1).take());
            h.tick();
            h.network.receive(bob, h.play("use_item").varint(1).varint(1).f32(0).f32(0).take());
            for (int i = 0; i < 9; ++i) h.tick();
            h.input(h.play("player_command").varint(1).varint(h.bundle.protocol == 769 ? 3 : 1).varint(0).take());
            h.input(h.play("interact").varint(2).varint(1).boolean(reported).take());
            h.sessions.process(h.network, h.out, *h.engine);
            const auto commands = h.queue.drain();
            require(commands.size() == 1 && !h.sessions.find(h.id)->sneaking, "a single attack, no pose update");
            return contracts::get<PlayerAttack>(commands.front().body);
        };
        const auto hit = strike(false);
        require(hit == strike(true) && hit.player == player && hit.target == other && hit.shield_slot == 45 &&
                hit.sprinting && hit.charge_ticks > 0, "same target, slot, charge and sprint");
    }
}
} // namespace
} // namespace circuit::test::avatar
