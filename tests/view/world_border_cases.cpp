// SPDX-License-Identifier: AGPL-3.0-only
#include "scene_fixture.hpp"
#include "../../src/view/command_feedback.hpp"
#include <array>

// Recorded on both official servers (border): packets, replies and refusals.
namespace circuit::test::avatar {
namespace {
using namespace view::command_feedback;
constexpr const char* versions[]{"java-1.21.4", "java-1.21.8"};

struct Fence : Host {
    std::vector<int> kinds;
    explicit Fence(const char* version, std::uint8_t mode = 0) : Host(version, portal_rules, nullptr, mode, true) {
        for (auto name : {"initialize_border", "set_border_size", "set_border_lerp_size", "set_border_center",
                          "set_border_warning_distance", "set_border_warning_delay", "system_chat"})
            kinds.push_back(packet(name));
        join();
        tick();
        tick();
        selected({});
    }
    std::vector<Bytes> run(std::string_view text) {
        selected({});
        command("worldborder " + std::string(text));
        tick();
        return selected(kinds);
    }
    void accepted(std::string_view text, std::optional<Bytes> packet, const Tag& reply) {
        const auto seen = run(text);
        std::vector<Bytes> expected;
        if (packet) expected.push_back(*packet);
        expected.push_back(wire.system_chat(reply));
        require(seen == expected, text);
        require(engine->globals().border.valid(), text);
    }
    void refused(std::string_view text, const Tag& reason) {
        const auto before = engine->globals().border;
        const auto seen = run(text);
        require(!seen.empty() && seen.front() == wire.system_chat(diagnostic(text, {reason}, true).message), text);
        require(engine->globals().border == before, "nothing changed");
    }
    Tag message(std::string key, std::initializer_list<std::string_view> arguments = {}) const {
        return translated("commands.worldborder." + key, arguments.size() ? strings(arguments) : Tag{});
    }
};

CIRCUIT_TEST("the border commands answer and tell clients as recorded") {
    for (auto version : versions) {
        Fence h(version, 1); // the far centers below wound nobody
        const bool modern = h.bundle.protocol == 772;
        h.accepted("get", {}, h.message("get", {"59999968"}));
        h.accepted("set 100", h.wire.border_size(100), h.message("set.immediate", {"100.0"}));
        h.refused("set 100", h.message("set.failed.nochange"));
        h.refused("set 0.99", h.message("set.failed.small"));
        h.refused("set -5", h.message("set.failed.small"));
        h.accepted("set 50.4", h.wire.border_size(50.4), h.message("set.immediate", {"50.4"}));
        h.accepted("get", {}, h.message("get", {"50"}));
        h.accepted("set 50.9", h.wire.border_size(50.9), h.message("set.immediate", {"50.9"}));
        h.accepted("get", {}, h.message("get", {"51"}));
        h.accepted("set 300 0", h.wire.border_size(300), h.message("set.immediate", {"300.0"}));
        h.accepted("add -10", h.wire.border_size(290), h.message("set.immediate", {"290.0"}));
        h.refused("add -400", h.message("set.failed.small"));
        h.refused("add 0", h.message("set.failed.nochange"));
        h.accepted("center 0 0", h.wire.border_center(.5, .5), h.message("center.success", {"0.50", "0.50"}));
        h.accepted("center 10.5 -20", h.wire.border_center(10.5, -19.5), h.message("center.success", {"10.50", "-19.50"}));
        h.refused("center 10.5 -20", h.message("center.failed"));
        h.accepted("center ~ ~", h.wire.border_center(.5, .5), h.message("center.success", {"0.50", "0.50"}));
        h.accepted("center 29999984 0", h.wire.border_center(29999984, .5), h.message("center.success", {"29999984.00", "0.50"}));
        h.accepted("center -29999984.5 0", h.wire.border_center(-29999984, .5), h.message("center.success", {"-29999984.00", "0.50"}));
        auto limit = Tag::list(TagType::double_);
        limit.push(Tag::double_(29999984));
        h.refused("center 29999985 0", translated("commands.worldborder.set.failed.far", limit));
        h.accepted("center 0 0", h.wire.border_center(.5, .5), h.message("center.success", {"0.50", "0.50"}));
        h.accepted("damage amount 0.2", {}, h.message("damage.amount.success", {"0.20"}));
        h.accepted("damage amount 1.005", {}, h.message("damage.amount.success", {"1.00"}));
        h.refused("damage amount 1.005", h.message("damage.amount.failed"));
        h.refused("damage buffer 5", h.message("damage.buffer.failed"));
        h.accepted("damage buffer 7.5", {}, h.message("damage.buffer.success", {"7.50"}));
        require(h.engine->globals().border.damage == 1.005f && h.engine->globals().border.buffer == 7.5, "single precision");
        h.refused("warning distance 5", h.message("warning.distance.failed"));
        h.accepted("warning distance 12", h.wire.border_warning_distance(12),
                   numeric_arguments("commands.worldborder.warning.distance.success", {12}, modern));
        h.refused("warning time 15", h.message("warning.time.failed"));
        h.accepted("warning time 30", h.wire.border_warning_delay(30),
                   numeric_arguments("commands.worldborder.warning.time.success", {30}, modern));
    }
}

CIRCUIT_TEST("malformed border commands point at their mistake") {
    for (auto version : versions) {
        Fence h(version);
        const bool modern = h.bundle.protocol == 772;
        const auto wrong = [&](std::string_view text, const Tag& reason, std::size_t cursor) {
            const auto whole = "worldborder " + std::string(text);
            const auto seen = h.run(text);
            const auto lines = diagnostic(whole, {reason, cursor}, modern);
            require(seen == std::vector{h.wire.system_chat(lines.message), h.wire.system_chat(*lines.context)}, text);
        };
        const auto bound = [](std::string key, auto kind, auto... n) {
            auto list = Tag::list(kind(0).type());
            (list.push(kind(n)), ...);
            return translated(std::move(key), std::move(list));
        };
        wrong("set", translated("command.unknown.command"), 15);
        wrong("set x", translated("parsing.double.expected"), 16);
        wrong("foo", translated("command.unknown.argument"), 12);
        wrong("damage", translated("command.unknown.command"), 18);
        wrong("set 59999969", bound("argument.double.big", Tag::double_, 59999968, 59999969), 16);
        wrong("set 5.9999968E7", translated("command.expected.separator"), 25);
        wrong("set 400 -1", numeric_arguments("argument.integer.low", {0, -1}, modern), 20);
        wrong("set 400 9223372036854775", translated("parsing.int.invalid", strings({"9223372036854775"})), 20);
        wrong("center 0", translated("argument.pos2d.incomplete"), 19);
        wrong("center ^ ^1", translated("argument.pos.mixed"), 19);
        wrong("damage amount -1", bound("argument.float.low", Tag::float_, 0, -1), 26);
        require(h.engine->globals().border == WorldBorder{}, "the border is untouched");
    }
}

CIRCUIT_TEST("a moving border passes real time and keeps the rest of its time when it is extended") {
    for (auto version : versions) {
        Fence h(version);
        h.run("set 100");
        h.accepted("set 200 10", h.wire.border_lerp(100, 200, 10000), h.message("set.grow", {"200.0", "10"}));
        // Two ticks of 50 ms, then the next command arrives with a third.
        h.tick();
        h.tick();
        require(h.engine->globals().border.size() == 101, "a hundredth of the way");
        h.accepted("add -10 5", h.wire.border_lerp(101.5, 91.5, 14850), h.message("set.shrink", {"91.5", "14"}));
        h.accepted("set 50", h.wire.border_size(50), h.message("set.immediate", {"50.0"}));
        require(!h.engine->globals().border.moving(), "at rest");
        h.tick();
        require(h.selected(h.kinds).empty(), "no packet without a command");
    }
}

CIRCUIT_TEST("a restored shrinking border counts the first interval from clock zero") {
    for (auto version : versions) {
        WorldDump state;
        state.next_entity_id = 1;
        state.entity_namespace = ns;
        state.border.rest(200);
        state.border.move(100, 10000);
        state.border.advance(2500);
        Host h(version, portal_rules, &state, 0, true);
        h.join();
        h.tick(); // The session clock starts at zero, independently of the saved move.
        require(h.engine->globals().border == state.border, "no time passed while the world was closed");
        h.tick();
        require(h.engine->globals().border.elapsed == 2550, "first 50 ms");
        h.selected({});
        h.command("worldborder get");
        h.tick();
        const auto reply = h.wire.system_chat(translated("commands.worldborder.get", strings({"174"})));
        require(h.selected({h.packet("system_chat")}) == std::vector<Bytes>{reply}, "the client sees the same diameter");
        const auto border = h.engine->globals().border;
        require(border.size() == 174 && border.left() == 7400, "two intervals since reopening");
    }
}

CIRCUIT_TEST("a time that passes while ticks are frozen still moves the border") {
    for (auto version : versions) {
        Fence h(version);
        h.run("set 100");
        h.run("set 200 10");
        const auto now = view::Sessions::Clock::time_point{} + std::chrono::milliseconds(50 * h.engine->time() + 5000);
        h.selected({});
        h.command("worldborder get");
        h.sessions.process(h.network, h.out, *h.engine, {}, now);
        h.out.flush();
        require(h.selected(h.kinds) == std::vector<Bytes>{h.wire.system_chat(h.message("get", {"151"}))}, "read without a tick");
        require(h.sessions.border_waits(), "a stop has something to record");
        h.sessions.prepare_tick(*h.engine);
        require(!h.sessions.border_waits(), "queued");
        h.engine->advance(h.queue.drain());
        require(h.engine->globals().border.elapsed == 5050, "the engine catches up with the next tick");
        h.sessions.publish(*h.engine, h.out);
    }
}

CIRCUIT_TEST("a border that closes in during a freeze hurts the players it passes") {
    for (auto version : versions) {
        scene::Scene h(version, 0);
        const auto at = h.sessions.find(h.id)->position;
        h.run(std::format("worldborder center {} {}", at.x + 90, at.z));
        h.run("worldborder set 200");
        scene::Frozen world(h);
        auto now = view::Sessions::Clock::time_point{} + std::chrono::milliseconds(50 * h.engine->time());
        const auto turn = [&] {
            now += std::chrono::seconds(1);
            h.sessions.process(h.network, h.out, *world.still, {}, now);
            h.sessions.prepare_frozen_players(*world.still);
            const auto commands = h.queue.drain();
            const auto receipt = h.engine->apply_command_prefix(commands);
            h.sessions.commit_prefix(commands, receipt);
            h.sessions.publish(*world.still, h.out);
            h.out.flush();
            return receipt.frozen_players.at(player).avatar->living.health;
        };
        h.command("worldborder set 100 10");
        for (int i = 0; i < 4; ++i) require(turn() == 20, "still within the buffer");
        float health = 20;
        for (int i = 0; i < 8; ++i) health = turn();
        require(health < 20, "the edge has passed the player");
    }
}

CIRCUIT_TEST("the middle of the border replaces a world spawn outside it") {
    for (auto version : versions) {
        Fence h(version);
        h.run("set 10");
        h.run("center 400 -240");
        h.tick({SetGameRule{"doImmediateRespawn", 0}, PlayerHurt{player, 1000, static_cast<std::uint8_t>(Harm::kill)}});
        h.selected({});
        h.input(h.play("client_command").varint(0).take());
        for (int i = 0; i < 4; ++i) h.tick();
        const auto body = h.engine->player(player)->avatar.value();
        require(!body.living.dead && body.position == Vec3{400.5, 0, -239.5}, "back on the ground in the middle");
        require(h.selected({h.packet("set_default_spawn_position")}).back() == h.wire.spawn_position({400, 0, -240}, 0), "clients hear the same place");

        const auto peer = h.network.connect(h.bundle.protocol);
        const auto bob = peer->id();
        h.network.admit({peer, {protocol::Uuid{2, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        for (int i = 0; i < 4; ++i) h.tick();
        const auto* guest = h.sessions.find(bob);
        require(guest && guest->position == Vec3{400.5, 0, -239.5}, "a new player lands there too");
    }
}

CIRCUIT_TEST("a new player waits until the middle of the border is loaded") {
    for (auto version : versions) {
        Fence h(version);
        h.run("set 10");
        h.run("center 400 -240");
        const auto peer = h.network.connect(h.bundle.protocol);
        const auto bob = peer->id();
        h.network.admit({peer, {protocol::Uuid{2, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.tick();
        require(!h.sessions.find(bob), "its height is not known yet");
        for (int i = 0; i < 3; ++i) h.tick();
        require(h.sessions.find(bob) && h.sessions.find(bob)->position == Vec3{400.5, 0, -239.5}, "on the ground");
        h.network.admit({h.network.connect(h.bundle.protocol), {protocol::Uuid{2, 7}.text(), "Cid", false, {}}, "en_us", 2, 127, 1});
        h.tick();
        require(h.engine->time() > 0, "a second arrival needs no wait");
    }
}

CIRCUIT_TEST("blocks beyond the border are neither dug nor used and only the sequence is answered") {
    for (auto version : versions) {
        Fence h(version, 1);
        h.run("set 4"); // blocks -2 to 1
        const auto stone = gameplay::blocks::stone();
        h.tick({place({1, 0, 0}, stone), place({2, 0, 0}, stone)});
        const std::vector answers{h.packet("block_changed_ack"), h.packet("block_update")};
        const auto dig = [&](BlockPos at, int sequence) {
            h.selected({});
            h.input(h.play("player_action").varint(0).position({at.x, at.y, at.z}).i8(1).varint(sequence).take());
            h.tick();
            return h.selected(answers);
        };
        const auto outside = dig({2, 0, 0}, 1);
        require(outside.size() == 1 && state_at(h.engine->dump(), {2, 0, 0}) == stone, "outside");
        dig({1, 0, 0}, 2);
        require(state_at(h.engine->dump(), {1, 0, 0}).is_air(), "inside");
    }
}
} // namespace
} // namespace circuit::test::avatar
