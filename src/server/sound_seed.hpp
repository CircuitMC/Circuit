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
} // namespace circuit::server
