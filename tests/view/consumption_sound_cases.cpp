// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/wire.hpp"
#include "../support/check.hpp"
#include <circuit/protocol/framing.hpp>

namespace circuit::test {
namespace {
using server::Wire;

CIRCUIT_TEST("food component sound holders match registered cues and preserve valid inline events") {
    for (int version : {769, 772}) {
        const Wire wire(version);
        constexpr contracts::Vec3 at{1.5, -60.125, -.2};
        const auto registered = protocol::Writer{}.varint(version == 769 ? 602 : 615).take();
        const auto expected = wire.player_sound(Wire::PlayerSound::eat, at, .5f, .93f, 71, Wire::SoundCategory::player);
        require(wire.consume_sound(registered, at, .5f, .93f, 71, Wire::SoundCategory::player) == expected,
                "same registered sound, pitch, coordinates and seed");
        auto custom = protocol::Writer{}.varint(0).string("example:meal").boolean(true).f32(3.5f).take();
        const auto event = wire.consume_sound(custom, at, 1.f, 1.12f, -13, Wire::SoundCategory::neutral);
        const auto sound = protocol::open_packet(expected).value().id;
        require(event == protocol::Writer{}.varint(sound).raw(custom).varint(6).i32(12).i32(-481).i32(-1)
                          .f32(1.f).f32(1.12f).i64(-13).take(), "inline events keep their explicit range");
        const auto rejects = [&](const auto& raw) {
            try { (void)wire.consume_sound(raw, at, 1, 1, 0, Wire::SoundCategory::player); }
            catch (const std::invalid_argument&) { return true; }
            return false;
        };
        auto trailing = custom;
        trailing.push_back(std::byte{0});
        custom.pop_back();
        require(rejects(custom) && rejects(trailing) && rejects(protocol::Bytes{}),
                "a sound packet needs one complete sound holder");
    }
}

} // namespace
} // namespace circuit::test
