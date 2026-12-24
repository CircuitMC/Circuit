// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>
#include <algorithm>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <vector>

namespace circuit::test {

// A detached column does not carry the level's next block entity order:
// the generation header owns it.
[[nodiscard]] inline gameplay::LevelDump column_payload(gameplay::LevelDump level) {
    level.next_block_entity_order = 0;
    return level;
}

// The optional markers of a checkpoint, outermost first and without the base format.
[[nodiscard]] inline std::vector<std::int32_t> format_markers(std::span<const std::byte> bytes) {
    std::vector<std::int32_t> out;
    for (std::size_t at = 8; at + 4 <= bytes.size(); at += 4) {
        std::uint32_t value{};
        for (std::size_t i = 0; i < 4; ++i) value = (value << 8) | std::to_integer<std::uint32_t>(bytes[at + i]);
        if (value <= 55) return out;
        out.push_back(static_cast<std::int32_t>(value));
    }
    throw std::invalid_argument("no base format");
}

// Every avatar with a finished turn retains its statistics (167) and join
// profile (164), and a body in the air its motion (132, 138). Tests of
// another record compare the remaining markers exactly.
[[nodiscard]] inline std::vector<std::int32_t> markers_beside_avatars(std::span<const std::byte> bytes) {
    auto out = format_markers(bytes);
    std::erase_if(out, [](auto marker) { return marker == 167 || marker == 164 || marker == 138 || marker == 132; });
    return out;
}

} // namespace circuit::test
