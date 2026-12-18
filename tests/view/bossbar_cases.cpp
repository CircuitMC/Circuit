// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/wire.hpp"
#include "../support/check.hpp"
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>

namespace circuit::test {
namespace {
using Wire = server::Wire;
using Color = Wire::BossColor;
using Overlay = Wire::BossOverlay;
using protocol::nbt::Tag;

constexpr protocol::Uuid bar{0x0011223344556677ULL, 0x8899aabbccddeeffULL};

std::string hex(const protocol::Bytes& data) {
    constexpr std::string_view digits = "0123456789abcdef";
    std::string result;
    for (auto value : data) {
        const auto n = std::to_integer<unsigned>(value);
        result += digits[n >> 4];
        result += digits[n & 15];
    }
    return result;
}

CIRCUIT_TEST("boss event identity precedes each operation and the name has no root key") {
    for (int version : {769, 772}) {
        const Wire wire(version, {});
        const std::string header = std::string(version == 769 ? "0a" : "09") + "00112233445566778899aabbccddeeff";
        const auto meter = Tag::string("Meter");
        require(hex(wire.boss_add(bar, meter, 0, Color::white, Overlay::progress, {})) ==
                    header + "000800054d6574657200000000060000", "default white bar");
        require(hex(wire.boss_remove(bar)) == header + "01", "remove has no body");
        require(hex(wire.boss_progress(bar, 0.25f)) == header + "023e800000", "network float");
        require(hex(wire.boss_progress(bar, 1)) == header + "023f800000", "full bar");
        auto styled = Tag::compound();
        styled.set("color", Tag::string("red"));
        styled.set("text", Tag::string("Power"));
        require(hex(wire.boss_name(bar, styled)) ==
                    header + "030a080005636f6c6f720003726564080004746578740005506f77657200", "styled name");
        require(hex(wire.boss_style(bar, Color::yellow, Overlay::notched_10)) == header + "040402",
                "color and notches updated together");
    }
}

CIRCUIT_TEST("boss styles are independent and each presentation flag occupies one bit") {
    constexpr Color colors[]{Color::pink, Color::blue, Color::red, Color::green, Color::yellow, Color::purple, Color::white};
    constexpr Overlay overlays[]{Overlay::progress, Overlay::notched_6, Overlay::notched_10, Overlay::notched_12, Overlay::notched_20};
    for (int version : {769, 772}) {
        const Wire wire(version, {});
        int c = 0;
        for (auto color : colors) {
            int o = 0;
            for (auto overlay : overlays) {
                const auto style = wire.boss_style(bar, color, overlay);
                require(style.size() == 20 && style[17] == std::byte{4} && style[18] == std::byte(c) &&
                        style[19] == std::byte(o), "protocol style order");
                ++o;
            }
            ++c;
        }
        for (int bits = 0; bits < 8; ++bits) {
            const Wire::BossFlags flags{bool(bits & 1), bool(bits & 2), bool(bits & 4)};
            const auto added = wire.boss_add(bar, Tag::string("x"), 0.5f, Color::green, Overlay::notched_20, flags);
            const auto changed = wire.boss_flags(bar, flags);
            require(changed.size() == 19 && changed[17] == std::byte{5} && changed[18] == std::byte(bits) &&
                    added.back() == changed[18], "flag mapping for add and change");
        }
    }
}

CIRCUIT_TEST("boss transport rejects out-of-range fields without emitting unrelated operations") {
    const auto invalid = [](auto emit) {
        try { (void)emit(); }
        catch (const std::invalid_argument&) { return true; }
        return false;
    };
    for (int version : {769, 772}) {
        const Wire wire(version, {});
        for (float bad : {-0.1f, 1.01f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
            require(invalid([&] { return wire.boss_progress(bar, bad); }), "invalid progress");
            require(invalid([&] { return wire.boss_add(bar, Tag::string("x"), bad, Color::red, Overlay::progress, {}); }),
                    "invalid initial progress");
        }
        require(invalid([&] { return wire.boss_style(bar, static_cast<Color>(7), Overlay::progress); }),
                "unassigned color");
        require(invalid([&] { return wire.boss_style(bar, Color::pink, static_cast<Overlay>(-1)); }),
                "negative overlay");
    }
}
} // namespace
} // namespace circuit::test
