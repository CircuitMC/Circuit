// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/nbt.hpp>

namespace circuit::server::anvil {

inline void write_entity_tags(protocol::nbt::Tag& out, const gameplay::EntityTags& tags) {
    if (tags.values().empty()) return;
    auto list = protocol::nbt::Tag::list(protocol::nbt::TagType::string);
    for (const auto& name : tags.values()) list.push(protocol::nbt::Tag::string(name));
    out.set("Tags", std::move(list));
}

inline std::optional<gameplay::EntityTags> read_entity_tags(const protocol::nbt::Tag& list) {
    using protocol::nbt::TagType;
    if (list.type() != TagType::list || list.element() != TagType::string ||
        list.items().empty() || list.items().size() > gameplay::EntityTags::max_count) return {};
    std::vector<std::string> names;
    auto remaining = gameplay::EntityTags::max_bytes;
    for (const auto& name : list.items()) {
        if (name.text().size() > remaining) return {};
        remaining -= name.text().size();
        names.emplace_back(name.text());
    }
    return gameplay::EntityTags::make(std::move(names));
}

} // namespace circuit::server::anvil
