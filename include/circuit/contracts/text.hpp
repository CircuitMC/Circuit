// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>

namespace circuit::contracts {

// Count the UTF-16 units of a standard UTF-8 string. Invalid input and
// strings exceeding the supplied unit budget both fail without truncation.
[[nodiscard]] inline constexpr std::optional<std::size_t> utf16_length(
    std::string_view s, std::size_t limit = std::numeric_limits<std::size_t>::max()) noexcept {
    std::size_t units = 0;
    for (std::size_t i = 0; i < s.size();) {
        const auto c = static_cast<unsigned char>(s[i]);
        std::size_t n;
        std::uint32_t cp;
        if (c < 0x80) { n = 1; cp = c; }
        else if ((c & 0xE0) == 0xC0) { n = 2; cp = c & 0x1F; }
        else if ((c & 0xF0) == 0xE0) { n = 3; cp = c & 0x0F; }
        else if ((c & 0xF8) == 0xF0) { n = 4; cp = c & 0x07; }
        else return std::nullopt;
        if (n > s.size() - i) return std::nullopt;
        for (std::size_t k = 1; k < n; ++k) {
            const auto cc = static_cast<unsigned char>(s[i + k]);
            if ((cc & 0xC0) != 0x80) return std::nullopt;
            cp = (cp << 6) | (cc & 0x3F);
        }
        // Reject overlong forms, surrogates and values beyond U+10FFFF.
        if ((n == 2 && cp < 0x80) || (n == 3 && cp < 0x800) || (n == 4 && cp < 0x10000) || cp > 0x10FFFF
            || (cp >= 0xD800 && cp <= 0xDFFF))
            return std::nullopt;
        const std::size_t width = cp > 0xFFFF ? 2 : 1;
        if (width > limit - units) return std::nullopt;
        units += width;
        i += n;
    }
    return units;
}

} // namespace circuit::contracts
