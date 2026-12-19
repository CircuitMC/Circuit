// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/trace.hpp>

namespace circuit::contracts::contact_position {

// The subject may have moved or been removed by publication time.
// Retain the sound origin in 1/16384 blocks. Truncate before subtracting
// the cell origin to preserve the signed eighths on the wire.
[[nodiscard]] inline std::uint64_t encode(std::uint8_t code, Vec3 origin) noexcept {
    if (!within_border(origin) || origin.y < -4096 || origin.y > 4098) return 0;
    const auto pos = block_of(origin);
    const auto part = [](double value, std::int32_t cell) {
        return static_cast<std::uint64_t>(static_cast<std::int64_t>(value * 16384) - std::int64_t{cell} * 16384);
    };
    return code | (part(origin.x, pos.x) << 16) | (part(origin.y, pos.y) << 32) | (part(origin.z, pos.z) << 48);
}

[[nodiscard]] constexpr bool valid(const TraceRecord& e) noexcept {
    if ((e.c & 0xff00) || !within_border(e.pos) || e.pos.y < -4096 || e.pos.y > 4098) return false;
    const auto fits = [&](int shift, std::int32_t cell) {
        // Truncating a small negative coordinate can put the stored
        // fraction on the next integer while its original cell is -1.
        const auto bits = static_cast<std::uint16_t>(e.c >> shift);
        return bits < 16384 || (bits == 16384 && cell < 0);
    };
    return fits(16, e.pos.x) && fits(32, e.pos.y) && fits(48, e.pos.z) &&
           (e.pos.y != 4098 || !(e.c & (0xffffULL << 32)));
}

[[nodiscard]] constexpr Vec3 origin(const TraceRecord& e) noexcept {
    const auto part = [&](int shift) { return static_cast<std::uint16_t>(e.c >> shift) / 16384.; };
    return {e.pos.x + part(16), e.pos.y + part(32), e.pos.z + part(48)};
}

} // namespace circuit::contracts::contact_position
