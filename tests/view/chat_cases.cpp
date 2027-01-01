// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/server/refusal.hpp"

namespace circuit::test::avatar {
namespace {

net::ConnId newcomer(Host& h, std::uint8_t visibility, bool verified = false, bool decorated = false) {
    auto peer = h.network.connect(h.bundle.protocol);
    net::JoinRequest join{peer, {protocol::Uuid{2, 4}.text(), "Bob", verified, {}}, "en_us", 2, 127, 1};
    join.chat_visibility = visibility;
    if (decorated) join.identity.properties.push_back({"extra", "fixture", {}});
    h.network.admit(std::move(join));
    h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
    return peer->id();
}

void settings(Host& h, net::ConnId id, int visibility) {
    h.network.receive(id, h.play("client_information").string("en_us").i8(2).varint(visibility)
                          .boolean(false).u8(127).varint(1).boolean(true).boolean(false).varint(0).take());
}

Bytes say(const Host& h, std::string_view text, bool sign = false, int offset = 0) {
    auto w = h.play("chat");
    w.string(text).i64(1).i64(88).boolean(sign);
    if (sign) w.raw(Bytes(256));
    w.varint(offset).u8(0).u8(0).u8(0);
    if (h.bundle.protocol == 772) w.u8(1);
    return w.take();
}

std::int64_t delivered(const Host& h, const Bytes& packet, int index, std::string_view text, protocol::Uuid sender) {
    protocol::Reader in(packet);
    require(in.varint() == h.packet("player_chat"), "player chat");
    if (h.bundle.protocol == 772) require(in.varint() == index, "recipient global index");
    require(in.uuid() == sender && in.varint() == 0 && in.boolean() == false, "unsigned sender");
    require(in.string().value() == text, "unchanged message");
    const auto stamp = in.i64().value();
    require(stamp > 1 && in.i64() == 0, "server timestamp and empty salt");
    require(in.varint() == 0 && in.boolean() == false && in.varint() == 0 && in.varint() == 1, "plain chat");
    const auto name = protocol::nbt::read_network(in).value();
    require(name.find("text") && name.find("text")->text() == (sender.high == 2 ? "Bob" : "Alice"), "sender name");
    require(in.boolean() == false && !in.remaining(), "no target or suffix");
    return stamp;
}

void disabled(const Host& h, const Bytes& packet) {
    protocol::Reader in(packet);
    require(in.varint() == h.packet("system_chat"), "system reply only");
    const auto text = protocol::nbt::read_network(in).value();
    require(text.find("color") && text.find("color")->text() == "red" && text.find("translate") &&
            text.find("translate")->text() == "chat.disabled.options", "hidden chat notice");
    require(in.boolean() == false && !in.remaining(), "no overlay");
}

CIRCUIT_TEST("offline chat keeps visibility and delivery order per receiving connection") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        h.join();
        const auto bob = newcomer(h, 1);
        h.tick();
        const int chat = h.packet("player_chat");
        const auto admissions = h.queue.next_admission();
        const auto limit = std::string(254, 'x') + "\xf0\x9f\x9a\x8b";
        h.input(say(h, ""));
        h.network.receive(bob, say(h, "  "));
        settings(h, bob, 0);
        h.input(say(h, limit));
        settings(h, h.id, 1);
        h.input(say(h, "/difficulty hard"));
        settings(h, h.id, 0);
        h.network.receive(bob, say(h, "later"));
        h.sessions.process(h.network, h.out, *h.engine, [](auto, const auto&, const auto&) {
            require(false, "chat does not enter the gameplay fallback");
        });
        h.out.flush();
        require(h.queue.next_admission() == admissions, "no gameplay commands");
        std::size_t read = 0;
        const auto a = h.selected({chat}), b = h.selected(bob, read, {chat});
        require(a.size() == 4 && b.size() == 3, "only full chat receives broadcasts");
        delivered(h, a[0], 0, "", {1, 5});
        delivered(h, a[1], 1, "  ", {2, 4});
        require(delivered(h, a[2], 2, limit, {1, 5}) == delivered(h, b[0], 0, limit, {1, 5}), "same broadcast time");
        delivered(h, b[1], 1, "/difficulty hard", {1, 5});
        require(delivered(h, a[3], 3, "later", {2, 4}) == delivered(h, b[2], 2, "later", {2, 4}), "different indices");
        h.network.leave(bob);
        const auto next = newcomer(h, 0);
        h.input(say(h, "new"));
        h.tick();
        read = 0;
        delivered(h, h.selected(next, read, {chat}).at(0), 0, "new", {1, 5});
        delivered(h, h.selected({chat}).at(0), 4, "new", {1, 5});
    }
}

CIRCUIT_TEST("offline chat hidden commands have no effect and full chat preserves local authorization") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool allow : {false, true}) {
        Host h(version, player_rules, nullptr, 0, allow);
        h.join();
        const auto bob = newcomer(h, 2);
        h.tick();
        const int chat = h.packet("player_chat"), system = h.packet("system_chat");
        auto read = h.network.delivered(bob).frames.size();
        h.read = h.network.delivered(h.id).frames.size();
        const auto control = h.play("chat_command").string("setblock 0 1 0 minecraft:stone").take();
        const auto admissions = h.queue.next_admission();
        h.input(say(h, "not visible"));
        h.network.receive(bob, control);
        h.network.receive(bob, say(h, "blocked"));
        int fallbacks = 0;
        auto dispatch = [&](auto, const auto&, const auto& intent) {
            require(std::holds_alternative<server::intent::Command>(intent), "only delegated command");
            ++fallbacks;
        };
        h.sessions.process(h.network, h.out, *h.engine, dispatch);
        h.out.flush();
        const auto messages = h.selected(bob, read, {chat, system});
        require(messages.size() == 2 && h.selected({chat, system}).size() == 1, "only the sender gets the error");
        for (const auto& packet : messages) disabled(h, packet);
        require(!fallbacks && h.queue.next_admission() == admissions, "hidden command cannot run");
        settings(h, bob, 1);
        h.network.receive(bob, control);
        h.sessions.process(h.network, h.out, *h.engine, dispatch);
        require(fallbacks == !allow && (h.queue.next_admission() > admissions) == allow, "permission gate preserved");
    }
}

CIRCUIT_TEST("offline chat removes invalid senders before any later event can act") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (int kind : {0, 1, 2, 3, 4, 5}) {
        Host h(version, player_rules);
        h.join();
        const auto bob = newcomer(h, 0);
        h.tick();
        const std::string text = kind == 0 ? "x\xc2\xa7" : kind == 1 ? "x\x01" : kind == 2 ? "x\x7f" :
                                 kind == 5 ? std::string(257, 'x') : "x";
        h.network.receive(bob, say(h, text, kind == 3, kind == 4));
        h.network.receive(bob, say(h, "too late"));
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        const std::string reason = kind < 3 ? "translate:multiplayer.disconnect.illegal_characters" :
                            kind == 5 ? server::refusal::generic(server::refusal::undecodable("chat")) : "translate:multiplayer.disconnect.chat_validation_failed";
        require(h.network.delivered(bob).kicked == reason && !h.sessions.find(bob), "invalid chat disconnect");
        require(h.selected({h.packet("player_chat")}).empty(), "no leaked messages");
    }
}

CIRCUIT_TEST("offline chat leaves verified and profile-bearing session dispatch alone") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool verified : {false, true}) {
        Host h(version, player_rules);
        h.join();
        const auto bob = newcomer(h, 0, verified, !verified);
        h.tick();
        h.network.receive(bob, say(h, "delegated"));
        h.input(say(h, "offline only"));
        int fallbacks = 0;
        h.sessions.process(h.network, h.out, *h.engine, [&](auto, const auto& sender, const auto& intent) {
            require(sender.id == bob && std::get<server::intent::Chat>(intent).text == "delegated", "old dispatch");
            ++fallbacks;
        });
        h.out.flush();
        const int chat = h.packet("player_chat");
        std::size_t read = 0;
        require(fallbacks == 1 && h.selected(bob, read, {chat}).empty(), "no unsigned chat to other profiles");
        delivered(h, h.selected({chat}).at(0), 0, "offline only", {1, 5});
    }
}

CIRCUIT_TEST("offline chat preserves the original dispatch for earlier rules and first generation recordings") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (auto rules : {identity_rules, player_rules}) {
        Host h(version, rules);
        view::Sessions::Config config{2, 2, 1, 64, 1000, start};
        if (rules == player_rules) config.chunk_projection = view::ChunkProjection::first_generation;
        view::Sessions sessions(h.bundle, config, h.queue);
        sessions.restore(h.engine->dump());
        h.join();
        settings(h, h.id, 2);
        h.input(say(h, "delegated"));
        h.command("difficulty");
        std::vector<std::string> old;
        sessions.process(h.network, h.out, *h.engine, [&](auto, const auto&, const auto& intent) {
            if (const auto* chat = std::get_if<server::intent::Chat>(&intent)) old.push_back(chat->text);
            if (const auto* command = std::get_if<server::intent::Command>(&intent)) old.push_back(command->text);
        });
        h.out.flush();
        require(old == std::vector<std::string>{"delegated", "difficulty"} &&
                h.selected({h.packet("player_chat")}).empty(), "old dispatch order and contents");
    }
}
} // namespace
} // namespace circuit::test::avatar
