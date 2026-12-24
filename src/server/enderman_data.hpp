// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/evidence/content.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/protocol/nbt.hpp>
#include <algorithm>
#include <optional>
#include <vector>

namespace circuit::server::enderman_data {

// Both command compounds and region files use the block-state codec.
// Resolve omissions with the source release's default state before
// mapping to a simulation state. A command may set a non-holdable block.
inline std::optional<gameplay::BlockState> carried(std::string_view release, const protocol::nbt::Tag& tag) {
    using protocol::nbt::TagType;
    namespace registry = gameplay::registry;
    if (tag.type() != TagType::compound) return {};
    const auto* name = tag.find("Name");
    const auto* props = tag.find("Properties");
    if (!name || name->type() != TagType::string || tag.keys().size() != (props ? 2U : 1U)) return {};
    const auto* mapping = evidence::ContentMapping::for_game_version(release);
    const auto block = registry::find_block(release, name->text());
    if (!mapping || !block) return {};
    std::vector<registry::Property> values;
    if (props) {
        if (props->type() != TagType::compound) return {};
        for (const auto& key : props->keys()) {
            const auto& value = *props->find(key);
            if (value.type() != TagType::string ||
                std::ranges::any_of(values, [&](const auto& kv) { return kv.first == key; })) return {};
            values.emplace_back(key, value.text());
        }
    }
    const auto id = registry::state_of(*block, values);
    if (!id) return {};
    const auto state = mapping->block(registry::notation(*id));
    if (!state || gameplay::registry_equivalent(*state) != id) return {};
    return state->is_air() ? gameplay::BlockState{} : *state;
}

inline std::optional<contracts::PlayerKey> angry_at(const protocol::nbt::Tag& tag) {
    if (tag.type() != protocol::nbt::TagType::int_array || tag.array().size() != 4) return {};
    const auto pair = [&](unsigned i) {
        const auto hi = static_cast<std::uint32_t>(tag.array()[i]);
        return (std::uint64_t{hi} << 32) | static_cast<std::uint32_t>(tag.array()[i+1]);
    };
    const contracts::PlayerKey key{pair(0), pair(2)};
    if (key == contracts::PlayerKey{}) return {};
    return key;
}

} // namespace circuit::server::enderman_data
