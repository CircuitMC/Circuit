// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../protocol/sound_tables.hpp"
#include <circuit/contracts/mob_voice.hpp>
#include <algorithm>
#include <array>
#include <cstdint>

namespace circuit::view {

// The registry holder of a creature's sound, one above its id, or zero if
// the version has no such sound. Every name is looked up once per version.
[[nodiscard]] inline std::int32_t voice_holder(std::int32_t protocol, const contracts::mob_voice::Cue& cue) {
    namespace voice = contracts::mob_voice;
    using Table = std::array<std::array<std::int32_t, voice::wolf_sets.size()>, voice::sounds.size()>;
    static const auto build = [](std::int32_t version) {
        Table table{};
        const auto names = protocol::detail::sound_table(version);
        for (std::size_t v = 0; v < table.size(); ++v) {
            const bool wolf = voice::sounds[v].name.starts_with("wolf.");
            for (std::size_t s = 0; s < table[v].size(); ++s) {
                if (!wolf && s != voice::classic) continue;
                const auto name = voice::Cue{static_cast<voice::Voice>(v), static_cast<std::uint8_t>(s)}.sound();
                if (const auto at = std::ranges::find(names, name); at != names.end())
                    table[v][s] = static_cast<std::int32_t>(at - names.begin()) + 1;
            }
        }
        return table;
    };
    static const auto old = build(769), current = build(772);
    return (protocol == 769 ? old : current)[std::to_underlying(cue.voice)][cue.set];
}

} // namespace circuit::view
