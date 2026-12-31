// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/access.hpp"
#include "avatar_fixture.hpp"
#include "../support/chat_fixture.hpp"

namespace circuit::test::avatar {
namespace {
CIRCUIT_TEST("authenticated chat binds the signer, echoes direct messages and keeps team errors out of history") {
    using namespace server::signed_chat;
    using protocol::Writer;
    const auto issuer = TestSigner{}, alice = TestSigner{};
    auto roots = std::make_shared<auth::ChatTrust>();
    require(roots->update(issuer.directory(), auth::ChatTrust::Clock::now()), "fixture directory");
    const protocol::Uuid owner{1, 5}, session{8, 9};
    const auto bytes = alice.der();
    const auto expires = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch() + std::chrono::hours(1)).count();
    const auto certificate = issuer.sign(EVP_sha1(), Writer().uuid(owner).i64(expires).raw(bytes).take());
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 0, false, {}, false, 3, false, runtime::server_engine_factory(),
               std::numeric_limits<std::size_t>::max(), view::ChunkProjection::current, {}, roots,
               std::make_shared<server::access::Book>());
        auto a = h.network.connect(h.bundle.protocol);
        h.id = a->id();
        auto b = h.network.connect(h.bundle.protocol);
        auto c = h.network.connect(h.bundle.protocol);
        h.network.admit({a, {owner.text(), "Alice", true, {}}, "en_us", 2, 127, 1});
        h.network.admit({b, {protocol::Uuid{1, 6}.text(), "Bob", true, {}}, "en_us", 2, 127, 1});
        net::JoinRequest carol{c, {protocol::Uuid{1, 7}.text(), "Carol", true, {}}, "en_us", 2, 127, 1};
        carol.registry_layout = net::RegistryLayout::minimal;
        h.network.admit(std::move(carol));
        h.confirm(1);
        h.network.receive(b->id(), h.play("accept_teleportation").varint(1).take());
        h.network.receive(c->id(), h.play("accept_teleportation").varint(1).take());
        h.tick();
        h.sessions.console_admin("op Alice", h.out); // a selector needs permission
        h.out.flush();
        h.selected({});
        std::size_t read{};
        h.selected(b->id(), read, {});
        std::size_t minimal{};
        h.selected(c->id(), minimal, {});
        h.input(h.play("chat_session_update").uuid(session).i64(expires).prefixed_bytes(bytes)
                    .prefixed_bytes(certificate).take());
        std::vector<Reference> seen;
        const auto send = [&](int index, std::string_view command, int offset) {
            Writer data;
            data.i32(1).uuid(owner).uuid(session).i32(index).i64(52).i64(1).i32(5)
                .u8('h').u8('e').u8('l').u8('l').u8('o').i32(static_cast<int>(seen.size()));
            for (const auto& ref : seen) data.raw(*ref);
            const auto signature = alice.sign(EVP_sha256(), data.bytes());
            const bool direct = !command.empty();
            auto message = h.play(direct ? "chat_command_signed" : "chat");
            message.string(direct ? command : "hello").i64(1001).i64(52);
            if (direct) message.varint(1).string(command.starts_with("me ") ? "action" : "message");
            else message.boolean(true);
            message.raw(signature).varint(offset).u8(0).u8(0).u8(seen.empty() ? 0 : seen.size() == 1 ? 8 : 12);
            if (h.bundle.protocol == 772) message.u8(History::checksum(seen));
            h.input(message.take());
            auto ref = std::make_shared<Signature>();
            std::ranges::copy(signature, ref->begin());
            return ref;
        };
        seen.push_back(send(0, {}, 0));
        seen.push_back(send(1, "msg Bob hello", 1));
        send(2, "teammsg hello", 1);
        send(3, "me hello", 0);
        // The client signs the text after the whole selector, including any
        // spaces between its options.
        send(4, "msg @a[name=Bob, limit = 1] hello", 0);
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        const auto type = h.packet("player_chat");
        require(h.sessions.find(h.id) && h.selected({type}).size() == 4 &&
                h.selected(b->id(), read, {type}).size() == 4, "two public messages and two direct exchanges");
        const auto messages = h.selected(c->id(), minimal, {type, h.packet("system_chat"), h.packet("disguised_chat")});
        require(messages.size() == 2 && protocol::open_packet(messages.front())->id == type,
                "minimal registry still supports signed public chat");
        protocol::Reader emote(messages.back());
        require(emote.varint() == h.packet("system_chat"), "no emote holder in the minimal registry");
        const auto line = protocol::nbt::read_network(emote).value();
        const auto* viewer = h.sessions.find(c->id());
        require(line.find("translate") && line.find("translate")->text() == "chat.type.emote" &&
                emote.boolean() == false && !emote.remaining() && viewer &&
                viewer->chat_index == (h.bundle.protocol == 772 ? 1u : 0u), "unindexed emote translation");
        h.network.receive(c->id(), h.play("chat_ack").varint(2).take());
        h.sessions.process(h.network, h.out, *h.engine);
        require(!h.sessions.find(c->id()), "only the ordinary message can be acknowledged");
        h.input(h.play("chat_ack").varint(3).take());
        h.sessions.process(h.network, h.out, *h.engine);
        require(!h.sessions.find(h.id) && h.sessions.find(b->id()), "invalid offset isolated to sender");
    }
}
} // namespace
} // namespace circuit::test::avatar
