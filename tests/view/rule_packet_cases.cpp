// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <array>

// Recorded on both official servers (gamerules, death): the rules clients
// mirror, and the rule that hides death messages.
namespace circuit::test::avatar {
namespace {
constexpr const char* versions[]{"java-1.21.4", "java-1.21.8"};

struct Pair : Host {
    net::ConnId other{};
    std::size_t offset{};
    explicit Pair(const char* version) : Host(version, portal_rules, nullptr, 0, true) {
        join();
        tick();
    }
    void bob() {
        const auto peer = network.connect(bundle.protocol);
        other = peer->id();
        offset = 0;
        network.admit({peer, {protocol::Uuid{2, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(other, play("accept_teleportation").varint(1).take());
        tick();
    }
};

CIRCUIT_TEST("each write of a mirrored rule tells every player before the reply") {
    for (auto version : versions) {
        Pair h(version);
        h.bob();
        const std::vector kinds{h.packet("game_event"), h.packet("entity_event"), h.packet("system_chat")};
        const auto run = [&](std::string_view rule, Bytes mine, Bytes theirs) {
            for (int repeat = 0; repeat < 2; ++repeat) {
                h.selected({});
                h.selected(h.other, h.offset, {});
                h.command("gamerule " + std::string(rule));
                h.tick();
                const auto own = h.selected(kinds);
                require(own.size() == 2 && own.front() == mine && own.back() != mine, rule);
                const auto seen = h.selected(h.other, h.offset, kinds);
                require(!seen.empty() && seen.front() == theirs, "everyone else");
            }
        };
        const auto a = h.sessions.find(h.id)->number, b = h.sessions.find(h.other)->number;
        run("doImmediateRespawn true", h.wire.game_event(11, 1), h.wire.game_event(11, 1));
        run("doImmediateRespawn false", h.wire.game_event(11, 0), h.wire.game_event(11, 0));
        run("doLimitedCrafting true", h.wire.game_event(12, 1), h.wire.game_event(12, 1));
        run("doLimitedCrafting false", h.wire.game_event(12, 0), h.wire.game_event(12, 0));
        run("reducedDebugInfo true", h.wire.entity_event(a, 22), h.wire.entity_event(b, 22));
        run("reducedDebugInfo false", h.wire.entity_event(a, 23), h.wire.entity_event(b, 23));
    }
}

CIRCUIT_TEST("a login carries the rules that clients mirror") {
    for (auto version : versions) {
        const auto flags = [&](bool set) {
            Pair h(version);
            if (set)
                for (auto rule : {"doImmediateRespawn", "doLimitedCrafting", "reducedDebugInfo"})
                    h.command("gamerule " + std::string(rule) + " true");
            h.tick();
            h.bob();
            const auto login = h.selected(h.other, h.offset, {h.packet("login")}).at(0);
            protocol::Reader in(login);
            in.varint().value();
            in.i32().value();
            require(!in.boolean().value(), "not hardcore");
            for (int n = in.varint().value(); n > 0; --n) in.string().value();
            for (int i = 0; i < 3; ++i) in.varint().value();
            const bool reduced = in.boolean().value(), screen = in.boolean().value(), limited = in.boolean().value();
            return std::array{reduced, screen, limited};
        };
        require(flags(false) == std::array{false, true, false}, "defaults");
        require(flags(true) == std::array{true, false, true}, "all three changed");
    }
}

CIRCUIT_TEST("without death messages the victim gets an empty screen text and nobody a chat line") {
    for (auto version : versions) {
        Pair h(version);
        h.bob();
        h.command("gamerule showDeathMessages false");
        h.tick();
        h.selected({});
        h.selected(h.other, h.offset, {});
        h.command("kill Alice");
        h.tick();
        h.tick();
        const auto screen = h.selected({h.packet("player_combat_kill")});
        require(screen == std::vector<Bytes>{h.wire.combat_kill(h.sessions.find(h.id)->number,
                                                               protocol::nbt::Tag::string(""))}, "empty text");
        for (const auto& line : h.selected(h.other, h.offset, {h.packet("system_chat")}))
            require(std::string(reinterpret_cast<const char*>(line.data()), line.size()).find("death.") == std::string::npos,
                    "no death in the chat");
    }
}

// Recorded on 1.21.8 (spectator): the mode menu's own packet.
CIRCUIT_TEST("the mode packet of protocol 772 works like the command for operators alone") {
    for (const bool allowed : {true, false}) {
        Host h("java-1.21.8", portal_rules, nullptr, 0, allowed);
        h.join();
        h.tick();
        h.selected({});
        const std::vector kinds{h.packet("system_chat"), h.packet("game_event")};
        h.input(h.play("change_game_mode").varint(1).take());
        h.tick();
        const auto answers = h.selected(kinds).size();
        h.tick();
        require(h.engine->player(player)->avatar->game_mode == (allowed ? 1 : 0) && (answers > 0) == allowed, "creative when allowed");
        h.selected({});
        h.input(h.play("change_game_mode").varint(1).take());
        h.tick();
        require(h.selected(kinds).empty(), "the same mode again has no answer");
    }
}
} // namespace
} // namespace circuit::test::avatar
