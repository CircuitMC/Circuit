// SPDX-License-Identifier: AGPL-3.0-only
#include "block_predicate_components.hpp"
#include "item_argument.hpp"
#include "item_predicate.hpp"
#include "predicate_snbt.hpp"
#include "storage_order.hpp"
#include <algorithm>
#include <utility>

namespace circuit::server {
namespace {
using namespace protocol;
using nbt::Tag;
using nbt::TagType;

constexpr std::size_t max_entries = 1024;
constexpr nbt::Limits limits{.max_depth = 16, .max_bytes = 32767, .reject_duplicate_keys = true};

bool only(const Tag& value, std::initializer_list<std::string_view> names) {
    return value.type() == TagType::compound && std::ranges::all_of(value.keys(), [&](std::string_view key) {
        return std::ranges::find(names, key) != names.end();
    });
}

std::string identifier(std::string_view name) {
    return (name.contains(':') ? "" : "minecraft:") + std::string(name);
}

bool string_field(Writer& w, std::string_view text) {
    const auto units = utf16_units(text);
    if (!units || *units > max_string_units) return false;
    w.string(text);
    return true;
}

bool properties(Writer& w, const Tag& state) {
    if (state.type() != TagType::compound || state.items().size() > max_entries) return false;
    const auto ordered = storage_order(state, false, false);
    w.varint(static_cast<std::int32_t>(ordered.items().size()));
    for (std::size_t i = 0; i < ordered.items().size(); ++i) {
        if (!string_field(w, ordered.keys()[i])) return false;
        const auto& value = ordered.items()[i];
        w.boolean(value.type() == TagType::string);
        if (value.type() == TagType::string) {
            if (!string_field(w, value.text())) return false;
        } else {
            if (!only(value, {"min", "max"})) return false;
            for (auto name : {"min", "max"}) {
                const auto* bound = value.find(name);
                w.boolean(bound);
                if (bound && (bound->type() != TagType::string || !string_field(w, bound->text()))) return false;
            }
        }
    }
    return true;
}

std::optional<std::int32_t> integer(const Tag& value, PredicateForm form) {
    if (value.type() != TagType::int_ &&
        (form == PredicateForm::saved ||
         (value.type() != TagType::byte_ && value.type() != TagType::short_ && value.type() != TagType::long_))) return {};
    if (!std::in_range<std::int32_t>(value.integer())) return {};
    return static_cast<std::int32_t>(value.integer());
}

std::optional<Tag> damage_match(const Tag& tag, PredicateForm form) {
    if (!only(tag, {"damage", "durability"})) return {};
    auto result = Tag::compound();
    for (auto name : {"damage", "durability"}) {
        const auto* field = tag.find(name);
        if (!field) continue;
        if (const auto n = integer(*field, form)) {
            result.set(name, Tag::int_(*n));
            continue;
        }
        if (!only(*field, {"min", "max"})) return {};
        auto bounds = Tag::compound();
        for (auto key : {"min", "max"}) {
            if (const auto* bound = field->find(key)) {
                const auto n = integer(*bound, form);
                if (!n) return {};
                bounds.set(key, Tag::int_(*n));
            }
        }
        if (bounds.items().empty()) {
            if (form == PredicateForm::saved) return {};
        } else {
            result.set(name, std::move(bounds));
        }
    }
    return result;
}

// Command literals accept both a compound and its SNBT spelling.
// The official save format stores the latter for NBT predicates.
std::optional<Tag> nbt_match(const Tag& value, bool modern, PredicateForm form) {
    if (value.type() == TagType::string) {
        if (value.text().size() > limits.max_bytes) return {};
        auto decoded = storage_literal(value.text(), modern);
        if (!decoded || decoded->type() != TagType::compound) return {};
        return decoded;
    }
    if (form == PredicateForm::command && value.type() == TagType::compound) return value;
    return {};
}

// The two matcher maps use distinct registries. Exact values follow
// their component codec, while partial values always use network NBT.
bool matchers(Writer& w, const Tag* fields, bool partial, PredicateForm form) {
    if (!fields) {
        w.varint(0);
        return true;
    }
    if (fields->type() != TagType::compound || fields->items().size() > 2) return false;
    w.varint(static_cast<std::int32_t>(fields->items().size()));
    bool damage = false, custom = false;
    for (std::size_t i = 0; i < fields->items().size(); ++i) {
        const auto key = identifier(fields->keys()[i]);
        const auto& value = fields->items()[i];
        if (key == "minecraft:damage" && !damage) {
            damage = true;
            if (partial) {
                const auto tag = damage_match(value, form);
                if (!tag) return false;
                nbt::write_network(w.varint(0), *tag);
            } else {
                const auto n = integer(value, form);
                if (!n || *n < 0) return false;
                w.varint(3).varint(*n);
            }
        } else if (key == "minecraft:custom_data" && !custom) {
            custom = true;
            if (partial) {
                const auto tag = nbt_match(value, true, form);
                if (!tag) return false;
                auto literal = predicate_snbt(*tag, true);
                if (!literal) return false;
                nbt::write_network(w.varint(4), Tag::string(std::move(*literal)));
            } else {
                if (!predicate_snbt(value, true)) return false;
                nbt::write_network(w.varint(0), value);
            }
        } else return false;
    }
    return true;
}

struct Encoder {
    const ContentTables& tables;
    const ComponentContext& context;
    PredicateForm form;
    ItemFilter* filter;
    Writer out{};

    bool blocks(const Tag& value) {
        if (value.type() == TagType::string && value.text().starts_with('#')) {
            const auto name = identifier(std::string_view(value.text()).substr(1));
            if (!valid_identifier(name) || name.starts_with(':')) return false;
            if (form == PredicateForm::command && (!context.has_block_tag || !context.has_block_tag(name))) return false;
            if (filter) filter->block_tags.push_back(name);
            out.varint(0).string(name);
            return true;
        }
        const auto ids = value.type() == TagType::list ? std::span{value.items()} : std::span{&value, 1};
        if (ids.size() > max_entries || (ids.empty() && value.element() != TagType::end)) return false;
        out.varint(static_cast<std::int32_t>(ids.size()) + 1);
        for (const auto& id : ids) {
            if (id.type() != TagType::string) return false;
            const auto block = tables.block_id(identifier(id.text()));
            if (!block) return false;
            out.varint(*block);
        }
        return true;
    }

    bool clause(const Tag& item) {
        const bool modern = tables.protocol() == 772;
        if (item.type() != TagType::compound) return false;
        if (form == PredicateForm::saved &&
            !(modern ? only(item, {"blocks", "state", "nbt", "components", "predicates"})
                     : only(item, {"blocks", "state", "nbt"}))) return false;
        const auto* set = item.find("blocks");
        out.boolean(set);
        if (set && !blocks(*set)) return false;
        const auto* state = item.find("state");
        out.boolean(state);
        if (state && !properties(out, *state)) return false;
        const auto* match = item.find("nbt");
        out.boolean(match);
        if (match) {
            const auto tag = nbt_match(*match, modern, form);
            if (!tag || !predicate_snbt(*tag, modern)) return false;
            nbt::write_network(out, *tag);
        }
        return !modern || (matchers(out, item.find("components"), false, form) &&
                            matchers(out, item.find("predicates"), true, form));
    }

    bool encode(const Tag& value) {
        const bool legacy = tables.protocol() == 769;
        const Tag* list = nullptr;
        bool tooltip = true;
        if (legacy) {
            if (value.type() != TagType::compound) return false;
            const auto* wrapper = value.find("predicates");
            // Only the wrapped 769 form carries the tooltip bit. A direct
            // predicate ignores unrelated fields, including an empty wrapper.
            if (wrapper && wrapper->type() == TagType::list && !wrapper->items().empty()) {
                if (form == PredicateForm::saved && !only(value, {"predicates", "show_in_tooltip"})) return false;
                list = wrapper;
                if (const auto* flag = value.find("show_in_tooltip")) {
                    if (flag->type() != TagType::byte_ ||
                        (form == PredicateForm::saved && flag->integer() != 0 && flag->integer() != 1)) return false;
                    tooltip = flag->integer() != 0;
                }
            } else if (form == PredicateForm::saved && (wrapper || value.find("show_in_tooltip"))) return false;
        } else if (value.type() == TagType::list) {
            list = &value;
        }
        const auto items = list ? std::span{list->items()} : std::span{&value, 1};
        if (items.empty() || items.size() > max_entries) return false;
        out.varint(static_cast<std::int32_t>(items.size()));
        for (const auto& entry : items)
            if (!clause(entry) || out.bytes().size() > limits.max_bytes) return false;
        if (legacy) out.boolean(tooltip);
        return out.bytes().size() <= limits.max_bytes;
    }
};

std::optional<Tag> read_blocks(Reader& reader, const ContentTables& tables) {
    const auto count = reader.varint();
    if (!count || *count < 0 || *count > static_cast<std::int32_t>(max_entries) + 1) return {};
    if (!*count) {
        auto tag = reader.identifier();
        if (!tag) return {};
        return Tag::string("#" + *tag);
    }
    auto set = Tag::list(TagType::end);
    for (std::int32_t i = 1; i < *count; ++i) {
        const auto id = reader.varint();
        if (!id) return {};
        const auto name = tables.block_name(*id);
        if (!name) return {};
        auto block = Tag::string(std::string(*name));
        if (*count == 2) return block;
        set.push(std::move(block));
    }
    return set;
}

std::optional<Tag> read_properties(Reader& reader) {
    const auto count = reader.length(max_entries, 3);
    if (!count) return {};
    auto state = Tag::compound();
    for (std::size_t i = 0; i < *count; ++i) {
        auto name = reader.string();
        const auto exact = reader.boolean();
        if (!name || !exact || state.find(*name)) return {};
        if (*exact) {
            auto value = reader.string();
            if (!value) return {};
            state.set(std::move(*name), Tag::string(std::move(*value)));
        } else {
            auto range = Tag::compound();
            for (auto bound : {"min", "max"}) {
                const auto present = reader.boolean();
                if (!present) return {};
                if (*present) {
                    auto text = reader.string();
                    if (!text) return {};
                    range.set(bound, Tag::string(std::move(*text)));
                }
            }
            state.set(std::move(*name), std::move(range));
        }
    }
    return state;
}

bool read_matchers(Reader& reader, Tag& item, bool partial) {
    const auto count = reader.length(2, 2);
    if (!count) return false;
    auto map = Tag::compound();
    for (std::size_t i = 0; i < *count; ++i) {
        const auto id = reader.varint();
        if (!id) return false;
        const bool damage = *id == (partial ? 0 : 3);
        if (!damage && *id != (partial ? 4 : 0)) return false;
        const auto* key = damage ? "minecraft:damage" : "minecraft:custom_data";
        if (map.find(key)) return false;
        if (damage && !partial) {
            const auto value = reader.varint();
            if (!value || *value < 0) return false;
            map.set(key, Tag::int_(*value));
        } else {
            auto tag = nbt::read_network(reader, limits);
            if (!tag) return false;
            map.set(key, std::move(*tag));
        }
    }
    if (*count) item.set(partial ? "predicates" : "components", std::move(map));
    return true;
}

std::optional<Tag> read_clause(Reader& reader, const ContentTables& tables) {
    const bool modern = tables.protocol() == 772;
    auto clause = Tag::compound();
    for (std::string_view key : {"blocks", "state", "nbt"}) {
        const auto present = reader.boolean();
        if (!present) return {};
        if (!*present) continue;
        std::optional<Tag> value;
        if (key == "blocks") value = read_blocks(reader, tables);
        else if (key == "state") value = read_properties(reader);
        else {
            const auto tag = nbt::read_network(reader, limits);
            if (!tag) return {};
            auto literal = predicate_snbt(*tag, modern);
            if (!literal) return {};
            value = Tag::string(std::move(*literal));
        }
        if (!value) return {};
        clause.set(std::string(key), std::move(*value));
    }
    if (modern && (!read_matchers(reader, clause, false) || !read_matchers(reader, clause, true))) return {};
    return clause;
}

std::optional<Tag> decode(Reader& reader, const ContentTables& tables) {
    const bool legacy = tables.protocol() == 769;
    const auto count = reader.length(max_entries, legacy ? 3 : 5);
    if (!count || !*count) return {};
    auto list = Tag::list(TagType::compound);
    for (std::size_t i = 0; i < *count; ++i) {
        auto item = read_clause(reader, tables);
        if (!item) return {};
        if (*count == 1 && !legacy) return item;
        list.push(std::move(*item));
    }
    if (!legacy) return list;
    const auto tooltip = reader.boolean();
    if (!tooltip) return {};
    auto result = Tag::compound();
    result.set("predicates", std::move(list));
    if (!*tooltip) result.set("show_in_tooltip", Tag::boolean(false));
    return result;
}
} // namespace

bool valid_damage_match(const Tag& value, PredicateForm form) {
    return damage_match(value, form).has_value();
}

std::optional<Bytes> block_predicate_from_tag(const ComponentCodec& codec, std::uint16_t type, const Tag& value,
                                              const ComponentContext& ctx, PredicateForm form, ItemFilter* filter) {
    if (!block_predicate_key(codec.type_name(type))) return {};
    Encoder encoder{*ContentTables::for_protocol(codec.protocol()), ctx, form, filter};
    if (!encoder.encode(value)) return {};
    auto checked = codec.canonical_value(type, encoder.out.bytes(), ctx);
    if (!checked) return {};
    return std::move(*checked);
}

std::optional<Tag> block_predicate_to_tag(const ComponentCodec& codec, std::uint16_t type,
                                          std::span<const std::byte> bytes, const ComponentContext& ctx) {
    if (!block_predicate_key(codec.type_name(type)) || bytes.size() > limits.max_bytes) return {};
    Reader reader(bytes);
    auto value = decode(reader, *ContentTables::for_protocol(codec.protocol()));
    if (!value || reader.remaining()) return {};
    const auto encoded = block_predicate_from_tag(codec, type, *value, ctx, PredicateForm::saved);
    if (!encoded || !std::ranges::equal(*encoded, bytes)) return {};
    return value;
}

} // namespace circuit::server
