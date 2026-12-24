// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/nbt.hpp>
#include <algorithm>
#include <string_view>
#include <utility>

namespace circuit::server::anvil {

// Data outside a completed column can be meaningful even when the
// structure index is empty. Preserve the whole record in that case.
// Derived caches alone do not require materializing an empty neighbour.
inline bool unfinished_work(const protocol::nbt::Tag& root, int section_count, bool selected_flat) {
    using protocol::nbt::TagType;
    const auto* status = root.find("Status");
    if (selected_flat && status && status->type() == TagType::string && root.find("sections") &&
        (status->text() == "minecraft:carvers" || status->text() == "minecraft:initialize_light")) return true;
    const auto* meta = root.find("structures");
    const bool canonical = meta && meta->find("starts") && meta->find("References");
    for (const auto key : {"block_ticks", "fluid_ticks", "block_entities", "entities"}) {
        const auto* queue = root.find(key);
        if (queue && (queue->type() != TagType::list || !queue->items().empty())) return true;
    }
    if (const auto* inhabited = root.find("InhabitedTime"); inhabited &&
        inhabited->type() == TagType::long_ && inhabited->integer() > 0) return true;
    if (const auto* pending = root.find("PostProcessing"); pending &&
        pending->type() == TagType::list && pending->element() == TagType::list &&
        std::cmp_equal(pending->items().size(), section_count) &&
        std::ranges::any_of(pending->items(), [](const auto& list) { return !list.items().empty(); }))
        return true;
    if (canonical && (root.find("blending_data") || root.find("below_zero_retrogen"))) return true;
    constexpr std::string_view fields[]{"DataVersion", "Status", "xPos", "yPos", "zPos", "LastUpdate",
        "InhabitedTime", "Heightmaps", "PostProcessing", "block_ticks", "fluid_ticks", "block_entities",
        "entities", "structures", "sections", "isLightOn", "blending_data", "below_zero_retrogen"};
    for (const auto& name : root.keys()) if (!std::ranges::contains(fields, name)) return true;
    if (const auto* sections = root.find("sections"); sections && sections->type() == TagType::list) {
        constexpr std::string_view known[]{"Y", "biomes", "block_states", "SkyLight", "BlockLight"};
        for (const auto& section : sections->items())
            for (const auto& name : section.keys()) if (!std::ranges::contains(known, name)) return true;
    }
    return false;
}
} // namespace circuit::server::anvil
