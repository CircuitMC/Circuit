// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace circuit::contracts {

// The unadorned, lower-case 8-4-4-4-12 form used by commands and the wire.
// A holder lookup in an entity turn does not need a heap allocation.
[[nodiscard]] constexpr std::array<char, 36> uuid_chars(std::uint64_t high, std::uint64_t low) noexcept {
    constexpr char digits[] = "0123456789abcdef";
    std::array<char, 36> out{};
    std::size_t i{};
    for (auto word : {high, low}) {
        for (int shift = 60; shift >= 0; shift -= 4) {
            if (i == 8 || i == 13 || i == 18 || i == 23) out[i++] = '-';
            out[i++] = digits[(word >> shift) & 15];
        }
    }
    return out;
}

[[nodiscard]] inline std::string uuid_text(std::uint64_t high, std::uint64_t low) {
    const auto text = uuid_chars(high, low);
    return {text.data(), text.size()};
}

} // namespace circuit::contracts
