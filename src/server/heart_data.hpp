// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/nbt.hpp>
#include <bit>

namespace circuit::server {
inline protocol::nbt::Tag heart_tag(const contracts::Heart& h, int protocol) {
    using protocol::nbt::Tag;
    auto box = Tag::compound();
    box.set("id",Tag::string("minecraft:creaking_heart"));
    if (protocol == 772) box.set("components",Tag::compound());
    if (h.linked()) {
        const auto word = [](std::uint64_t x) { return std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(x)); };
        box.set("creaking",Tag::int_array({word(h.high>>32),word(h.high),word(h.low>>32),word(h.low)}));
    }
    return box;
}

// Keep unfamiliar block payloads opaque instead of giving an incomplete
// UUID to a running heart and summoning an extra guardian.
inline std::optional<gameplay::BlockEntity> read_heart(const protocol::nbt::Tag& tag, int protocol) {
    using protocol::nbt::TagType;
    if (tag.type() != TagType::compound || (protocol != 769 && protocol != 772)) return {};
    gameplay::BlockEntity box;
    box.kind = gameplay::BlockType::other;
    auto& h = box.heart.edit();
    for (const auto& k : tag.keys()) {
        const auto& v = *tag.find(k);
        if ((k == "x" || k == "y" || k == "z") && v.type() == TagType::int_) continue;
        if (k == "id" && v.type() == TagType::string && v.text() == "minecraft:creaking_heart") continue;
        if (k == "keepPacked" && v.type() == TagType::byte_ && !v.integer()) continue;
        if (k == "components" && v.type() == TagType::compound && v.keys().empty() && protocol == 772) continue;
        if (k != "creaking" || v.type() != TagType::int_array || v.array().size() != 4) return {};
        const auto word = [&](int i) -> std::uint64_t { return static_cast<std::uint32_t>(v.array()[i]); };
        h.high = (word(0)<<32) | word(1);
        h.low = (word(2)<<32) | word(3);
        if (!h.linked()) return {};
    }
    return box;
}
} // namespace circuit::server
