// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "rich_text.hpp"
#include <circuit/contracts/bossbar.hpp>
#include <circuit/protocol/nbt.hpp>

namespace circuit::server {

[[nodiscard]] inline protocol::nbt::Tag styled_literal(const contracts::BossTitle& value) {
    using protocol::nbt::Tag;
    using Style = contracts::BossTitle;
    if (value.color.empty() && !value.present) return Tag::string(value.text);
    if (value.color == Style::whole) return rich::component(value);
    auto result = Tag::compound();
    if (!value.color.empty()) result.set("color", Tag::string(value.color));
    const auto flag = [&](const char* name, Style::Style mask) {
        if (value.present & mask) result.set(name, Tag::boolean(value.enabled & mask));
    };
    flag("underlined", Style::underlined);
    result.set("text", Tag::string(value.text));
    flag("bold", Style::bold);
    flag("italic", Style::italic);
    flag("strikethrough", Style::strikethrough);
    flag("obfuscated", Style::obfuscated);
    return result;
}

[[nodiscard]] inline protocol::nbt::Tag literal_style(const contracts::BossTitle& value) {
    auto result = protocol::nbt::Tag::compound();
    const auto label = styled_literal(value);
    for (std::size_t i = 0; i < label.keys().size(); ++i)
        if (label.keys()[i] != "text") result.set(label.keys()[i], label.items()[i]);
    return result;
}
} // namespace circuit::server
