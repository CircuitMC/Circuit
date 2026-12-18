// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/wire.hpp"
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
} // namespace
} // namespace circuit::test
