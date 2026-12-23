// SPDX-License-Identifier: AGPL-3.0-only
#include "sign_data.hpp"
#include "wire.hpp"
#include <circuit/auth/json.hpp>
#include <algorithm>
#include <array>
#include <stdexcept>

namespace circuit::server {
namespace {
using protocol::nbt::Tag;
using Type = protocol::nbt::TagType;
constexpr std::array<std::string_view, 16> dyes{
    "white", "orange", "magenta", "light_blue", "yellow", "lime", "pink", "gray",
    "light_gray", "cyan", "purple", "blue", "brown", "green", "red", "black"
};
Tag face(const gameplay::SignSide& side, int version) {
    auto result = Tag::compound();
    result.set("has_glowing_text", Tag::byte(side.glowing));
    result.set("color", Tag::string(std::string(dyes.at(side.color))));
    auto lines = Tag::list(Type::string);
    for (const auto& text : side.lines)
        lines.push(Tag::string(version == 769 ? "\"" + json_escape(text) + "\"" : text));
    result.set("messages", std::move(lines));
    return result;
}
bool flag(const Tag* tag, bool& out) {
    if (!tag) return true;
    if (tag->type() != Type::byte_ || (tag->integer() != 0 && tag->integer() != 1)) return false;
    out = tag->integer() != 0;
    return true;
}
bool face(const Tag* tag, int version, gameplay::SignSide& side) {
    if (!tag) return true;
    if (tag->type() != Type::compound || !flag(tag->find("has_glowing_text"), side.glowing)) return false;
    for (const auto& key : tag->keys())
        if (key != "messages" && key != "has_glowing_text" && key != "color") return false;
    if (const auto* color = tag->find("color")) {
        if (color->type() != Type::string) return false;
        const auto it = std::ranges::find(dyes, color->text());
        if (it == dyes.end()) return false;
        side.color = static_cast<std::uint8_t>(it - dyes.begin());
    }
    const auto* lines = tag->find("messages");
    if (!lines || lines->type() != Type::list || lines->element() != Type::string || lines->items().size() != 4)
        return false;
    for (std::size_t i = 0; i < 4; ++i) {
        const auto& text = lines->items()[i].text();
        if (version == 769) {
            const auto json = auth::Json::parse(text, 2);
            if (!json || json->kind() != auth::Json::Kind::string) return false;
            side.lines[i] = json->as_string();
        } else {
            side.lines[i] = text;
        }
    }
    return side.valid();
}
} // namespace

Tag sign_data(const gameplay::SignText& sign, int version, std::optional<contracts::BlockPos> full) {
    if (!sign.valid() || (version != 769 && version != 772)) throw std::logic_error("invalid sign");
    auto out = Tag::compound();
    out.set("back_text", face(sign.back, version));
    if (full && version == 772) out.set("components", Tag::compound());
    out.set("is_waxed", Tag::byte(sign.waxed));
    if (full) {
        out.set("x", Tag::int_(full->x));
        out.set("y", Tag::int_(full->y));
        out.set("z", Tag::int_(full->z));
        out.set("id", Tag::string(sign.hanging ? "minecraft:hanging_sign" : "minecraft:sign"));
    }
    out.set("front_text", face(sign.front, version));
    return out;
}

std::optional<gameplay::SignRecord> read_sign_data(const Tag& src, int version, bool hanging) {
    if (src.type() != Type::compound || (version != 769 && version != 772)) return {};
    const auto* id = src.find("id");
    if (!id || id->type() != Type::string || id->text() != (hanging ? "minecraft:hanging_sign" : "minecraft:sign"))
        return {};
    for (const auto& key : src.keys()) {
        if (key == "id" || key == "x" || key == "y" || key == "z" ||
            key == "front_text" || key == "back_text" || key == "is_waxed") continue;
        const auto* value = src.find(key);
        if (key == "components" && value->type() == Type::compound && value->keys().empty()) continue;
        if (key == "keepPacked" && value->type() == Type::byte_ && !value->integer()) continue;
        return {};
    }
    gameplay::SignText sign{.hanging = hanging};
    if (!flag(src.find("is_waxed"), sign.waxed) || !face(src.find("front_text"), version, sign.front) ||
        !face(src.find("back_text"), version, sign.back)) return {};
    return gameplay::SignRecord(std::move(sign));
}
} // namespace circuit::server
