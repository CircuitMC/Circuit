// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/wire.hpp"
#include "../../src/view/title.hpp"
#include "../support/check.hpp"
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
                         R"(title {"text":"x","extra":[{}]})", R"(title {"text":"x","click_event":{}})"})
            require(!view::title_update(wire, bad), bad);
        require(!view::title_update(wire, "title \"" + std::string(1024, 'x') + "\"") &&
                !view::title_update(wire, "title " + std::string(18, '[') + "\"x\"" + std::string(18, ']')),
                "bounded command and component depth");
    }
}
} // namespace
} // namespace circuit::test
