// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/wire.hpp"
#include "../support/check.hpp"
#include <circuit/protocol/framing.hpp>
#include <array>
#include <bit>
#include <limits>

namespace {
using namespace circuit;
using namespace circuit::test;
namespace input = server::intent;
using protocol::CodecError;

protocol::Writer interact(const server::Wire& wire, int entity, int action) {
    protocol::Writer w;
    w.varint(wire.serverbound(protocol::State::play, "interact")).varint(entity).varint(action);
    return w;
}

auto decode(const server::Wire& wire, std::span<const std::byte> bytes) {
    auto packet = protocol::open_packet(bytes).value();
    auto decoded = wire.parse_play(packet.id, packet.fields);
    // The session refuses what is left over and names its size.
    if (decoded && packet.fields.remaining()) decoded = std::unexpected(CodecError::malformed);
    return decoded;
}

CIRCUIT_TEST("entity interaction preserves both hands, reported sneaking and exact relative coordinates") {
    const std::array bits{0x80000000u, 0xc0280000u, 0x40490fdbu};
    const input::Attack old{9};
    require(old.entity == 9 && !old.sneaking, "one-field attack remains valid");
    for (int version : {769, 772}) {
        const server::Wire wire(version);
        for (int entity : {INT32_MIN, -1, 0, 1, 128, INT32_MAX}) for (bool sneaking : {false, true}) {
            const auto bytes = interact(wire, entity, 1).boolean(sneaking).take();
            const auto attack = std::get<input::Attack>(decode(wire, bytes).value().value());
            require(attack.entity == entity && attack.sneaking == sneaking, "attack has no hand");
            for (int hand : {0, 1}) for (bool point : {false, true}) {
                auto w = interact(wire, entity, point ? 2 : 0);
                if (point) for (auto word : bits) w.f32(std::bit_cast<float>(word));
                const auto use = std::get<input::Interact>(decode(wire, w.varint(hand).boolean(sneaking).bytes()).value().value());
                require(use.entity == entity && use.hand == hand && use.sneaking == sneaking && use.point.has_value() == point,
                        "interaction form, target, hand and final flag");
                if (point)
                    require(std::bit_cast<std::uint32_t>(use.point->x) == bits[0] &&
                            std::bit_cast<std::uint32_t>(use.point->y) == bits[1] &&
                            std::bit_cast<std::uint32_t>(use.point->z) == bits[2], "preserve signed zero and off-block points");
            }
        }
    }
}

CIRCUIT_TEST("entity interaction rejects incomplete, ambiguous and out of range fields") {
    for (int version : {769, 772}) {
        const server::Wire wire(version);
        const auto malformed = [&](const protocol::Writer& w) {
            const auto result = decode(wire, w.bytes());
            require(!result && result.error() == CodecError::malformed, "malformed interact");
        };
        for (int action : {-1, 3, INT32_MAX}) malformed(interact(wire, 5, action).boolean(false));
        for (int action : {0, 1, 2}) {
            auto w = interact(wire, 300, action);
            if (action == 2) w.f32(-0.25f).f32(1.5f).f32(0);
            if (action != 1) {
                for (int hand : {-1, 2, INT32_MAX}) {
                    auto bad = w;
                    malformed(bad.varint(hand).boolean(false));
                }
                w.varint(1);
            }
            auto wrong = w;
            // Any byte but zero is true (join/inputs, "lock byte").
            require(decode(wire, wrong.u8(2).bytes()).has_value(), "a flag of 2");
            w.boolean(true);
            const std::span<const std::byte> raw(w.bytes());
            for (std::size_t n = 1; n < raw.size(); ++n) {
                const auto prefix = decode(wire, raw.first(n));
                require(!prefix && prefix.error() == CodecError::incomplete, "truncated interact");
            }
            malformed(w.u8(0));
        }
        constexpr auto infinity = std::numeric_limits<float>::infinity();
        for (float value : {infinity, -infinity, std::numeric_limits<float>::quiet_NaN()}) {
            for (std::size_t axis = 0; axis < 3; ++axis) {
                std::array<float, 3> point{};
                point[axis] = value;
                // Passed over without an answer (join/inputs, "interact point nan").
                const auto passed = decode(wire, interact(wire, 1, 2).f32(point[0]).f32(point[1]).f32(point[2]).varint(1).boolean(true).bytes());
                require(passed.has_value() && !passed->has_value(), "no interaction at a place that is none");
            }
        }
        malformed(interact(wire, 7, 0).i32(-1).u8(16));
    }
}
} // namespace
