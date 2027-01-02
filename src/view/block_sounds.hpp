// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/trace.hpp>
#include <circuit/gameplay/block.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>

// The sounds of blocks as the official servers send them (the recordings
// behind tests/fixtures/clicks).
namespace circuit::view::block_sounds {
struct Row {
    std::string_view block;         // names without namespace
    std::int32_t protocol;          // the one release that sounds like this; 0 is every one
    std::string_view placed;        // an empty sound is none
    float volume, pitch;            // of `placed`
    std::string_view on, off;       // opened or pressed, closed or released
};
// By block name.
std::span<const Row> table() noexcept;

struct Heard {
    std::string name;
    float volume{1}, pitch{1};
    bool player{}; // in the players' category instead of the blocks'
    bool hostile{}; // in that of hostile creatures
};
// What a sound_played record after fire_charge_use sounds like; none for a
// block without that sound.
std::optional<Heard> of(const contracts::TraceRecord&, std::int32_t protocol);
// The sound of putting a block down.
std::optional<Heard> placed(gameplay::BlockState, std::int32_t protocol);
} // namespace circuit::view::block_sounds
