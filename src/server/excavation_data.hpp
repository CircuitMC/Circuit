// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/nbt.hpp>

namespace circuit::server {

inline gameplay::BlockEntity buried(std::string key, std::int64_t seed) {
    gameplay::BlockEntity box;
    box.kind = gameplay::BlockType::other;
    contracts::Excavation e;
    e.table = std::move(key);
    e.seed = seed;
    box.treasure = contracts::Brushable{std::move(e)};
    return box;
}

// Disk and operator input never supply progress, an exposed face or the
// result of a future roll. Let the caller retain unrecognized disk data.
template<class Read>
std::optional<gameplay::BlockEntity> read_excavation(const protocol::nbt::Tag& tag, int protocol, Read&& read) {
    using protocol::nbt::TagType;
    if (tag.type() != TagType::compound) return {};
    for (const auto& k : tag.keys()) {
        if (k == "item" || k == "LootTable" || k == "LootTableSeed") continue;
        const auto& v = *tag.find(k);
        if ((k == "x" || k == "y" || k == "z") && v.type() == TagType::int_) continue;
        if (k == "id" && v.type() == TagType::string && v.text() == "minecraft:brushable_block") continue;
        if (k == "keepPacked" && v.type() == TagType::byte_ && v.integer() == 0) continue;
        if (k == "components" && v.type() == TagType::compound && v.keys().empty()) continue;
        return {};
    }
    contracts::Excavation e;
    const auto* seed = tag.find("LootTableSeed");
    if (const auto* table = tag.find("LootTable")) {
        if (tag.find("item") || table->type() != TagType::string || table->text().empty() ||
            (seed && seed->type() != TagType::long_)) return {};
        e.table = table->text();
        if (!e.table.contains(':')) e.table.insert(0, "minecraft:");
        if (seed) e.seed = seed->integer();
    } else if (seed) return {};
    else if (const auto* value = tag.find("item")) {
        if (value->type() != TagType::compound) return {};
        for (const auto& k : value->keys()) if (k != "id" && k != "count" && k != "components") return {};
        if (!value->keys().empty()) {
            auto item = read(*value);
            if (!item || item->empty()) return {};
            e.item = std::move(*item);
        }
    }
    gameplay::BlockEntity box;
    box.kind = gameplay::BlockType::other;
    box.treasure = contracts::Brushable{std::move(e)};
    if (!box.valid_treasure() || !box.bound_protocol(protocol)) return {};
    return box;
}

} // namespace circuit::server
