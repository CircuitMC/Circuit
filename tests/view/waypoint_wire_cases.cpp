// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/wire.hpp"
#include "../../src/view/waypoint_edit.hpp"
#include "../../src/server/functions.hpp"
#include "../support/check.hpp"
#include <initializer_list>
#include <limits>
#include <numbers>
#include <stdexcept>

namespace circuit::test {
namespace {
using protocol::Uuid;

CIRCUIT_TEST("locator modifications normalize named colors, short RGB, namespaced styles and base resets") {
    const auto parse = [](std::string_view line) {
        return view::waypoint_edit::parse(line, server::command_words(line));
    };
    auto short_hex = parse("waypoint modify Bob color hex abc");
    auto full_hex = parse("waypoint modify Bob color hex AABBCC");
    require(short_hex && full_hex && short_hex->effect == full_hex->effect &&
            full_hex->effect.icon.color == -5588020, "short and long forms produce opaque ARGB");
    require(!parse("waypoint modify Bob color hex 12345") && !parse("waypoint modify Bob color hex #ffffff") &&
            !parse("waypoint modify Bob color hex 80112233"), "three or six digits without prefix");
    const auto named = parse("waypoint modify Bob color red");
    require(named && named->effect.icon.color == 0xff5555, "named colors have a zero upper byte");
    auto style = parse("waypoint modify Bob style set bowtie");
    require(style && style->effect.icon.style == "minecraft:bowtie", "default namespace");
    const auto reset = parse("attribute Bob waypoint_transmit_range base reset");
    require(reset && reset->reset && reset->range(), "resolve the base default after selecting the actor kind");
}


CIRCUIT_TEST("772 waypoint colors retain signed disk values and write three RGB bytes") {
    constexpr Uuid who{7, 9};
    const server::Wire wire(772);
    const contracts::LocatorIcon icon{"demo:purple", -11222274};
    protocol::Writer fields;
    fields.varint(0x83).varint(0).boolean(true).uuid(who).string("demo:purple").boolean(true)
          .u8(0x54).u8(0xc2).u8(0xfe).varint(1).varint(-4).varint(-60).varint(2);
    require(wire.player_waypoint(who, {-4, -60, 2}, false, icon) == fields.take(), "packed RGB and unmodified coordinates");
    const contracts::LocatorIcon clear{"demo:purple", 0x54c2fe};
    require(wire.chunk_waypoint(who, 5, 3, true, icon) == wire.chunk_waypoint(who, 5, 3, true, clear) &&
            wire.azimuth_waypoint(who, 1.f, false, icon) == wire.azimuth_waypoint(who, 1.f, false, clear),
            "presentation color has no alpha in any representation");
}

CIRCUIT_TEST("protocol 772 encodes coarse locator positions without coordinates from a finer scale") {
    constexpr Uuid player{7, 9};
    const server::Wire wire(772);
    const auto expected = [&](int operation, std::initializer_list<unsigned char> payload) {
        protocol::Writer packet;
        packet.u8(0x83).u8(1).u8(operation).u8(1).uuid(player).string("minecraft:default").u8(0);
        for (auto b : payload) packet.u8(b);
        return packet.take();
    };
    require(wire.chunk_waypoint(player, 3, 0, false) == expected(0, {2, 3, 0}) &&
            wire.chunk_waypoint(player, 4, 0, true) == expected(2, {2, 4, 0}), "column pair replaces all three block coordinates");
    require(wire.chunk_waypoint(player, -1, -2, true) ==
            expected(2, {2, 0xff, 0xff, 0xff, 0xff, 15, 0xfe, 0xff, 0xff, 0xff, 15}), "negative columns are signed VarInts");
    require(wire.azimuth_waypoint(player, -std::numbers::pi_v<float> / 2, false) ==
            expected(0, {3, 0xbf, 0xc9, 0x0f, 0xdb}), "east is a negative quarter turn in radians");
    require(wire.azimuth_waypoint(player, 2.03366375f, true) ==
            expected(2, {3, 0x40, 0x02, 0x27, 0x8c}), "an updated direction carries exactly one big-endian float");
    require(wire.untrack_player(player) == expected(1, {0}), "removal carries no position");
}

CIRCUIT_TEST("coarse locator encoding rejects protocol 769 and nonfinite bearings") {
    const server::Wire older(769), current(772);
    constexpr Uuid player{7, 9};
    const auto rejects = [](auto write) {
        try { (void)write(); }
        catch (const std::invalid_argument&) { return true; }
        return false;
    };
    for (bool update : {false, true}) {
        require(rejects([&] { return older.chunk_waypoint(player, 0, 0, update); }) &&
                rejects([&] { return older.azimuth_waypoint(player, 0, update); }), "no protocol 769 packet");
        constexpr auto infinity = std::numeric_limits<float>::infinity();
        for (auto angle : {infinity, -infinity, std::numeric_limits<float>::quiet_NaN()})
            require(rejects([&] { return current.azimuth_waypoint(player, angle, update); }), "bearing must be finite");
    }
}
} // namespace
} // namespace circuit::test
