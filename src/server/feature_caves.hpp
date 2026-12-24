// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "feature_trees.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <initializer_list>

namespace circuit::server::features::caves {
using namespace trees;

inline Names targets(const Compiler& c, std::string_view id, std::initializer_list<std::string_view> ordinary) {
    const auto* entries = c.packs.tag("block", id);
    if (!entries) return Names(ordinary);
    if (entries->size() > 4096) unsupported("feature block tag");
    Names result;
    for (const auto& key : *entries) {
        const auto type = gameplay::registry::find_block(c.plan.release, key);
        if (!type) unsupported("feature block tag entry");
        result.insert(gameplay::registry::game_name(*type));
    }
    return result;
}

inline Names protected_cells(const Compiler& c) {
    return targets(c, "minecraft:features_cannot_replace",
        {"bedrock", "spawner", "chest", "end_portal_frame", "reinforced_deepslate", "trial_spawner", "vault"});
}

inline bool option(const Json& node, std::string_view key, bool fallback = false) {
    if (!node.find(key)) return fallback;
    const auto& value = field(node, key);
    if (value.kind() != Kind::boolean) unsupported(key);
    return value.as_bool();
}
} // namespace circuit::server::features::caves
