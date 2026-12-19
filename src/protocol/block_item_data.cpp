// SPDX-License-Identifier: AGPL-3.0-only
#include "block_item_data.hpp"
#include <stdexcept>

namespace circuit::protocol::detail {
namespace {
using nbt::Tag;
using nbt::TagType;
constexpr std::size_t max_entries = 1u << 16;

// A property must fit both the network string and the NBT name or value.
bool fits(std::string_view value) {
    const auto length = utf16_units(value);
    return length && *length <= max_string_units && nbt::to_modified_utf8(value).size() <= 65535;
}
} // namespace

std::optional<Tag> save_block_state(std::span<const std::byte> value) {
    Reader in(value);
    const auto count = in.length(max_entries, 2);
    if (!count) return {};
    auto result = Tag::compound();
    for (std::size_t i = 0; i < *count; ++i) {
        auto key = in.string();
        auto text = in.string();
        if (!key || !text || !fits(*key) || !fits(*text) || result.find(*key)) return {};
        result.set(std::move(*key), Tag::string(std::move(*text)));
    }
    if (in.remaining()) return {};
    return result;
}

std::optional<Bytes> load_block_state(const Tag& value) {
    if (value.type() != TagType::compound || value.keys().size() > max_entries) return {};
    Writer out;
    out.varint(static_cast<std::int32_t>(value.keys().size()));
    for (std::size_t i = 0; i < value.keys().size(); ++i) {
        const auto& text = value.items()[i];
        const auto& key = value.keys()[i];
        if (text.type() != TagType::string || !fits(key) || !fits(text.text())) return {};
        out.string(key).string(text.text());
    }
    return out.take();
}

std::optional<Tag> save_bees(std::span<const std::byte> value) {
    Reader in(value);
    const auto count = in.length(max_entries, 4);
    if (!count) return {};
    auto result = Tag::list(TagType::end);
    for (std::size_t i = 0; i < *count; ++i) {
        auto actor = nbt::read_network(in, {.reject_duplicate_keys = true});
        const auto elapsed = in.varint();
        const auto minimum = in.varint();
        if (!actor || actor->type() != TagType::compound || !elapsed || !minimum) return {};
        auto entry = Tag::compound();
        if (!actor->keys().empty()) entry.set("entity_data", std::move(*actor));
        entry.set("ticks_in_hive", Tag::int_(*elapsed));
        entry.set("min_ticks_in_hive", Tag::int_(*minimum));
        result.push(std::move(entry));
    }
    if (in.remaining()) return {};
    return result;
}

std::optional<Bytes> load_bees(const Tag& value) {
    if (value.type() != TagType::list || value.items().size() > max_entries ||
        (value.element() != TagType::compound && value.element() != TagType::end)) return {};
    Writer out;
    out.varint(static_cast<std::int32_t>(value.items().size()));
    const auto empty = Tag::compound();
    for (const auto& entry : value.items()) {
        const auto* elapsed = entry.find("ticks_in_hive");
        const auto* minimum = entry.find("min_ticks_in_hive");
        const auto* actor = entry.find("entity_data");
        // This compound is optional and carries no id requirement.
        if (!elapsed || elapsed->type() != TagType::int_ || !minimum || minimum->type() != TagType::int_ ||
            (actor && actor->type() != TagType::compound) || entry.keys().size() != (actor ? 3u : 2u)) return {};
        try {
            nbt::write_network(out, actor ? *actor : empty);
        } catch (const std::length_error&) {
            return {};
        }
        out.varint(static_cast<std::int32_t>(elapsed->integer())).varint(static_cast<std::int32_t>(minimum->integer()));
    }
    return out.take();
}
} // namespace circuit::protocol::detail
