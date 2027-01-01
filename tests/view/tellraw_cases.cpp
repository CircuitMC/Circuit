// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/view/title.hpp"
#include "avatar_fixture.hpp"
#include <limits>

namespace circuit::test::avatar {
namespace {
using protocol::nbt::Tag;

CIRCUIT_TEST("tellraw directs literal system messages to exactly one player without command feedback") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 0, true, {}, false, 3);
        h.join();
        const auto guest = [&](std::string name, std::uint64_t lo) {
            auto peer = h.network.connect(h.bundle.protocol);
            h.network.admit({peer, {protocol::Uuid{8, lo}.text(), std::move(name), false, {}}, "en_us", 2, 127, 1});
            h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
            return peer;
        };
        const auto bob = guest("Bob", 9);
        const auto witness = guest("Cory", 10);
        h.tick();
        const std::vector channels{h.packet("system_chat"), h.packet("player_chat"), h.packet("set_title_text")};
        std::size_t bob_read{}, witness_read{};
        h.selected({});
        h.selected(bob->id(), bob_read, {});
        h.selected(witness->id(), witness_read, {});
        const auto before = h.queue.next_admission();
        h.command(R"(tellraw bOB "Two   words")");
        h.command(R"(tellraw Bob {"text":"Hi","bold":true,"color":"red"})");
        h.command(R"(tellraw @s "你好")");
        h.command(R"(tellraw Bob "say \"yes\"")");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        auto tag = Tag::compound();
        tag.set("color", Tag::string("red"));
        tag.set("text", Tag::string("Hi"));
        tag.set("bold", Tag::boolean(true));
        require(h.selected(bob->id(), bob_read, channels) == std::vector<Bytes>{
                    h.wire.system_chat(Tag::string("Two   words")), h.wire.system_chat(tag),
                    h.wire.system_chat(Tag::string("say \"yes\""))}, "directed messages in input order");
        require(h.selected(channels) == std::vector<Bytes>{h.wire.system_chat(Tag::string("你好"))},
                "self delivery only, never duplicate or issuer success");
        require(h.selected(witness->id(), witness_read, channels).empty(), "unrelated observer excluded");
        h.tick();
        require(h.selected(channels).empty() && h.selected(bob->id(), bob_read, channels).empty() &&
                h.selected(witness->id(), witness_read, channels).empty(), "no repeat at tick close");
        require(h.queue.next_admission() == before && !h.queue.size(), "no world action");
    }
}

CIRCUIT_TEST("tellraw respects command availability and rejects missing arguments and foreign targets") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (int scenario : {0, 1, 2}) {
            Host h(version, player_rules, nullptr, 0, scenario != 0, {}, false, 2, false,
                   runtime::server_engine_factory(), std::numeric_limits<std::size_t>::max(),
                   scenario == 2 ? view::ChunkProjection::first_generation : view::ChunkProjection::current);
            h.join();
            h.tick();
            const auto before = h.queue.next_admission();
            h.selected({});
            h.command("tellraw");
            h.command("tellraw @s");
            h.command(R"(tellraw Nobody "missing")");
            h.command(R"(tellraw @s "hi" bad)");
            h.command(R"(tellraw @s {"click_event":{},"text":"hi"})");
            h.command(R"(tellraw @s "ok")");
            h.sessions.process(h.network, h.out, *h.engine);
            h.out.flush();
            const auto frames = h.selected({h.packet("system_chat")});
            // 1.21.4 does not know click_event and shows the text (text-1.21.4.txt).
            require(frames.size() == (scenario == 0 ? 12u : scenario == 1 ? (version == std::string_view("java-1.21.8") ? 10u : 9u) : 0u),
                    "rejections respect authorization, syntax and target resolution");
            const auto ok = h.wire.system_chat(Tag::string("ok"));
            for (std::size_t i = 0; i < frames.size(); ++i)
                require((frames[i] == ok) == (scenario == 1 && i + 1 == frames.size()),
                        "only a permitted command can deliver a literal");
            require(h.queue.next_admission() == before && !h.queue.size(), "no admissions");
        }
    }
}

CIRCUIT_TEST("tellraw honors receiver chat preferences without losing later messages") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 0, true);
        h.join();
        const auto peer = h.network.connect(h.bundle.protocol);
        h.network.admit({peer, {protocol::Uuid{8, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
        h.tick();
        std::size_t offset{};
        h.selected({});
        h.selected(peer->id(), offset, {});
        const auto before = h.queue.next_admission();
        for (int visibility : {1, 2, 0}) {
            h.network.receive(peer->id(), h.play("client_information").string("en_us").i8(2).varint(visibility)
                               .boolean(true).u8(127).varint(1).boolean(false).boolean(true).varint(0).take());
            h.sessions.process(h.network, h.out, *h.engine);
            h.command(R"(tellraw @a[name=Bob,limit=1] "message")");
            h.sessions.process(h.network, h.out, *h.engine);
            h.out.flush();
            const auto messages = h.selected(peer->id(), offset, {h.packet("system_chat")});
            require(visibility == 2 ? messages.empty() :
                    messages == std::vector<Bytes>{h.wire.system_chat(Tag::string("message"))},
                    "only hidden chat suppresses system text");
            require(h.selected({h.packet("system_chat")}).empty(), "no confirmation or delivery notice");
        }
        require(h.queue.next_admission() == before && !h.queue.size(), "preferences are not simulation inputs");
    }
}

CIRCUIT_TEST("tellraw and title share the bounded component parser with protocol-dependent grammar") {
    for (bool modern : {false, true}) {
        const auto literal = view::command_component("Plain", 12, modern);
        require(modern ? literal && *literal == Tag::string("Plain") : !literal, "bare string syntax");
        const auto extra = view::command_component(R"("text" trailing)", 12, modern);
        require(!extra && extra.error().cursor == 19, "cursor in the unmodified command");
        require(!view::command_component("[]", 10, modern) &&
                !view::command_component(R"("x")", (1 << 16) - 2, modern) &&
                !view::command_component(R"("x")", std::numeric_limits<std::size_t>::max(), modern),
                "invalid list or unsafe offset");
    }
}
} // namespace
} // namespace circuit::test::avatar
