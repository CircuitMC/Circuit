// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/nbt.hpp>
#include <algorithm>
#include <utility>

namespace circuit::protocol::nbt {

// When a heterogeneous sequence needs an NBT list, the game wraps the
// non-compounds in single-entry compounds with an empty key. Interpret
// that key only at boundaries that use this representation.
[[nodiscard]] inline const Tag& list_element(const Tag& item) {
    if (item.keys().size() == 1 && item.keys().front().empty()) return item.items().front();
    return item;
}

[[nodiscard]] inline Tag list_elements(std::vector<Tag> elements) {
    const auto type = elements.empty() ? TagType::end : elements.front().type();
    const bool mixed = std::ranges::any_of(elements, [type](const Tag& item) { return item.type() != type; });
    auto list = Tag::list(mixed ? TagType::compound : type);
    for (auto& item : elements) {
        if (mixed && item.type() != TagType::compound) {
            auto wrapped = Tag::compound();
            wrapped.set("", std::move(item));
            list.push(std::move(wrapped));
        } else list.push(std::move(item));
    }
    return list;
}

} // namespace circuit::protocol::nbt
