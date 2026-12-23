// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/random_sequence.hpp>
#include <array>
#include <bit>
#include <cassert>
#include <cstdint>

namespace circuit::gameplay::decoration {

// The seed path is local to decoration. Never draw from any simulation
// sequence, or advance a neighbour's generator in order to read its tree.
inline RandomSequence source(std::uint64_t seed) noexcept {
    return RandomSequence::create(std::bit_cast<std::int64_t>(seed), {}, {0, true, false});
}

inline std::uint64_t long_word(RandomSequence& rng) noexcept {
    const auto high = rng.next_long() & 0xffffffff00000000ull;
    const auto low = static_cast<std::uint32_t>(rng.next_long() >> 32);
    // The second word is signed. Addition can borrow from the high word.
    return high + static_cast<std::uint64_t>(std::bit_cast<std::int32_t>(low));
}

inline std::uint64_t weight(RandomSequence& rng) noexcept {
    return long_word(rng) | 1;
}

inline std::uint32_t draw(RandomSequence& rng, std::uint32_t bound) noexcept {
    assert(bound > 0 && bound <= 0x7fffffffu);
    // A bound of one still consumes a draw. Reject the incomplete bucket
    // at the top of the 31-bit range before reducing non-power-of-two bounds.
    if (std::has_single_bit(bound))
        return static_cast<std::uint32_t>(((rng.next_long() >> 33) * bound) >> 31);
    const auto limit = ((1u << 31) / bound) * bound;
    for (;;) {
        const auto value = static_cast<std::uint32_t>(rng.next_long() >> 33);
        if (value < limit) return value % bound;
    }
}

inline std::array<std::uint64_t, 2> weights(std::uint64_t seed) noexcept {
    auto sequence = source(seed);
    return {weight(sequence), weight(sequence)};
}

// Mix absolute chunk coordinates modulo 2^64. A separate cursor per
// placement keeps clipped proposals and other features independent.
inline RandomSequence stream(std::uint64_t seed, std::array<std::uint64_t, 2> factors,
                             std::uint64_t x, std::uint64_t z, unsigned step, unsigned feature) noexcept {
    const auto origin = 16 * (x * factors[0] + z * factors[1]);
    return source((seed ^ origin) + 10000ull * step + feature);
}

} // namespace circuit::gameplay::decoration
