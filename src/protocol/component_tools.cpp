// SPDX-License-Identifier: AGPL-3.0-only
#include "component_tools.hpp"
#include <circuit/protocol/content.hpp>
#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <utility>
#include <vector>

namespace circuit::protocol::detail {
namespace {
using nbt::Tag;
using nbt::TagType;

constexpr std::size_t max_entries = 1u << 16; // protocol array limit

bool only(const Tag& value, std::initializer_list<std::string_view> keys) {
    return value.type() == TagType::compound && std::ranges::all_of(value.keys(), [&](const auto& key) {
        return std::ranges::find(keys, key) != keys.end();
    });
}
bool whole(const Tag& value) {
    return value.type() == TagType::byte_ || value.type() == TagType::short_ || value.type() == TagType::int_ ||
           value.type() == TagType::long_;
}
// A field that has a default when it is missing. Nothing for a wrong value.
std::optional<std::int32_t> count(const Tag& value, std::string_view key, std::int32_t fallback, std::int32_t least) {
    const auto* field = value.find(key);
    if (!field) return fallback;
    if (!whole(*field) || field->integer() < least || field->integer() > INT32_MAX) return {};
    return static_cast<std::int32_t>(field->integer());
}
std::optional<float> amount(const Tag& value, std::string_view key, float fallback) {
    const auto* field = value.find(key);
    if (!field) return fallback;
    if (whole(*field)) return static_cast<float>(field->integer());
    if (field->type() != TagType::float_ && field->type() != TagType::double_) return {};
    return static_cast<float>(field->real());
}
std::optional<bool> flag(const Tag& value, std::string_view key, bool fallback) {
    const auto* field = value.find(key);
    if (!field) return fallback;
    if (field->type() != TagType::byte_ || (field->integer() != 0 && field->integer() != 1)) return {};
    return field->integer() != 0;
}

// Blocks or items: a tag ("#minecraft:logs"), one name, or a list of names.
std::optional<Tag> save_set(Reader& in, const ContentTables& tables, bool blocks) {
    const auto size = in.varint();
    if (!size || *size < 0 || std::cmp_greater(*size, max_entries)) return {};
    if (*size == 0) {
        const auto tag = in.identifier();
        if (!tag) return {};
        return Tag::string("#" + *tag);
    }
    auto names = Tag::list(TagType::string);
    for (std::int32_t i = 1; i < *size; ++i) {
        const auto id = in.varint();
        const auto name = !id ? std::nullopt : blocks ? tables.block_name(*id) : tables.item_name(*id);
        if (!name) return {};
        names.push(Tag::string(std::string(*name)));
    }
    if (names.items().size() == 1) return Tag(names.items().front());
    return names;
}
bool load_set(const Tag* value, Writer& out, const ContentTables& tables, bool blocks) {
    if (!value) return false;
    if (value->type() == TagType::string && value->text().starts_with('#')) {
        const auto tag = std::string_view(value->text()).substr(1);
        if (!valid_identifier(tag)) return false;
        out.varint(0).string(tag.contains(':') ? std::string(tag) : "minecraft:" + std::string(tag));
        return true;
    }
    const auto entry = [&](const Tag& name) {
        if (name.type() != TagType::string) return false;
        const auto key = name.text().contains(':') ? name.text() : "minecraft:" + name.text();
        const auto id = blocks ? tables.block_id(key) : tables.item_id(key);
        if (id) out.varint(*id);
        return id.has_value();
    };
    if (value->type() == TagType::string) {
        out.varint(2);
        return entry(*value);
    }
    if (value->type() != TagType::list || value->items().size() >= max_entries) return false;
    out.varint(static_cast<std::int32_t>(value->items().size() + 1));
    return std::ranges::all_of(value->items(), entry);
}

std::optional<Tag> save_lodestone(Reader& in) {
    auto out = Tag::compound();
    const auto present = in.boolean();
    if (!present) return {};
    if (*present) {
        const auto dimension = in.identifier();
        const auto at = in.position();
        if (!dimension || !at) return {};
        auto target = Tag::compound();
        target.set("dimension", Tag::string(*dimension));
        target.set("pos", Tag::int_array({at->x, at->y, at->z}));
        out.set("target", std::move(target));
    }
    const auto tracked = in.boolean();
    if (!tracked) return {};
    if (!*tracked) out.set("tracked", Tag::boolean(false));
    return out;
}
bool load_lodestone(const Tag& value, Writer& out) {
    const auto tracked = flag(value, "tracked", true);
    if (!only(value, {"target", "tracked"}) || !tracked) return false;
    const auto* target = value.find("target");
    out.boolean(target != nullptr);
    if (target) {
        const auto* dimension = target->find("dimension");
        const auto* at = target->find("pos");
        if (!only(*target, {"dimension", "pos"}) || !dimension || dimension->type() != TagType::string ||
            !valid_identifier(dimension->text()) || !at) return false;
        // Commands may write the array as a list.
        std::vector<std::int64_t> parts;
        if (at->type() == TagType::int_array) parts.assign(at->array().begin(), at->array().end());
        else if (at->type() == TagType::list) {
            for (const auto& item : at->items()) {
                if (!whole(item)) return false;
                parts.push_back(item.integer());
            }
        }
        if (parts.size() != 3 || std::ranges::any_of(parts, [](auto n) { return !std::in_range<std::int32_t>(n); })) return false;
        const WirePosition pos{static_cast<std::int32_t>(parts[0]), static_cast<std::int32_t>(parts[1]), static_cast<std::int32_t>(parts[2])};
        // The network form keeps fewer bits than the file.
        if (unpack_position(pack_position(pos)) != pos) return false;
        out.string(dimension->text()).position(pos);
    }
    out.boolean(*tracked);
    return true;
}

std::optional<Tag> save_tool_rules(std::int32_t protocol, Reader& in, const ContentTables& tables) {
    const auto size = in.length(max_entries, 3);
    if (!size) return {};
    auto rules = Tag::list(TagType::end);
    for (std::size_t i = 0; i < *size; ++i) {
        auto rule = Tag::compound();
        auto blocks = save_set(in, tables, true);
        if (!blocks) return {};
        rule.set("blocks", std::move(*blocks));
        const auto fast = in.boolean();
        if (!fast) return {};
        if (*fast) {
            const auto speed = in.f32();
            if (!speed) return {};
            rule.set("speed", Tag::float_(*speed));
        }
        const auto decides = in.boolean();
        if (!decides) return {};
        if (*decides) {
            const auto drops = in.boolean();
            if (!drops) return {};
            rule.set("correct_for_drops", Tag::boolean(*drops));
        }
        rules.push(std::move(rule));
    }
    const auto speed = in.f32();
    const auto wear = in.varint();
    if (!speed || !wear) return {};
    auto out = Tag::compound();
    out.set("rules", std::move(rules));
    if (*speed != 1.0f) out.set("default_mining_speed", Tag::float_(*speed));
    if (*wear != 1) out.set("damage_per_block", Tag::int_(*wear));
    if (protocol != 769) {
        const auto creative = in.boolean();
        if (!creative) return {};
        if (!*creative) out.set("can_destroy_blocks_in_creative", Tag::boolean(false));
    }
    return out;
}
bool load_tool_rules(std::int32_t protocol, const Tag& value, Writer& out, const ContentTables& tables) {
    const auto* rules = value.find("rules");
    const auto speed = amount(value, "default_mining_speed", 1.0f);
    const auto wear = count(value, "damage_per_block", 1, 0);
    const auto creative = flag(value, "can_destroy_blocks_in_creative", true);
    if (!only(value, {"rules", "default_mining_speed", "damage_per_block", "can_destroy_blocks_in_creative"}) ||
        (protocol == 769 && value.find("can_destroy_blocks_in_creative")) || !rules || rules->type() != TagType::list ||
        rules->items().size() > max_entries || !speed || !wear || !creative) return false;
    out.varint(static_cast<std::int32_t>(rules->items().size()));
    for (const auto& rule : rules->items()) {
        if (!only(rule, {"blocks", "speed", "correct_for_drops"}) || !load_set(rule.find("blocks"), out, tables, true)) return false;
        const auto fast = amount(rule, "speed", 0);
        const auto drops = flag(rule, "correct_for_drops", false);
        if (!fast || !drops) return false;
        out.boolean(rule.find("speed") != nullptr);
        if (rule.find("speed")) out.f32(*fast);
        out.boolean(rule.find("correct_for_drops") != nullptr);
        if (rule.find("correct_for_drops")) out.boolean(*drops);
    }
    out.f32(*speed).varint(*wear);
    if (protocol != 769) out.boolean(*creative);
    return true;
}
} // namespace

bool tool_component(std::string_view key) noexcept {
    return key == "lodestone_tracker" || key == "tool" || key == "weapon" || key == "repairable" || key == "enchantable";
}

std::optional<Tag> save_tool(std::int32_t protocol, std::string_view key, std::span<const std::byte> bytes) {
    const auto* tables = ContentTables::for_protocol(protocol);
    if (!tables) return {};
    Reader in(bytes);
    std::optional<Tag> out;
    if (key == "lodestone_tracker") out = save_lodestone(in);
    else if (key == "tool") out = save_tool_rules(protocol, in, *tables);
    else if (key == "enchantable") {
        const auto value = in.varint();
        if (!value || *value < 1) return {};
        out = Tag::compound();
        out->set("value", Tag::int_(*value));
    } else if (key == "repairable") {
        auto items = save_set(in, *tables, false);
        if (!items) return {};
        out = Tag::compound();
        out->set("items", std::move(*items));
    } else if (key == "weapon") {
        const auto wear = in.varint();
        const auto pause = in.f32();
        if (!wear || !pause) return {};
        out = Tag::compound();
        if (*wear != 1) out->set("item_damage_per_attack", Tag::int_(*wear));
        if (*pause != 0) out->set("disable_blocking_for_seconds", Tag::float_(*pause));
    }
    if (in.remaining()) return {};
    return out;
}

std::optional<Bytes> load_tool(std::int32_t protocol, std::string_view key, const Tag& value) {
    const auto* tables = ContentTables::for_protocol(protocol);
    if (!tables) return {};
    Writer out;
    if (key == "lodestone_tracker") {
        if (!load_lodestone(value, out)) return {};
    } else if (key == "tool") {
        if (!load_tool_rules(protocol, value, out, *tables)) return {};
    } else if (key == "enchantable") {
        const auto level = count(value, "value", 0, 1);
        if (!only(value, {"value"}) || !level || *level < 1) return {};
        out.varint(*level);
    } else if (key == "repairable") {
        if (!only(value, {"items"}) || !load_set(value.find("items"), out, *tables, false)) return {};
    } else if (key == "weapon") {
        const auto wear = count(value, "item_damage_per_attack", 1, 0);
        const auto pause = amount(value, "disable_blocking_for_seconds", 0);
        if (!only(value, {"item_damage_per_attack", "disable_blocking_for_seconds"}) || !wear || !pause || !(*pause >= 0)) return {};
        out.varint(*wear).f32(*pause);
    } else return {};
    return out.take();
}

} // namespace circuit::protocol::detail
