// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../oracle/oracle_engine.hpp"
#include <stdexcept>

namespace circuit::test::avatar {
namespace {
constexpr auto games = {"java-1.21.4", "java-1.21.8"};

void join(Host& h) {
    h.join();
    h.tick();
    h.selected({});
    require(!h.sessions.can_commit_teleports(), "the empty queue has no early work");
}

void prepare(Host& h) {
    h.sessions.process(h.network, h.out, *h.engine);
    h.sessions.prepare_tick(*h.engine);
    h.out.flush();
    require(h.selected({h.packet("player_position")}).empty(), "a request alone cannot confirm its position");
}

void finish(Host& h, const runtime::CommandPrefix& group) {
    h.engine->advance(h.queue.drain());
    std::vector<TraceRecord> seen;
    h.sessions.publish(*h.engine, h.out, [&](const auto& event) { seen.push_back(event); });
    h.out.flush();
    require(h.engine->time() == group.target && seen == h.engine->events() && seen.size() >= group.events.size() &&
            std::ranges::equal(group.events, std::span{seen}.first(group.events.size())),
            "normal publication observes every prefix verdict once");
}

void deny(Host& h, const std::vector<Command>& commands, const runtime::CommandPrefix& group) {
    bool refused = false;
    try { h.sessions.commit_teleports(commands, group, h.out); }
    catch (const std::logic_error&) { refused = true; }
    h.out.flush();
    require(refused && h.selected({h.packet("player_position")}).empty(), "reject before the first position packet");
}

CIRCUIT_TEST("a local teleport can confirm an applied position before close and waits for the matching client reply") {
    for (auto game : games) for (auto rules : {player_rules, portal_rules})
        for (const auto& factory : {runtime::server_engine_factory(), runtime::strict_engine_factory(),
                                    oracle::oracle_engine_factory()}) {
            Host h(game, rules, nullptr, 1, true, {}, false, 2, false, factory);
            join(h);
            const auto packet = h.packet("player_position");
            const Vec3 near{1.5, 0., 0.5};
            h.command("tp 1 0 0");
            prepare(h);
            const auto before = h.engine->time();
            require(h.sessions.can_commit_teleports() && h.queue.size() == 1 && h.sessions.can_commit_teleports(),
                    "checking a local move is non-destructive");
            auto commands = h.queue.drain();
            auto group = h.engine->apply_command_prefix(commands);
            require(group.events.size() == 1 && group.events[0].kind == TraceKind::command_applied, "actual verdict");
            h.sessions.commit_teleports(commands, group, h.out);
            h.out.flush();
            require(h.selected({packet}) == std::vector<Bytes>{h.wire.player_position(2, near, 0, 0)} &&
                    h.engine->time() == before && h.sessions.find(h.id)->awaiting_position,
                    "position emitted before time advances without assuming client confirmation");
            deny(h, commands, group);
            h.confirm(1);
            finish(h, group);
            require(h.selected({packet}).empty() && h.sessions.find(h.id)->awaiting_position, "no duplicate on close");
            h.tick();
            require(h.sessions.find(h.id)->awaiting_position, "stale login confirmation ignored");
            h.confirm(2);
            h.tick();
            require(!h.sessions.find(h.id)->awaiting_position, "correct confirmation accepts movement");

            h.command("teleport @s -17 0 0");
            prepare(h);
            require(h.sessions.can_commit_teleports() && h.queue.size() == 5, "the move needs both ticket pairs");
            commands = h.queue.drain();
            group = h.engine->apply_command_prefix(commands);
            require(group.events.size() == 5 && std::ranges::all_of(group.events, [](const auto& event) {
                return event.kind == TraceKind::command_applied;
            }), "both tickets and presence applied");
            h.sessions.commit_teleports(commands, group, h.out);
            h.out.flush();
            require(h.selected({packet}) == std::vector<Bytes>{h.wire.player_position(3, {-16.5, 0, 0.5}, 0, 0)},
                    "one confirmation for all five commands");
            h.confirm(3);
            finish(h, group);
            require(h.selected({packet}).empty() && h.sessions.find(h.id)->awaiting_position,
                    "a queued confirmation stays in the inbox while the tick is open");
            h.tick();
            require(!h.sessions.find(h.id)->awaiting_position, "consume the queued confirmation after publication");
        }
}

CIRCUIT_TEST("a teleport prefix verifies each ticket, target, root and verdict before delivery") {
    for (auto game : games) {
        Host h(game, player_rules, nullptr, 1, true);
        join(h);
        h.command("tp 17 0 0");
        prepare(h);
        require(h.sessions.can_commit_teleports(), "valid teleport control");
        auto commands = h.queue.drain();
        const auto receipt = h.engine->apply_command_prefix(commands);
        const auto bad_command = [&](auto edit) { auto copy = commands; edit(copy); deny(h, copy, receipt); };
        bad_command([](auto& c) { c.pop_back(); });
        bad_command([](auto& c) { contracts::get<RemoveTicket>(c[0].body).ticket++; });
        bad_command([](auto& c) { contracts::get<AddTicket>(c[2].body).radius++; });
        bad_command([](auto& c) { contracts::get<AddTicket>(c[3].body).center.x--; });
        bad_command([](auto& c) { contracts::get<PlayerPresence>(c.back().body).player.hi++; });
        bad_command([](auto& c) { contracts::get<PlayerPresence>(c.back().body).position.x++; });
        bad_command([](auto& c) { c[1].dimension = DimensionId::the_end; });
        bad_command([](auto& c) { c[0].admission++; });
        const auto bad_receipt = [&](auto edit) { auto copy = receipt; edit(copy); deny(h, commands, copy); };
        bad_receipt([](auto& r) { r.target--; });
        bad_receipt([](auto& r) { r.first_root++; });
        bad_receipt([](auto& r) { r.events.pop_back(); });
        bad_receipt([](auto& r) { r.events.back().key.root--; });
        bad_receipt([](auto& r) { r.events.back().a--; });
        bad_receipt([](auto& r) { r.events.back().kind = TraceKind::player_hurt; });
        for (const bool slot : {false, true}) {
            // Consequences of a relocation belong to the closed tick.
            auto more = receipt;
            if (slot) more.slots.push_back({player, 0, {}});
            else {
                auto extra = more.events.back();
                ++extra.key.seq;
                extra.kind = TraceKind::block_changed;
                more.events.push_back(extra);
            }
            h.sessions.commit_teleports(commands, more, h.out);
            h.out.flush();
            require(h.selected({h.packet("player_position")}).empty(), "no early position");
        }
        h.sessions.commit_teleports(commands, receipt, h.out);
        h.out.flush();
        require(h.selected({h.packet("player_position")}).size() == 1, "failed validation consumed nothing");
        finish(h, receipt);
    }
}

CIRCUIT_TEST("mixed, turning and frozen teleport inputs defer to the regular tick") {
    for (auto game : games) {
        const auto defer = [&](auto request) {
            Host h(game, portal_rules, nullptr, 1, true);
            join(h);
            request(h);
            prepare(h);
            const auto count = h.queue.size();
            require(count && !h.sessions.can_commit_teleports() && h.queue.size() == count,
                    "an ineligible teleport keeps all admissions");
            h.engine->advance(h.queue.drain());
            h.sessions.publish(*h.engine, h.out);
            h.out.flush();
        };
        defer([](Host& h) { h.command("tp @s 1 0 0 0 0"); });
        defer([](Host& h) { h.command("tp @s 650 0 0 45 0"); });
        defer([](Host& h) { h.command("tp @s 1 0 0 facing 5 0 0"); });
        defer([](Host& h) { h.move(0.6); h.command("tp 1 0 0"); });
        defer([](Host& h) { h.command("tp 1 0 0"); h.command("tp 2 0 0"); });
        defer([](Host& h) { h.command("tp 1 0 0"); h.queue.admit(SetDayTime{40}).value(); });
        defer([](Host& h) { h.queue.admit(PlayerPresence{player, spawn}).value(); });
        defer([](Host& h) { h.sessions.ticking({10, false, 0}, view::Sessions::TickNotice::state, h.out);
                            h.command("tp 1 0 0"); });
        defer([](Host& h) { h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::state, h.out);
                            h.command("tp 1 0 0"); });
    }
}

CIRCUIT_TEST("a teleport that ends a sleep or a ride is shown by the regular tick") {
    for (auto game : games) for (const bool ride : {false, true}) {
        Host h(game, portal_rules, nullptr, 1, true);
        join(h);
        constexpr BlockPos foot{1, 0, 1}, head{1, 0, 2};
        if (ride) {
            h.tick({place({0, 0, 2}, blocks::stone()), place({0, 1, 2}, blocks::rail()),
                    SummonEntity{"minecraft:minecart", {.5, 1.0625, 2.5}, {}}});
            const auto cart = h.selected({h.packet("add_entity")});
            require(cart.size() == 1, "a visible cart");
            h.input(h.play("interact").varint(protocol::open_packet(cart.front())->fields.varint().value())
                     .varint(0).varint(0).boolean(false).take());
            h.tick();
            h.confirm(2);
        } else {
            h.tick({SetGameRule{"doDaylightCycle", 0}, SetDayTime{18000},
                    place(foot, registry_block("red_bed", {{"facing", "south"}, {"part", "foot"}})),
                    place(head, registry_block("red_bed", {{"facing", "south"}, {"part", "head"}}))});
            h.input(h.play("use_item_on").varint(0).position({1, 0, 1}).varint(1).f32(.5f).f32(.5625f).f32(.5f)
                     .boolean(false).boolean(false).varint(1).take());
        }
        h.tick();
        const auto held = [&] {
            const auto a = h.engine->player(player)->avatar.value();
            return ride ? a.vehicle.value != 0 : a.sleeping_at.has_value();
        };
        require(held(), "asleep or aboard");
        (void)h.selected({});
        h.command("tp 5 0 5");
        prepare(h);
        const auto count = h.queue.size();
        require(count && !h.sessions.can_commit_teleports() && h.queue.size() == count, "no early commit");
        h.tick();
        const auto packet = h.packet("player_position");
        require(!held() && h.engine->player(player)->avatar->position == Vec3{5.5, 0, 5.5}, "relocated");
        require(h.selected({packet}).size() == 1 && h.sessions.find(h.id), "one position after the tick");
    }
}

CIRCUIT_TEST("a later authoritative move replaces an early relocation and invalidates its confirmation") {
    for (auto game : games) {
        Host h(game, portal_rules, nullptr, 1, true);
        join(h);
        const auto packet = h.packet("player_position");
        h.command("tp 1 0 0");
        prepare(h);
        require(h.sessions.can_commit_teleports(), "eligible first move");
        const auto commands = h.queue.drain();
        const auto receipt = h.engine->apply_command_prefix(commands);
        h.sessions.commit_teleports(commands, receipt, h.out);
        h.out.flush();
        require(h.selected({packet}) == std::vector<Bytes>{h.wire.player_position(2, {1.5, 0, 0.5}, 0, 0)},
                "the first position is already visible");
        // Model an additional simulation-side relocation, without a new network receive.
        const Vec3 final{2.5, 0, 0.5};
        h.queue.admit(PlayerPresence{player, final}).value();
        finish(h, receipt);
        require(h.selected({packet}) == std::vector<Bytes>{h.wire.player_position(3, final, 0, 0)},
                "publish corrects a changed position");
        h.confirm(2);
        h.tick();
        require(h.sessions.find(h.id)->awaiting_position, "a superseded correction cannot unlock the later one");
        h.confirm(3);
        h.tick();
        require(!h.sessions.find(h.id)->awaiting_position, "confirm the corrected position");
    }
}

CIRCUIT_TEST("refusing an actual ticket in one teleport defers every recipient until the tick closes") {
    for (auto game : games) for (bool missing : {false, true}) {
        Host h(game, player_rules, nullptr, 1, true);
        join(h);
        auto bob = h.network.connect(h.bundle.protocol);
        h.network.admit({bob, {protocol::Uuid{8, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(bob->id(), h.play("accept_teleportation").varint(1).take());
        h.tick();
        if (missing) h.tick({RemoveTicket{h.sessions.find(bob->id())->ticket + 1}});
        h.selected({});
        std::size_t offset = h.network.delivered(bob->id()).frames.size();
        const auto position = h.packet("player_position");
        h.command("tp 1 0 0");
        h.network.receive(bob->id(), h.play("chat_command").string("tp -1 0 0", 32767).take());
        prepare(h);
        require(h.sessions.can_commit_teleports() && h.queue.size() == 6, "two complete personal groups");
        const auto commands = h.queue.drain();
        const auto receipt = h.engine->apply_command_prefix(commands);
        require(receipt.events.size() == 6 &&
                (receipt.events[2].kind == TraceKind::command_rejected) == missing &&
                receipt.events.back().kind == TraceKind::command_applied, "real ticket and presence verdicts");
        h.sessions.commit_teleports(commands, receipt, h.out);
        h.out.flush();
        const std::vector<Bytes> a{h.wire.player_position(2, {1.5, 0, 0.5}, 0, 0)};
        const std::vector<Bytes> b{h.wire.player_position(2, {-0.5, 0, 0.5}, 0, 0)};
        const auto early_a = h.selected({position});
        const auto early_b = h.selected(bob->id(), offset, {position});
        require(missing ? early_a.empty() && early_b.empty() : early_a == a && early_b == b,
                "both early or both delayed, each with a personal destination");
        finish(h, receipt);
        const auto late_a = h.selected({position});
        const auto late_b = h.selected(bob->id(), offset, {position});
        require(missing ? late_a == a && late_b == b : late_a.empty() && late_b.empty(),
                "ordinary publication completes only the missing confirmations");
    }
}

CIRCUIT_TEST("a retiring connection cannot confirm a new occupant or consume another player's teleport") {
    for (auto game : games) {
        Host h(game, portal_rules, nullptr, 1, true);
        join(h);
        const auto current = h.id;
        h.command("tp 1 0 0");
        prepare(h);
        const auto commands = h.queue.drain();
        const auto receipt = h.engine->apply_command_prefix(commands);
        h.sessions.commit_teleports(commands, receipt, h.out);
        h.out.flush();
        const auto position = h.packet("player_position");
        require(h.selected({position}).size() == 1, "old player received the position");
        h.network.leave(current);
        auto bob = h.network.connect(h.bundle.protocol);
        require(bob->id().slot == current.slot && bob->id().generation != current.generation, "same connection slot");
        h.network.admit({bob, {protocol::Uuid{8, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(bob->id(), h.play("accept_teleportation").varint(2).take());
        finish(h, receipt);
        require(h.sessions.find(current) && !h.sessions.find(bob->id()), "input is not consumed while the tick is open");
        h.tick();
        std::size_t read{};
        const auto login = h.selected(bob->id(), read, {position});
        require(!h.sessions.find(current) && h.sessions.find(bob->id())->awaiting_position &&
                login == std::vector<Bytes>{h.wire.player_position(1, spawn, 0, 0)}, "new login owns its number");
        h.network.receive(bob->id(), h.play("accept_teleportation").varint(1).take());
        h.tick();
        require(!h.sessions.find(bob->id())->awaiting_position, "new login accepts its own reply");
        h.join();
        h.read = 0;
        h.tick();
        h.selected({});
        h.command("tp Bob 3 0 0");
        prepare(h);
        require(!h.sessions.can_commit_teleports() && h.queue.size() == 1, "foreign targets require normal processing");
    }
}

CIRCUIT_TEST("prior camera recordings and unconfirmed movement stay outside the early teleport path") {
    for (auto game : games) {
        Host legacy(game, player_rules, nullptr, 1, true, {}, false, 2, false, runtime::server_engine_factory(),
                    std::numeric_limits<std::size_t>::max(), view::ChunkProjection::first_generation);
        join(legacy);
        legacy.command("tp 1 0 0");
        prepare(legacy);
        require(!legacy.sessions.can_commit_teleports() && legacy.queue.size() == 1, "historical projection");
        Host h(game, player_rules, nullptr, 1, true);
        join(h);
        h.command("tp 1 0 0");
        h.tick();
        require(h.sessions.find(h.id)->awaiting_position, "prior relocation not confirmed");
        h.selected({});
        h.command("tp 2 0 0");
        prepare(h);
        require(!h.sessions.can_commit_teleports() && h.queue.size() == 1, "wait for the active confirmation");
    }
}
} // namespace
} // namespace circuit::test::avatar
