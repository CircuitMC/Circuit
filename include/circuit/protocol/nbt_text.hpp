// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/nbt.hpp>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace circuit::protocol::nbt {

// An NBT string counts its bytes of modified UTF-8 in 16 bits. The writers
// throw above that, so text from players is checked where it is admitted.
inline constexpr std::size_t max_string_bytes = 65535;

// The encoded size of UTF-8 text: U+0000 takes two bytes there and a
// supplementary character two surrogates of three bytes.
[[nodiscard]] constexpr std::size_t encoded_size(std::string_view text) noexcept {
    std::size_t bytes = text.size();
    for (const unsigned char c : text) bytes += c == 0 ? 1 : c >= 0xF0 ? 2 : 0;
    return bytes;
}
[[nodiscard]] constexpr bool encodable(std::string_view text) noexcept { return encoded_size(text) <= max_string_bytes; }

[[nodiscard]] inline bool encodable(const Tag& value) {
    return encodable(std::string_view(value.text())) &&
        std::ranges::all_of(value.keys(), [](const auto& key) { return encodable(std::string_view(key)); }) &&
        std::ranges::all_of(value.items(), [](const Tag& item) { return encodable(item); });
}

// The start of `text` that an NBT string can hold, cut between characters.
[[nodiscard]] constexpr std::string_view encodable_prefix(std::string_view text, std::size_t limit = max_string_bytes) noexcept {
    std::size_t bytes{}, end{};
    while (end < text.size()) {
        auto next = end + 1;
        while (next < text.size() && (static_cast<unsigned char>(text[next]) & 0xC0) == 0x80) ++next;
        bytes += encoded_size(text.substr(end, next - end));
        if (bytes > limit) break;
        end = next;
    }
    return text.substr(0, end);
}
} // namespace circuit::protocol::nbt
