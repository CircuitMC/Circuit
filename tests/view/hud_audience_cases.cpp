// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/title.hpp"
#include <limits>

namespace circuit::test::avatar {
namespace {
using protocol::nbt::Tag;
using protocol::nbt::TagType;

CIRCUIT_TEST("each title channel reaches the full audience before the sender receives a typed count") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, player_rules, nullptr, 0, true, {}, false, 2);
        h.join();
        auto peer = h.network.connect(h.bundle.protocol);
        h.network.admit({peer, {protocol::Uuid{8, 9}.text(), "bob", false, {}}, "en_us", 2, 127, 1});
        h.tick();
        std::size_t offset{};
        h.selected({});
        h.selected(peer->id(), offset, {});
        const std::vector channels{h.packet("system_chat"), h.packet("set_title_text"), h.packet("set_subtitle_text"),
                                   h.packet("set_action_bar_text"), h.packet("set_titles_animation"), h.packet("clear_titles")};
        const auto next = h.queue.next_admission();
        std::vector<Bytes> self, expected;
        const auto show = [&](std::string text, std::string key) {
            h.command("title @a " + text);
            auto title = view::title_update(h.wire, text).value();
            self.push_back(title);
            expected.push_back(std::move(title));
            auto feedback = Tag::compound();
            if (h.bundle.protocol == 769) feedback.set("with", Tag::int_array({2}));
            else {
                auto count = Tag::list(TagType::int_);
                count.push(Tag::int_(2));
                feedback.set("with", std::move(count));
            }
            feedback.set("translate", Tag::string("commands.title." + key + ".multiple"));
            self.push_back(h.wire.system_chat(feedback));
        };
        show(R"(title "Shown")", "show.title");
        show(R"(subtitle "Details")", "show.subtitle");
        show(R"(actionbar "Tag")", "show.actionbar");
        show("times 5t 1s 5t", "times");
        show("clear", "cleared");
        show("reset", "reset");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        require(h.selected(channels) == self && h.selected(peer->id(), offset, channels) == expected,
                "receiver order and separate success messages");
        h.tick();
        require(h.queue.next_admission() == next && h.selected(channels).empty() &&
                    h.selected(peer->id(), offset, channels).empty(), "no repeated projection at tick close");
    }
}

CIRCUIT_TEST("broadcast text follows receiver preferences while filtered titles address one current player") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, portal_rules, nullptr, 0, true, {}, false, 2);
        h.join();
        auto peer = h.network.connect(h.bundle.protocol);
        h.network.admit({peer, {protocol::Uuid{8, 9}.text(), "bob", false, {}}, "en_us", 2, 127, 1});
        h.tick();
        std::size_t offset{};
        h.selected({});
        h.selected(peer->id(), offset, {});
        const std::vector channels{h.packet("system_chat"), h.packet("set_title_text")};
        const auto before = h.queue.next_admission();
        const auto issue = [&] {
            h.sessions.process(h.network, h.out, *h.engine);
            h.out.flush();
        };
        h.command(R"(tellraw @a "All")");
        h.command(R"(tellraw @a[name=!Alice] "Except me")");
        issue();
        const auto both = h.wire.system_chat(Tag::string("All"));
        require(h.selected(channels) == std::vector<Bytes>{both} &&
                    h.selected(peer->id(), offset, channels) ==
                        std::vector<Bytes>{both, h.wire.system_chat(Tag::string("Except me"))}, "one copy per recipient");
        h.network.receive(peer->id(), h.play("client_information").string("en_us").i8(2).varint(2)
                           .boolean(true).u8(127).varint(1).boolean(false).boolean(true).varint(0).take());
        issue();
        h.command(R"(tellraw @a "Hide")");
        h.command(R"(title @a[name=bob] title "Shown")");
        issue();
        const auto sender = h.selected(channels);
        const auto shown = view::title_update(h.wire, R"(title "Shown")").value();
        require(sender.size() == 2 && sender.front() == h.wire.system_chat(Tag::string("Hide")) &&
                    h.selected(peer->id(), offset, channels) == std::vector<Bytes>{shown}, "hidden chat retains the HUD");
        h.command(R"(title bob title "Shown")");
        issue();
        require(h.selected(channels) == std::vector<Bytes>{sender.back()} &&
                    h.selected(peer->id(), offset, channels) == std::vector<Bytes>{shown}, "one match uses a named confirmation");
        h.command("title @a[name=missing] title \"ignored\"");
        h.command("tellraw @a {}");
        issue();
        const auto errors = h.selected(channels);
        require(errors.size() == 3 && h.selected(peer->id(), offset, channels).empty() &&
                    h.queue.next_admission() == before, "errors never broadcast or advance simulation");
    }
}

CIRCUIT_TEST("limited player and player-only entity selectors deliver one frame per intended viewer") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, portal_rules, nullptr, 0, true, {}, false, 2);
        h.join();
        auto peer = h.network.connect(h.bundle.protocol);
        h.network.admit({peer, {protocol::Uuid{8, 9}.text(), "bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
        h.tick();
        h.network.receive(peer->id(), h.play("move_player_pos_rot")
                .f64(1.5).f64(0).f64(0.5).f32(170).f32(-25).u8(1).take());
        h.tick();
        std::size_t offset{};
        h.selected({});
        h.selected(peer->id(), offset, {});
        const auto before = h.queue.next_admission();
        h.command(R"(tellraw @n[type=player,limit=2] "Both")");
        h.command(R"(tellraw @p[limit=2,name=bob] "Only")");
        h.command(R"(tellraw @n[type=player,y_rotation=170..-170,x_rotation=-25,x=1.5,distance=0] "Pose")");
        h.command(R"(tellraw @a[x=1.25,y=0,z=0.5,dx=0] "Region")");
        h.command(R"(title @e[type=player,name=bob] title "Typed")");
        h.command(R"(title @e[type=item] title "Rejected")");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        const auto both = h.wire.system_chat(Tag::string("Both"));
        const auto sender = h.selected({h.packet("system_chat"), h.packet("set_title_text")});
        const auto receiver = h.selected(peer->id(), offset, {h.packet("system_chat"), h.packet("set_title_text")});
        require(sender.size() == 3 && sender[0] == both && receiver == std::vector<Bytes>{
                    both, h.wire.system_chat(Tag::string("Only")), h.wire.system_chat(Tag::string("Pose")),
                    h.wire.system_chat(Tag::string("Region")), view::title_update(h.wire, R"(title "Typed")").value()},
                "recipient set, one single-title confirmation and one rejection");
        require(before == h.queue.next_admission(), "selection alone cannot enqueue gameplay");
    }
}

CIRCUIT_TEST("score filters select recipients from the last settled board on both protocols") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, portal_rules, nullptr, 0, true);
        h.join();
        auto peer = h.network.connect(h.bundle.protocol);
        h.network.admit({peer, {protocol::Uuid{8, 9}.text(), "bob", false, {}}, "en_us", 2, 127, 1});
        h.tick();
        h.command("scoreboard objectives add S dummy");
        h.command("scoreboard players set bob S 2");
        h.tick();
        std::size_t offset{};
        h.selected({});
        h.selected(peer->id(), offset, {});
        h.command(R"(tellraw @a[scores={S=2}] "Ready")");
        h.command(R"(tellraw @p[scores={S=0}] "Missing")");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        const auto shown = h.wire.system_chat(Tag::string("Ready"));
        require(h.selected(peer->id(), offset, {h.packet("system_chat")}) == std::vector<Bytes>{shown},
                "only the scored recipient sees the message");
        const auto sender = h.selected({h.packet("system_chat")});
        require(sender.size() == 1 && sender[0] != shown, "the operator receives the empty result error");
    }
}
} // namespace
} // namespace circuit::test::avatar
