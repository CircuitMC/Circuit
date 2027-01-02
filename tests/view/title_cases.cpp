// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/wire.hpp"
#include "../../src/view/title.hpp"
#include "../../src/server/dialog.hpp"
#include "../../src/view/command_help.hpp"
#include "avatar_fixture.hpp"
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string_view>

namespace circuit::test {
namespace {
using TitlePart = server::Wire::TitlePart;
using protocol::nbt::Tag;

// Compare the complete packet, including the protocol-specific id. The
// captures for both versions use single-byte ids for these five packets.
bool matches(const protocol::Bytes& bytes, int id, std::string_view fields) {
    if (bytes.empty() || std::to_integer<int>(bytes[0]) != id || fields.size() != (bytes.size() - 1) * 2) return false;
    constexpr std::string_view hex = "0123456789abcdef";
    for (std::size_t i = 1; i < bytes.size(); ++i) {
        const auto value = std::to_integer<unsigned>(bytes[i]);
        if (fields[2 * i - 2] != hex[value >> 4] || fields[2 * i - 1] != hex[value & 15]) return false;
    }
    return true;
}

CIRCUIT_TEST("title subtitle and action bar carry separate text components without an overlay flag") {
    for (int version : {769, 772}) {
        const server::Wire wire(version, {});
        const auto text = Tag::string("Two words");
        constexpr std::string_view fields = "08000954776f20776f726473";
        require(matches(wire.title_text(TitlePart::title, text), version == 769 ? 0x6c : 0x6b, fields), "title");
        require(matches(wire.title_text(TitlePart::subtitle, text), version == 769 ? 0x6a : 0x69, fields), "subtitle");
        require(matches(wire.title_text(TitlePart::actionbar, text), version == 769 ? 0x51 : 0x50, fields), "action bar");
        bool rejected = false;
        try { (void)wire.title_text(static_cast<TitlePart>(99), text); }
        catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "an unknown channel cannot fall back to ordinary text");
    }
}

CIRCUIT_TEST("title text preserves an empty string, Unicode and styled compound boundaries") {
    for (int version : {769, 772}) {
        const server::Wire wire(version, {});
        const int id = version == 769 ? 0x6c : 0x6b;
        require(matches(wire.title_text(TitlePart::title, Tag::string("")), id, "080000"), "empty title");
        require(matches(wire.title_text(TitlePart::title, Tag::string("你好 World")), id,
                        "08000ce4bda0e5a5bd20576f726c64"), "Unicode title");
        auto text = Tag::compound();
        text.set("color", Tag::string("red"));
        text.set("text", Tag::string("Red word"));
        text.set("bold", Tag::boolean(true));
        require(matches(wire.title_text(TitlePart::title, text), id,
                        "0a080005636f6c6f72000372656408000474657874000852656420776f7264010004626f6c640100"),
                "the nameless compound includes its final end tag");
    }
}

CIRCUIT_TEST("title durations are three fixed width integers and only reset discards them") {
    for (int version : {769, 772}) {
        const server::Wire wire(version, {});
        const int clear = version == 769 ? 0x0f : 0x0e;
        const int times = version == 769 ? 0x6d : 0x6c;
        require(matches(wire.clear_titles(false), clear, "00") && matches(wire.clear_titles(true), clear, "01"),
                "clear and reset differ in exactly one flag");
        require(matches(wire.title_times(7, 25, 4), times, "000000070000001900000004"), "three durations");
        require(matches(wire.title_times(16909060, 33752068, 50595080), times, "010203040203040403040508"),
                "observed durations after tick conversion use network byte order");
        require(matches(wire.title_times(0, 0, 0), times, "000000000000000000000000"), "zero times");
        require(matches(wire.title_times(INT32_MAX, 0, INT32_MAX), times, "7fffffff000000007fffffff"),
                "the endpoint does not wrap");
    }
}
} // namespace
} // namespace circuit::test

namespace circuit::test::avatar {
namespace {
std::vector<int> title_channels(Host& h) {
    return {h.packet("set_title_text"), h.packet("set_subtitle_text"), h.packet("set_action_bar_text"),
            h.packet("clear_titles"), h.packet("set_titles_animation"), h.packet("system_chat")};
}

void title_feedback(Host& h, const Bytes& bytes, std::string_view key, std::string_view name) {
    protocol::Reader in(bytes);
    require(in.varint() == h.packet("system_chat"), "sender receives a separate command response");
    const auto tag = protocol::nbt::read_network(in).value();
    require(tag.find("translate") && tag.find("translate")->text() == key &&
            tag.find("with") && tag.find("with")->items().size() == 1, "one target and the matching translation");
    const auto& player_name = tag.find("with")->items().front();
    require(player_name.find("text") && player_name.find("text")->text() == name &&
            player_name.find(h.bundle.protocol == 769 ? "hoverEvent" : "hover_event") &&
            player_name.find(h.bundle.protocol == 769 ? "clickEvent" : "click_event") &&
            in.boolean() == false && !in.remaining(), "interactive target and no overlay");
}

CIRCUIT_TEST("dialog holders use the selected registry order and preserve inline network NBT") {
    using namespace server::dialog;
    const std::vector<server::RegistryEntries> entries{
        {"minecraft:dialog", {"minecraft:custom_options", "minecraft:quick_actions", "minecraft:server_links"}}};
    const Registry registry{entries};
    server::Wire wire(772);
    const auto mixed = parse(registry, R"({type:"notice",title:["a",{text:"b"}]})");
    require(mixed.has_value(), "literal head with sibling components");
    const auto* title = std::get<Tag>(*mixed).find("title");
    require(title && title->find("text") && title->find("text")->text() == "a" && title->find("extra") &&
            title->find("extra")->items().size() == 1 && title->find("extra")->items().front().text() == "b",
            "the head remains a compound after attaching the suffix");
    const auto quick = parse(registry, "quick_actions");
    require(quick && std::get<int>(*quick) == 1 && matches(wire.show_dialog(1), 0x85, "0102") &&
            matches(wire.clear_dialog(), 0x84, "01"), "reference is one-based on the wire only");
    require(!parse(registry, "missing"), "unknown registry entry rejected");
    const auto notice = parse(registry, R"({type:"notice",title:{text:"Notice"},pause:true})");
    require(notice && matches(wire.show_dialog(std::get<Tag>(*notice)), 0x85,
        "01000a0800057469746c6500064e6f746963650800047479706500106d696e6563726166743a6e6f7469636500"),
        "observed 772 inline notice with defaults omitted");
    const auto item = parse(registry, R"({type:"notice",title:"Items",body:[{type:"item",item:{id:"apple",count:2}}]})");
    require(item && matches(wire.show_dialog(std::get<Tag>(*item)), 0x85,
        "01000a0a0004626f64790a00046974656d030005636f756e74000000020800026964000f6d696e6563726166743a6170706c6500"
        "08000474797065000e6d696e6563726166743a6974656d000800057469746c6500054974656d730800047479706500106d696e65"
        "63726166743a6e6f7469636500"), "observed single-item body and count");
    const auto input = parse(registry, R"({type:"notice",title:"Input",inputs:[{type:"number_range",key:"a",label:"A",start:10,end:0,initial:5,step:1},{type:"single_option",key:"é",label:"B",options:["one","two"]}]})");
    require(input.has_value(), "descending ranges and Unicode field names");
    const auto& fields = std::get<Tag>(*input).find("inputs")->items();
    require(fields.size() == 2 && fields[0].find("step")->type() == protocol::nbt::TagType::float_ &&
            fields[1].find("options")->items()[0].find("id")->text() == "one", "range floats and option objects");
    for (auto invalid : {
        R"({type:"confirmation",title:"Missing no",yes:{label:"Yes"}})",
        R"({type:"multi_action",title:"Empty",actions:[]})",
        R"({type:"notice",title:"Paused",after_action:"none"})",
        R"({type:"notice",title:"Items",body:{type:"item",item:{id:"apple",count:65}}})",
        R"({type:"notice",title:"A",inputs:[{type:"single_option",key:"a",label:"A",options:[{id:"a",initial:true},{id:"b",initial:true}]}]})",
        R"({type:"dialog_list",title:"Missing",dialogs:["missing"]})"})
        require(!parse(registry, invalid), "invalid definitions do not reach packet encoding");
}

CIRCUIT_TEST("transfer uses a quoted host, bounds the port and routes only the selected peers") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, player_rules, nullptr, 0, true, {}, false, 2);
        const auto menu = view::operator_menu(h.bundle, {}, true, false, {.transfer = true});
        const auto help = view::command_usage(*menu.help, "transfer");
        require(help && *help == std::vector<std::string>{"/transfer <hostname> [<port>]"}, "observed optional port");
        h.join();
        auto bob = h.network.connect(h.bundle.protocol);
        h.network.admit({bob, {protocol::Uuid{8, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(bob->id(), h.play("accept_teleportation").varint(1).take());
        h.tick();
        std::size_t read{};
        h.selected({});
        h.selected(bob->id(), read, {});
        const auto before = h.queue.next_admission();
        h.command("transfer play.invalid");
        h.command("transfer play.invalid 0");
        h.command("transfer play.invalid 65536");
        h.command("transfer play.invalid 8080 nobody");
        h.command(R"(transfer "play.invalid" 2333 Bob)");
        h.command("transfer play.invalid 1 @a");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        const auto id = h.packet("transfer");
        const auto self = h.selected({id});
        const auto other = h.selected(bob->id(), read, {id});
        require(self.size() == 2 && matches(self[0], 0x7a, "0c706c61792e696e76616c6964ddc701") &&
                matches(self[1], 0x7a, "0c706c61792e696e76616c696401"), "default port and all players");
        require(other.size() == 2 && matches(other[0], 0x7a, "0c706c61792e696e76616c69649d12") &&
                other[1] == self[1], "quoted host, named recipient and shared packet");
        require(h.queue.next_admission() == before, "routing has no world side effects");
    }
}

CIRCUIT_TEST("dialog commands are advertised only on 772 and separate screen updates from issuer feedback") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, player_rules, nullptr, 0, true);
        const auto menu = view::operator_menu(h.bundle, {}, true, false, {.dialogs = true});
        const auto usage = view::command_usage(*menu.help, "dialog");
        if (h.bundle.protocol == 769) {
            require(!usage, "no dialog parser in 769");
            continue;
        }
        require(usage && *usage == std::vector<std::string>{
            "/dialog show <targets> <dialog>", "/dialog clear <targets>"}, "distinct show and clear argument trees");
        h.join();
        h.tick(); // the presence and tickets of the join are already admitted
        h.selected({});
        const auto before = h.queue.next_admission();
        h.command(R"(dialog show @s {type:"notice",title:"Notice"})");
        h.command("dialog clear @s");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        const auto packets = h.selected({h.packet("show_dialog"), h.packet("clear_dialog"), h.packet("system_chat")});
        require(packets.size() == 4 && packets[2] == h.wire.clear_dialog(), "each screen change precedes feedback");
        title_feedback(h, packets[1], "commands.dialog.show.single", "Alice");
        title_feedback(h, packets[3], "commands.dialog.clear.single", "Alice");
        require(!h.queue.size() && before == h.queue.next_admission(), "dialogs do not mutate the simulation");
    }
}
CIRCUIT_TEST("titles delivered to one player preserve order and send the issuer separate feedback") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, player_rules, nullptr, 0, true, {}, false, 3);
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
        const auto channels = title_channels(h);
        std::size_t bob_read{}, witness_read{};
        h.selected({});
        h.selected(bob->id(), bob_read, {});
        h.selected(witness->id(), witness_read, {});
        const auto before = h.queue.next_admission();
        h.command("title Bob times 1t 2s 3d");
        h.command(R"(title Bob title "Two   words")");
        h.command(R"(title Bob subtitle "say \"yes\"")");
        h.command(R"(title Bob actionbar "你好")");
        h.command("title Bob clear");
        h.command("title Bob reset");
        h.command(R"(title @s title "self")");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        using Part = server::Wire::TitlePart;
        using protocol::nbt::Tag;
        require(h.selected(bob->id(), bob_read, channels) == std::vector<Bytes>{
                    h.wire.title_times(1, 40, 72000),
                    h.wire.title_text(Part::title, Tag::string("Two   words")),
                    h.wire.title_text(Part::subtitle, Tag::string("say \"yes\"")),
                    h.wire.title_text(Part::actionbar, Tag::string("你好")),
                    h.wire.clear_titles(false), h.wire.clear_titles(true)}, "only Bob receives Bob's title packets");
        require(h.selected(witness->id(), witness_read, channels).empty(), "third player sees neither text nor feedback");
        const auto self = h.selected(channels);
        require(self.size() == 8 && self[6] == h.wire.title_text(Part::title, Tag::string("self")),
                "self title precedes success and never leaks a second message");
        std::size_t i{};
        for (auto key : {"times", "show.title", "show.subtitle", "show.actionbar", "cleared", "reset"})
            title_feedback(h, self[i++], std::string("commands.title.") + key + ".single", "Bob");
        title_feedback(h, self.back(), "commands.title.show.title.single", "Alice");
        require(!h.queue.size() && before == h.queue.next_admission(), "no world action or admission");
        h.tick();
        require(h.selected(channels).empty() && h.selected(bob->id(), bob_read, channels).empty() &&
                h.selected(witness->id(), witness_read, channels).empty(), "no repeated effect when the tick closes");
    }
}

CIRCUIT_TEST("title durations share the decimal tick and unit conversion with calendar commands") {
    for (int version : {769, 772}) {
        const server::Wire wire(version, {});
        require(view::title_update(wire, "times .5 1.5 -0.5") == wire.title_times(1, 2, 0) &&
                view::title_update(wire, "times 4.0 .5s .5d") == wire.title_times(4, 10, 12000),
                "the minimum is checked after rounding with ties toward positive infinity");
        require(view::title_update(wire, "times 16909060 33752069 50595078") == wire.title_times(16909060, 33752068, 50595080) &&
                view::title_update(wire, "times 2147483647 2147483648 2147483646") ==
                    wire.title_times(INT32_MAX, INT32_MAX, INT32_MAX), "float precision and saturation");
        for (auto text : {"times 1 2", "times 1 2 3 4", "times 1  2 3", "times 1 +2 3", "times 1 1e2 3",
                          "times 1 2 -1", "times -0.6 1 2", "times NaN 0 0", "times 0 inf 1", "times 1 2 3f",
                          "clear 1", "reset 0"})
            require(!view::title_update(wire, text), text);
    }
}

CIRCUIT_TEST("title literals validate versions, style, siblings and bounded malformed input") {
    for (int version : {769, 772}) {
        const server::Wire wire(version, {});
        const auto red = view::title_update(wire, R"(title {"text":"Red word","color":"red","bold":true})");
        const int id = version == 769 ? 0x6c : 0x6b;
        require(red && matches(*red, id, "0a080005636f6c6f72000372656408000474657874000852656420776f7264010004626f6c640100"),
                "literal formatting and color order");
        const auto styled = view::title_update(wire, R"(title {text:"Red word",color:red,bold:1b})");
        require(version == 772 ? styled == red : !styled, "bare keys and byte literals use the newer grammar");
        for (auto [snbt, quoted] : {std::pair{"subtitle Plain", R"(subtitle "Plain")"},
                                    std::pair{"actionbar 'quoted \"test\"'", R"(actionbar "quoted \"test\"")"},
                                    std::pair{"title {text:hello}", R"(title "hello")"},
                                    std::pair{"title null", R"(title "null")"}}) {
            const auto plain = view::title_update(wire, quoted), modern = view::title_update(wire, snbt);
            require(plain && (version == 772 ? modern == plain : !modern), snbt);
        }
        require(matches(view::title_update(wire, R"(title ["A","B"])").value(), id,
                        "0a090005657874726108000000010001420800047465787400014100"), "literal sibling list");
        require(matches(view::title_update(wire, R"(title {"text":"abc","extra":[{"text":" DEF","italic":false}]})").value(), id,
                        "0a09000565787472610a00000001080004746578740004204445460100066974616c6963000008000474657874000361626300"),
                "explicit false retained in a child");
        require(matches(view::title_update(wire, R"(title {"text":"Hello","color":"#c0ffee"})").value(), id,
                        "0a080005636f6c6f7200072343304646454508000474657874000548656c6c6f00"), "normalized hex color");
        for (auto bad : {"title", "title true", "title 42", "title {}", "title []", "title \"a\" extra",
                         "title \"broken", "title Two words", R"(title {"text":"x","text":"y"})",
                         R"(title {"text":"x","color":"mauve"})", R"(title {"text":"bad","italic":3})",
                         R"(title {"text":"x","extra":[{}]})", R"(title {"text":"x","clickEvent":{}})"})
            // 1.21.8 takes a number for a truth value (talk_styles).
            if (version == 769 || (!std::string_view(bad).contains("clickEvent") && !std::string_view(bad).contains("italic"))) require(!view::title_update(wire, bad), bad);
        // Each version ignores the field name of the other one (tests/fixtures/commands/text-*.txt).
        const auto foreign = version == 769 ? R"(title {"text":"x","click_event":{}})" : R"(title {"text":"x","clickEvent":{}})";
        const auto own = version == 769 ? R"(title {"text":"x","clickEvent":{}})" : R"(title {"text":"x","click_event":{}})";
        require(view::title_update(wire, foreign) == view::title_update(wire, R"(title "x")") && !view::title_update(wire, own), "own fields only");
        require(!view::title_update(wire, "title \"" + std::string(1 << 16, 'x') + "\"") &&
                !view::title_update(wire, "title " + std::string(18, '[') + "\"x\"" + std::string(18, ']')),
                "bounded command and component depth");
    }
}

CIRCUIT_TEST("unauthorized, unknown, malformed and historical titles never change the world or HUD") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (int kind : {0, 1, 2}) {
            Host h(game, player_rules, nullptr, 0, kind != 0, {}, false, 2, false, runtime::server_engine_factory(),
                   std::numeric_limits<std::size_t>::max(),
                   kind == 2 ? view::ChunkProjection::first_generation : view::ChunkProjection::current);
            h.join();
            h.tick();
            h.selected({});
            const auto before = h.queue.next_admission();
            if (kind != 1) h.command("title @s clear");
            for (auto bad : {"title", "title @s", "title @s reset 1", "title Missing clear", "title @s times 2 3 -2",
                             "title @s title {", "title @s title 42", R"(title @s subtitle "ok" trailing)"})
                h.command(bad);
            h.sessions.process(h.network, h.out, *h.engine);
            h.out.flush();
            const auto frames = h.selected(title_channels(h));
            require(!h.queue.size() && before == h.queue.next_admission(), "invalid command has no effect on the world");
            // An unauthorized command always fails at offset zero, even
            // with an invalid target. The historical camera stays silent.
            const auto expected = kind == 0 ? 18u : kind == 1 ? 15u : 0u;
            require(frames.size() == expected, "only current commands receive diagnostics");
            for (const auto& frame : frames)
                require(protocol::open_packet(frame)->id == h.packet("system_chat"), "no invalid title reaches the HUD");
        }
    }
}
} // namespace
} // namespace circuit::test::avatar
