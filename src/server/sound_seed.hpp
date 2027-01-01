// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstdint>

namespace circuit::server {
// A client picks one of the variants of a sound by its seed. Neighboring
// counts would all pick the same one, so they are scattered over 64 bits.
[[nodiscard]] constexpr std::uint64_t scatter(std::uint64_t x) noexcept {
    x *= 0x9e3779b97f4a7c15u;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9u;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebu;
    return x ^ (x >> 31);
}

// One presentation stream per session collection. All listeners hear
// the same pitch and seed without consuming simulation randomness.
inline std::uint64_t sound_random(std::uint64_t& state) noexcept {
    auto n = (state += 0x9e3779b97f4a7c15u);
    n = (n ^ (n >> 30)) * 0xbf58476d1ce4e5b9u;
    n = (n ^ (n >> 27)) * 0x94d049bb133111ebu;
    return n ^ (n >> 31);
}

// The voice of a body: most often near its own pitch, at most a fifth away.
inline float voice_pitch(std::uint64_t& state, bool young = false) noexcept {
    const auto bits = sound_random(state);
    const auto high = static_cast<float>(bits >> 40) * 0x1p-24F;
    const auto low = static_cast<float>(bits & 0xffffffU) * 0x1p-24F;
    return (young ? 1.5F : 1.F) + (high - low) * .2F;
}
} // namespace circuit::server
