// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/potions.hpp>
#include <circuit/protocol/components.hpp>
#include <string>

namespace circuit::server {

// The component's custom name is a translation suffix. Only preset
// identifiers lose their strength and duration prefixes.
inline std::string potion_suffix(const protocol::ComponentCodec& codec, const contracts::ComponentPatch& patch) {
    const auto contents = codec.potion_contents_of(patch, protocol::ComponentCodec::PotionUse::drink);
    if (contents && contents->custom_name) return *contents->custom_name;
    const auto id = contents ? contents->potion : codec.potion_of(patch);
    const auto presets = gameplay::potions::names();
    if (!id || *id >= presets.size()) return "empty";
    auto name = presets[*id].substr(10);
    if (name.starts_with("long_")) name.remove_prefix(5);
    if (name.starts_with("strong_")) name.remove_prefix(7);
    return std::string(name);
}
} // namespace circuit::server
