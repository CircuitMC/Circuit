// SPDX-License-Identifier: AGPL-3.0-only
#include "placed_container.hpp"
#include <algorithm>

namespace circuit::server {

std::optional<contracts::ComponentPatch> placed_container(const protocol::ComponentCodec& codec,
                                                        const protocol::ComponentContext& ctx,
                                                        const contracts::ComponentPatch& patch) {
    if (patch.empty()) return patch;
    const auto type = codec.type_id("block_entity_data");
    if (!type || patch.protocol() != codec.protocol()) return {};
    const auto added = patch.added();
    const auto removed = patch.removed();
    const auto entry = std::ranges::find(added, *type, &contracts::ComponentPatch::Added::type);
    if (entry == added.end()) return patch;
    const auto tag = codec.to_save(*type, entry->value, ctx);
    if (!tag || tag->type() != protocol::nbt::TagType::compound || codec.from_save(*type, *tag, ctx) != entry->value)
        return {};
    const auto* id = tag->find("id");
    if (!id || id->type() != protocol::nbt::TagType::string) return {};
    // For these inventories the item's own slots and name (including
    // their empty defaults) supersede the embedded Items and CustomName.
    // Never retain a stale payload that could be applied again on a drop.
    for (const auto& key : tag->keys())
        if (key != "id" && key != "x" && key != "y" && key != "z" && key != "Items" && key != "CustomName") return {};
    std::vector<contracts::ComponentPatch::Added> rest;
    rest.reserve(added.size() - 1);
    for (const auto& field : added) if (field.type != *type) rest.push_back(field);
    return contracts::ComponentPatch::make(codec.protocol(), std::move(rest),
                                           {removed.begin(), removed.end()}, patch.typed());
}

} // namespace circuit::server
