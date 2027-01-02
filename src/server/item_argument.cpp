// SPDX-License-Identifier: AGPL-3.0-only
#include "item_argument.hpp"
#include "item_defaults.hpp"
#include "text_admission.hpp"
#include "item_modify.hpp"
#include "snbt.hpp"
#include <circuit/protocol/nbt_list.hpp>
#include "item_predicate.hpp"
#include "item_metadata.hpp"
#include "consumption_actions.hpp"
#include "item_text.hpp"
#include "component_fault.hpp"
#include <circuit/data/packs.hpp>
#include "nested_argument.hpp"
#include "instrument_argument.hpp"
#include "potion_components.hpp"
#include "predicate_snbt.hpp"
#include "stew_components.hpp"
#include "block_predicate_components.hpp"
#include "arrow_effects.hpp"
#include "splash_effects.hpp"
#include "storage_order.hpp"
#include "wire.hpp"
#include <circuit/gameplay/equipment.hpp>
#include <circuit/gameplay/food.hpp>
#include <circuit/contracts/text.hpp>
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <utility>

namespace circuit::server {
namespace {
using namespace protocol;
using nbt::Tag;
using nbt::TagType;
using contracts::ComponentPatch;
namespace items = gameplay::items;

std::string qualified(std::string_view name) {
    return (name.contains(':') ? "" : "minecraft:") + std::string(name);
}

// Legacy custom_data codecs turn homogeneous numeric lists into primitive
// arrays. Modern commands keep plain lists unless the array type is explicit.
template<class T>
Tag packed_list(const Tag& list, Tag (*make)(std::vector<T>)) {
    std::vector<T> values;
    values.reserve(list.items().size());
    for (const auto& item : list.items()) values.push_back(static_cast<T>(item.integer()));
    return make(std::move(values));
}

// Unrecognized numeric forms must not become strings.
class Input {
public:
    explicit Input(std::string_view line) : text(line) {}
    std::size_t pos{};
    bool modern{};
    bool nested_items{};
    bool fractional{};
    void space() {
        while (pos < text.size() && text[pos] == ' ') ++pos;
    }
    bool take(char c) {
        if (pos == text.size() || text[pos] != c) return false;
        ++pos;
        return true;
    }
    std::string_view resource() {
        return word("abcdefghijklmnopqrstuvwxyz0123456789._:/-");
    }
    std::optional<Tag> value(bool custom, int depth = 0, bool styled = false) {
        if (depth > 16 || !left) return {};
        --left;
        space();
        if (take('{')) {
            Tag out = Tag::compound();
            space();
            if (take('}')) return out;
            do {
                space();
                auto key = string();
                // Raw tags and property maps accept repeated keys. Keep the
                // last value, after each input has consumed its parse budget.
                if (!key || key->empty() || (!custom && out.find(*key))) return {};
                space();
                if (!take(':')) return {};
                auto name = std::string_view(*key);
                if (name.starts_with("minecraft:")) name.remove_prefix(10);
                const bool entity = nested_items && (item_metadata::entity_data(name) || name == "bees");
                const bool child_data = nested_items &&
                    (*key == "nbt" || name == "custom_data" || name == "block_state" ||
                     name == "food" || name == "intangible_projectile" || item_metadata::has_actions(name) ||
                     item_metadata::firework(name) || entity);
                const bool child_text = modern && nested_items && item_metadata::text(name);
                auto item = value(custom || child_data, depth + 1, styled || child_text || entity);
                if (!item) return {};
                out.set(std::move(*key), std::move(*item));
                space();
            } while (take(','));
            if (take('}')) return out;
            return {};
        }
        if (take('[')) {
            if (custom && text.size() - pos >= 2 && text[pos + 1] == ';') {
                const char kind = text[pos];
                pos += 2;
                if (kind == 'B') return array<std::int8_t>(TagType::byte_, Tag::byte_array, depth);
                if (kind == 'I') return array<std::int32_t>(TagType::int_, Tag::int_array, depth);
                if (kind == 'L') return array<std::int64_t>(TagType::long_, Tag::long_array, depth);
                return {};
            }
            Tag out = Tag::list(TagType::end);
            std::vector<Tag> elements;
            space();
            if (take(']')) return out;
            do {
                space();
                auto item = value(custom, depth + 1, styled);
                if (!item) return {};
                if (styled && modern) elements.push_back(std::move(*item));
                else {
                    if (!out.items().empty() && out.element() != item->type()) return {};
                    out.push(std::move(*item));
                }
                space();
            } while (take(','));
            if (!take(']')) return {};
            if (styled && modern) return storage_list(std::move(elements));
            if (!modern && custom) {
                if (out.element() == TagType::byte_) return packed_list(out, Tag::byte_array);
                if (out.element() == TagType::int_) return packed_list(out, Tag::int_array);
                if (out.element() == TagType::long_) return packed_list(out, Tag::long_array);
            }
            return out;
        }
        const bool quoted = pos < text.size() && (text[pos] == '"' || text[pos] == '\'');
        auto token = string();
        if (!token) return {};
        if (quoted) return Tag::string(std::move(*token));
        if (*token == "true" || *token == "false") return Tag::boolean(*token == "true");
        if (!std::string_view("0123456789+-.").contains(token->front()))
            return Tag::string(std::move(*token));
        std::string_view digits(*token);
        const char suffix = digits.back();
        if (digits.starts_with('+')) {
            digits.remove_prefix(1);
            if (digits.starts_with('-')) return {};
        }
        if (custom || fractional) {
            if (suffix == 'f' || suffix == 'F') return real<float>(digits.substr(0, digits.size() - 1), Tag::float_);
            if (suffix == 'd' || suffix == 'D') return real<double>(digits.substr(0, digits.size() - 1), Tag::double_);
            if (digits.contains('.')) return real<double>(digits, Tag::double_);
        }
        const bool typed = std::string_view("bBsSlL").contains(suffix);
        if (typed) digits.remove_suffix(1);
        std::int64_t whole{};
        const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), whole);
        if (error != std::errc{} || end != digits.data() + digits.size()) return {};
        if (!typed && std::in_range<std::int32_t>(whole)) return Tag::int_(static_cast<std::int32_t>(whole));
        if ((suffix == 'b' || suffix == 'B') && std::in_range<std::int8_t>(whole))
            return Tag::byte(static_cast<std::int8_t>(whole));
        if ((suffix == 's' || suffix == 'S') && std::in_range<std::int16_t>(whole))
            return Tag::short_(static_cast<std::int16_t>(whole));
        if (suffix == 'l' || suffix == 'L') return Tag::long_(whole);
        return {};
    }

private:
    std::string_view text;
    std::size_t left{1024};
    template<class T>
    static std::optional<Tag> real(std::string_view digits, Tag (*make)(T)) {
        T value;
        const auto [last, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), value);
        if (ec != std::errc{} || last != digits.data() + digits.size() || !std::isfinite(value)) return {};
        return make(value);
    }
    template<class T>
    std::optional<Tag> array(TagType type, Tag (*make)(std::vector<T>), int depth) {
        std::vector<T> values;
        space();
        if (!take(']')) {
            do {
                const auto item = value(true, depth + 1);
                if (!item || item->type() != type) return {};
                values.push_back(static_cast<T>(item->integer()));
                space();
            } while (take(','));
            if (!take(']')) return {};
        }
        return make(std::move(values));
    }
    std::string_view word(std::string_view chars) {
        const auto start = pos;
        while (pos < text.size() && chars.contains(text[pos])) ++pos;
        return text.substr(start, pos - start);
    }
    std::optional<std::string> string() {
        if (pos == text.size()) return {};
        const auto quote = text[pos];
        if (quote != '\'' && quote != '"') {
            const auto token = word("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._+-");
            if (token.empty()) return {};
            return std::string(token);
        }
        ++pos;
        std::string out;
        while (pos < text.size()) {
            if (take(quote)) return out;
            if (take('\\') && (pos == text.size() || (text[pos] != quote && text[pos] != '\\'))) return {};
            if (static_cast<unsigned char>(text[pos]) < 32) return {};
            out.push_back(text[pos++]);
        }
        return {};
    }
};

bool fields(const Tag& value, std::initializer_list<std::string_view> accepted) {
    if (value.type() != TagType::compound) return false;
    for (const auto& key : value.keys())
        if (std::find(accepted.begin(), accepted.end(), key) == accepted.end()) return false;
    return true;
}

std::optional<Tag> enchantments(const Tag& value, bool legacy) {
    if (value.type() != TagType::compound) return {};
    const bool wrapped = legacy && value.find("levels");
    if (wrapped && !fields(value, {"levels", "show_in_tooltip"})) return {};
    const auto& entries = wrapped ? *value.find("levels") : value;
    if (entries.type() != TagType::compound) return {};
    Tag levels = Tag::compound();
    for (std::size_t i = 0; i < entries.keys().size(); ++i) {
        auto name = qualified(entries.keys()[i]);
        if (levels.find(name)) return {};
        levels.set(std::move(name), entries.items()[i]);
    }
    if (!legacy) return levels;
    auto result = Tag::compound();
    result.set("levels", std::move(levels));
    if (wrapped)
        if (const auto* flag = value.find("show_in_tooltip")) result.set("show_in_tooltip", *flag);
    return result;
}

bool projectile(std::uint16_t item) {
    return item == items::arrow || item == items::tipped_arrow || item == items::spectral_arrow;
}

bool patterned(std::uint16_t item) {
    const auto* info = items::info(item);
    return item == items::shield || (info && info->name.ends_with("_banner"));
}

bool decorative(std::string_view key) {
    return key == "dyed_color" || key == "trim" || key == "banner_patterns" || key == "base_color";
}

// The farm animal components of the stone stack in components/java-1.21.8.tsv.
bool farm_variant(std::string_view key) {
    return key == "pig/variant" || key == "cow/variant" || key == "chicken/variant";
}

// Commands may use shorthand where the save format has a single spelling.
std::optional<Tag> decoration(std::string_view key, const Tag& value, bool legacy) {
    if (key == "dyed_color") {
        if (legacy) {
            if (value.type() == TagType::compound) return value;
            if (value.type() != TagType::int_) return {};
            auto tag = Tag::compound();
            tag.set("rgb", value);
            return tag;
        }
        if (value.type() == TagType::int_) return value;
        if (value.type() != TagType::list || value.items().size() != 3 ||
            (value.element() != TagType::float_ && value.element() != TagType::double_)) return {};
        std::uint32_t color = 255;
        for (const auto& field : value.items()) {
            const auto channel = static_cast<float>(field.real());
            if (!std::isfinite(channel) || channel < 0 || channel > 1) return {};
            color = (color << 8) | static_cast<std::uint32_t>(channel * 255);
        }
        return Tag::int_(std::bit_cast<std::int32_t>(color));
    }
    if (key == "trim" && !legacy && value.find("show_in_tooltip")) {
        if (!fields(value, {"material", "pattern", "show_in_tooltip"})) return {};
        const auto* material = value.find("material");
        const auto* pattern = value.find("pattern");
        if (!material || !pattern) return {};
        auto tag = Tag::compound();
        tag.set("material", *material);
        tag.set("pattern", *pattern);
        return tag;
    }
    return value;
}

std::optional<Bytes> encode(const ComponentCodec& codec, const ComponentContext& context,
                            std::uint16_t type, const Tag& value, ItemFilter* filter = nullptr) {
    const auto key = codec.type_name(type);
    if (item_metadata::accepts(key)) return item_metadata::encode(codec, type, value, context);
    if (farm_variant(key)) {
        if (auto bytes = codec.from_save(type, value, context)) return std::move(*bytes);
        return {};
    }
    if (block_predicate_key(key))
        return block_predicate_from_tag(codec, type, value, context, PredicateForm::command, filter);
    if (instrument_argument::accepts(key)) {
        const auto normalized = instrument_argument::normalize(key, value);
        if (!normalized) return {};
        if (auto bytes = codec.from_save(type, *normalized, context)) return std::move(*bytes);
        return {};
    }
    if (decorative(key)) {
        const auto normalized = decoration(key, value, codec.protocol() == 769);
        if (!normalized) return {};
        if (auto bytes = codec.from_save(type, *normalized, context)) return std::move(*bytes);
        return {};
    }
    if (key == "potion_contents" || key == "suspicious_stew_effects") {
        const auto raw = key == "potion_contents" ? potion_from_tag(value, PotionForm::command)
                                                   : stew_from_tag(value, StewForm::command);
        if (!raw) return {};
        if (auto bytes = codec.canonical_value(type, *raw, context)) return std::move(*bytes);
        return {};
    }
    if (key == "attribute_modifiers") {
        if (auto bytes = codec.from_save(type, value, context)) return std::move(*bytes);
        return {};
    }
    if (key == "intangible_projectile" && value.type() == TagType::compound) {
        // Commands accept extra fields but save the unit as an empty compound.
        if (auto bytes = codec.from_save(type, Tag::compound(), context)) return std::move(*bytes);
        return {};
    }
    if (value.type() != TagType::compound && (key == "intangible_projectile" || key == "equippable" || key == "enchantments" || key == "custom_data" || key == "unbreakable")) return {};
    if (key == "equippable") {
        // Observed on both releases: the command ignores "model". The old
        // command also ignores the interaction and shearing options. Saved
        // components still require a lossless round trip.
        auto fields = Tag::compound();
        for (std::size_t i = 0; i < value.keys().size(); ++i) {
            const auto& field = value.keys()[i];
            if (field == "model" || (codec.protocol() == 769 &&
                (field == "equip_on_interact" || field == "can_be_sheared" || field == "shearing_sound"))) continue;
            fields.set(field, value.items()[i]);
        }
        if (auto bytes = codec.from_save(type, fields, context)) return std::move(*bytes);
        return {};
    }
    if (key == "enchantments" || key == "stored_enchantments") {
        if (const auto levels = enchantments(value, codec.protocol() == 769))
            if (auto bytes = codec.from_save(type, *levels, context)) return std::move(*bytes);
    } else if (key == "unbreakable") {
        // Any other fields are read over.
        auto known = Tag::compound();
        if (const auto* flag = codec.protocol() == 769 ? value.find("show_in_tooltip") : nullptr) known.set("show_in_tooltip", *flag);
        if (auto bytes = codec.from_save(type, known, context)) return std::move(*bytes);
    } else {
        // Values kept as plain NBT have the same fields as those from a client.
        if ((key == "lock" || key == "debug_stick_state" || key == "map_decorations" || key == "container_loot") &&
            !admission_context(codec, context).admit(key, value)) return {};
        if (auto bytes = codec.from_save(type, value, context)) return std::move(*bytes);
    }
    return {};
}

// In both inventory projections swappable precedes the other fields
// sharing its Java string-map bucket. The relative order of asset_id and
// slot differs by release, as does the size of the initial map.
Tag equipment_fields(const Tag& saved, bool legacy) {
    auto ordered = Tag::compound();
    for (const auto* name : {"swappable", legacy ? "slot" : "asset_id", legacy ? "asset_id" : "slot"})
        if (const auto* field = saved.find(name)) ordered.set(name, *field);
    for (std::size_t i = 0; i < saved.keys().size(); ++i)
        if (!ordered.find(saved.keys()[i])) ordered.set(saved.keys()[i], saved.items()[i]);
    return storage_order(ordered, legacy);
}

// A compiled filter owns its values. The caller's input and the registry
// callbacks may disappear immediately after a data pack reload.
struct ComponentTest {
    enum Kind { presence, exact, levels, damage, count, part } kind{};
    std::uint16_t type{};
    bool negated{};
    int amount{}, most{};
    Bytes value;
    std::size_t part_index{};
    std::vector<std::pair<std::uint32_t, std::int32_t>> enchantments;
};

// Components whose values need no form of their own here: they are read like
// any other literal and checked by the codec.
bool general(std::string_view key) {
    return !anvil::nested::layout(key) &&
        !decorative(key) && !instrument_argument::accepts(key) && !block_predicate_key(key) &&
        (!item_metadata::accepts(key) || key == "written_book_content" || key == "writable_book_content" || key == "lodestone_tracker");
}

// A number as the whole number that the servers take from it.
std::optional<std::int32_t> whole_number(const Tag& value) {
    std::int64_t n{};
    switch (value.type()) {
    case TagType::byte_: case TagType::short_: case TagType::int_: case TagType::long_: n = value.integer(); break;
    case TagType::float_: case TagType::double_:
        if (std::isnan(value.real())) return 0;
        n = static_cast<std::int64_t>(std::clamp(std::floor(value.real()), -2147483648., 2147483647.));
        break;
    default: return {};
    }
    // Longer numbers keep their low half.
    return static_cast<std::int32_t>(n);
}

// Homogeneous lists of whole numbers become arrays in the older release.
Tag packed_lists(const Tag& value) {
    if (value.type() == TagType::compound) {
        auto out = Tag::compound();
        for (std::size_t i = 0; i < value.keys().size(); ++i) out.set(value.keys()[i], packed_lists(value.items()[i]));
        return out;
    }
    if (value.type() != TagType::list) return value;
    if (value.element() == TagType::byte_) return packed_list(value, Tag::byte_array);
    if (value.element() == TagType::int_) return packed_list(value, Tag::int_array);
    if (value.element() == TagType::long_) return packed_list(value, Tag::long_array);
    std::vector<Tag> items;
    for (const auto& item : value.items()) items.push_back(packed_lists(item));
    return nbt::list_elements(std::move(items));
}

// Commands also take the text of a compound.
std::optional<Tag> custom_fields(Tag value, bool modern) {
    if (value.type() == TagType::compound) return value;
    if (value.type() != TagType::string) return {};
    auto parsed = storage_literal(value.text(), modern);
    return parsed && parsed->type() == TagType::compound ? std::move(parsed) : std::nullopt;
}

bool has_component_test(std::string_view key) {
    constexpr std::string_view all[]{"damage", "enchantments", "stored_enchantments", "potion_contents", "custom_data", "container", "bundle_contents",
        "firework_explosion", "fireworks", "writable_book_content", "written_book_content", "attribute_modifiers", "trim", "jukebox_playable"};
    return std::ranges::contains(all, key);
}

// Compiled functions can outlive the data pack stack used to parse them.
// Record every named holder so bind() can reject a changed registry.
bool remember_holders(ItemFilter& filter, const ComponentCodec& codec, const ComponentContext& context,
                      std::uint16_t type, const Bytes& bytes) {
    const auto value = codec.to_save(type, bytes, context);
    if (!value) return false;
    const auto remember = [&](std::string_view registry, const Tag* name) {
        // A definition written in its place names nothing that could change.
        if (name && name->type() == TagType::compound) return true;
        if (!name || name->type() != TagType::string || !context.id_of) return false;
        const auto id = context.id_of(registry, name->text());
        if (!id) return false;
        filter.registry.push_back({registry, name->text(), *id});
        return true;
    };
    if (codec.type_name(type) == "jukebox_playable")
        return remember("jukebox_song", codec.protocol() == 769 ? value->find("song") : &*value);
    if (codec.type_name(type) == "instrument")
        return value->type() == TagType::compound || remember("instrument", &*value);
    if (codec.type_name(type) == "trim")
        return remember("trim_material", value->find("material")) && remember("trim_pattern", value->find("pattern"));
    for (const auto& layer : value->items())
        if (!remember("banner_pattern", layer.find("pattern"))) return false;
    return true;
}

bool check_test(const ComponentTest& test, const ComponentCodec& codec, const ComponentContext& context, const contracts::ItemStack& stack) {
    const auto& patch = stack.components;
    if (std::ranges::binary_search(patch.removed(), test.type)) return false;
    const auto key = codec.type_name(test.type);
    if (key == "damage") {
        const auto raw = items::raw_damage(stack);
        return raw && (test.kind == ComponentTest::presence || *raw == test.amount);
    }
    const auto parts = patch.added();
    const auto part = std::ranges::find(parts, test.type, &ComponentPatch::Added::type);
    if (part == parts.end() && item_metadata::accepts(key)) {
        if (test.kind == ComponentTest::presence)
            return item_metadata::has_default(stack.item, key, codec.protocol()) || item_defaults::present(stack.item, key, codec.protocol());
        auto value = item_metadata::default_value(stack.item, key, codec.protocol());
        if (!value) value = item_defaults::value(stack.item, key, codec, context);
        return value && test.kind == ComponentTest::exact &&
               (item_metadata::has_actions(key) ? item_consumption::matches(codec, test.type, *value, test.value)
                                                : test.value == *value);
    }
    // A modern horn's late-bound default passes a presence test but
    // is distinct from an explicit holder for the same named instrument.
    if (part == parts.end() && instrument_argument::has_default(stack.item, key, codec.protocol()))
        return test.kind == ComponentTest::presence ||
            (test.kind == ComponentTest::exact && key == "use_cooldown" && instrument_argument::matches_cooldown(stack.item, test.value));
    if (part == parts.end() && nested_argument::has_default(stack.item, key))
        return test.kind == ComponentTest::presence || (test.kind == ComponentTest::exact &&
            nested_argument::matches_default(stack.item, key, test.value, codec.protocol()));
    if (part == parts.end() && key == "banner_patterns" && patterned(stack.item))
        return test.kind == ComponentTest::presence ||
            (test.kind == ComponentTest::exact && test.value.size() == 1 && test.value.front() == std::byte{});
    if (test.kind == ComponentTest::presence)
        return part != parts.end() || item_defaults::present(stack.item, key, codec.protocol());
    if (test.kind == ComponentTest::levels) {
        // Registry maps are unordered. In 769 visibility is part of equality.
        if (codec.protocol() == 769) {
            const bool visible = part == parts.end() || (!part->value.empty() && part->value.back() != std::byte{});
            if (visible != (test.value.back() != std::byte{})) return false;
        }
        auto actual = codec.enchantments_of(patch, false);
        std::ranges::sort(actual);
        return actual == test.enchantments;
    }
    if (part == parts.end()) return item_defaults::value(stack.item, key, codec, context) == test.value;
    return item_metadata::has_actions(key) ? item_consumption::matches(codec, test.type, part->value, test.value)
                                           : part->value == test.value;
}
} // namespace

const Tag& storage_element(const Tag& item) {
    return nbt::list_element(item);
}

Tag storage_list(std::vector<Tag> elements) {
    return nbt::list_elements(std::move(elements));
}

std::optional<Tag> storage_literal(std::string_view input, bool modern) {
    auto value = snbt::read(input, 0, modern);
    if (!value || input.find_first_not_of(" \n\t\r", value->end) != input.npos) return {};
    return std::move(value->tag);
}

std::expected<ItemPredicate, ItemPredicateError> parse_item_filter(
    std::string_view text, const ContentTables& tables, const ComponentContext* context, std::size_t& consumed) {
    const auto* codec = ComponentCodec::for_protocol(tables.protocol());
    const auto start = text.find_first_of("[ ");
    const auto bad = [&](std::size_t offset) {
        return std::unexpected(ItemPredicateError{"command.unknown.argument", offset});
    };
    const auto refuse = [&](std::string key, std::vector<CommandArgument> arguments, std::size_t cursor) {
        return std::unexpected(ItemPredicateError{{}, cursor, {}, {std::move(key), std::move(arguments), cursor}});
    };
    if (!codec || text.size() > 32767 || !contracts::utf16_length(text)) return bad(0);
    // The older release does not show where the sign is missing.
    const auto unassigned = [&](std::size_t cursor) {
        ItemPredicateError error{{}, cursor, {}, {"argument.literal.incorrect", {"="}, cursor}};
        if (codec->protocol() == 769) error.failure.cursor.reset();
        return std::unexpected(std::move(error));
    };
    consumed = text.substr(0, start).size();
    auto result = parse_item_predicate(text.substr(0, start), tables);
    if (!result || start == text.npos || text[start] != '[') return result;
    Input input(text);
    input.pos = start + 1;
    auto filter = std::make_shared<ItemFilter>();
    const ComponentContext empty;
    nested_argument::Components nested{tables, *codec, context ? *context : empty, filter.get()};
    // All groups must hold, and of each group one test.
    std::vector<std::vector<ComponentTest>> tests;
    std::size_t total{};
    constexpr std::size_t limit = 64;
    input.space();
    const bool empty_list = input.take(']');
    if (!empty_list) {
        bool group = true;
        do {
            if (++total > limit) return bad(input.pos);
            if (group) tests.emplace_back();
            input.space();
            const auto at = input.pos;
            ComponentTest test;
            test.negated = input.take('!');
            input.space();
            const auto named = input.pos;
            auto key = input.resource();
            if (key.empty()) return refuse("argument.id.invalid", {}, named);
            const auto full = qualified(key);
            if (key.starts_with("minecraft:")) key.remove_prefix(10);
            const auto named_to = input.pos;
            const bool tested = has_component_test(key);
            if (key != "count" && !tested && (!codec->type_id(key) || key == "creative_slot_lock" || key == "map_post_processing"))
                return refuse("arguments.item.component.unknown", {full}, named_to);
            input.space();
            const bool equal = input.take('=');
            const bool partial = !equal && input.take('~');
            if (!equal && input.pos < text.size() && ((partial && key != "count" && !tested) || (!partial && !std::string_view("],|").contains(text[input.pos]))))
                return unassigned(named_to);
            if (!equal && !partial && input.pos == text.size()) return unassigned(named_to);
            input.space();
            const auto begin = input.pos;
            // The value again, as far as it can be read, for the reason.
            const auto refused = [&] {
                const auto read = snbt::read(text, begin, codec->protocol() == 772);
                if (!read) return std::unexpected(ItemPredicateError{{}, begin, {}, read.error()});
                const ComponentContext none;
                const auto& names = context ? *context : none;
                return std::unexpected(ItemPredicateError{{}, read->end, {}, component_fault(key, read->tag, *codec, names, read->end)});
            };
            const auto next = [&] {
                tests.back().push_back(std::move(test));
                input.space();
                if (input.take('|')) return !(group = false);
                return (group = input.take(','));
            };
            if (key == "count") {
                if (!equal && !partial) return bad(at);
                input.space();
                test.kind = ComponentTest::count;
                const auto value = snbt::read(text, input.pos, codec->protocol() == 772);
                if (!value) return std::unexpected(ItemPredicateError{{}, input.pos, {}, value.error()});
                if (const auto n = whole_number(value->tag)) test.amount = test.most = *n;
                else {
                    const auto *low = value->tag.find("min"), *high = value->tag.find("max");
                    if (value->tag.type() != TagType::compound || (low && !whole_number(*low)) || (high && !whole_number(*high)))
                        return std::unexpected(ItemPredicateError{{}, value->end, {},
                            component_fault(key, value->tag, *codec, context ? *context : empty, value->end)});
                    test.amount = low ? *whole_number(*low) : INT32_MIN;
                    test.most = high ? *whole_number(*high) : INT32_MAX;
                }
                input.pos = value->end;
                if (next()) continue;
                break;
            }
            const auto type = codec->type_id(key);
            const auto form = anvil::nested::layout(key);
            if (partial && type) {
                input.space();
                auto value = inline_json(text, input.pos, codec->protocol() == 772);
                // Data keeps its types in its own text form.
                if (const auto read = key == "custom_data" ? snbt::read(text, input.pos, codec->protocol() == 772) : std::unexpected(CommandFailure{});
                    read && read->tag.type() == TagType::compound)
                    if (const auto data = predicate_snbt(codec->protocol() == 772 ? read->tag : packed_lists(read->tag), codec->protocol() == 772))
                        value = std::pair{'"' + json_escape(*data) + '"', read->end};
                if (!value) return refused();
                // Without the packs only a test that they cannot repair fails.
                if (context && context->part_test && !context->part_test(key, value->first, data::DataPacks{})) {
                    const auto read = snbt::read(text, begin, codec->protocol() == 772);
                    auto fault = read ? component_test_fault(key, read->tag, *codec, *context, read->end) : std::nullopt;
                    const bool tag = fault && std::get<std::string>(fault->arguments[1]).starts_with("Missing tag");
                    if (fault && !tag) return std::unexpected(ItemPredicateError{{}, value->second, {}, std::move(*fault)});
                    filter->faults.push_back(fault ? std::move(*fault) : CommandFailure{"arguments.item.predicate.malformed",
                        {full, "Invalid or unsupported value"}, value->second});
                }
                else if (key == "potion_contents" || key == "firework_explosion") {
                    const auto read = snbt::read(text, begin, codec->protocol() == 772);
                    auto fault = read && context ? component_test_fault(key, read->tag, *codec, *context, read->end) : std::nullopt;
                    if (fault && !std::get<std::string>(fault->arguments[1]).starts_with("Missing tag"))
                        return std::unexpected(ItemPredicateError{{}, value->second, {}, std::move(*fault)});
                }
                test.kind = ComponentTest::part;
                test.type = *type;
                test.part_index = filter->parts.size();
                filter->parts.emplace_back(std::string(key), std::move(value->first));
                input.pos = value->second;
                if (next()) continue;
                break;
            }
            if (!type || partial) return bad(at);
            test.type = *type;
            if (equal) {
                input.modern = codec->protocol() == 772;
                input.nested_items = form.has_value() || block_predicate_key(key);
                input.fractional = form.has_value() || instrument_argument::accepts(key) || item_metadata::accepts(key) ||
                                   key == "potion_contents" || key == "dyed_color";
                const bool entity = item_metadata::entity_data(key) || key == "bees";
                const bool custom = key == "custom_data" || key == "block_state" || key == "food" ||
                                    key == "intangible_projectile" || item_metadata::firework(key) || item_metadata::has_actions(key);
                std::optional<Tag> value;
                if (general(key)) {
                    if (auto read = snbt::read(text, begin, input.modern)) {
                        value = std::move(read->tag);
                        input.pos = read->end;
                    }
                } else value = input.value(custom || entity, 0, item_metadata::text(key) || entity);
                if (value && key == "custom_data") value = custom_fields(input.modern ? std::move(*value) : packed_lists(*value), input.modern);
                if (!value) return refused();
                if (key == "damage") {
                    const auto damage = whole_number(*value);
                    if (!damage || *damage < 0) return refused();
                    test.amount = *damage;
                    test.kind = ComponentTest::damage;
                } else {
                    auto encoded = form ? nested.encode(*form, *value) : encode(*codec, context ? *context : empty, *type, *value, filter.get());
                    if (!encoded) return refused();
                    test.kind = ComponentTest::exact;
                    test.value = std::move(*encoded);
                    if (key == "enchantments") {
                        if (!context || !context->name_of || test.value.empty()) return bad(at);
                        const auto one = ComponentPatch::make(codec->protocol(), {{*type, test.value}}, {}, {});
                        test.kind = ComponentTest::levels;
                        test.enchantments = codec->enchantments_of(one, false);
                        std::ranges::sort(test.enchantments);
                        for (const auto& [id, level] : test.enchantments) {
                            const auto name = context->name_of("enchantment", id);
                            if (!name) return bad(at);
                            filter->registry.push_back({"enchantment", std::string(*name), id});
                        }
                    } else if (key == "trim" || key == "banner_patterns" || key == "instrument" || key == "jukebox_playable") {
                        if (!remember_holders(*filter, *codec, context ? *context : empty, *type, test.value)) return bad(at);
                    }
                }
            }
            if (!next()) break;
        } while (true);
    }
    if (!empty_list && !input.take(']')) {
        ItemPredicateError error{{}, input.pos, {}, {"argument.literal.incorrect", {"|"}, input.pos}};
        if (codec->protocol() == 769) error.failure.cursor.reset();
        return std::unexpected(std::move(error));
    }
    if (input.pos < text.size() && text[input.pos] != ' ') return refuse("command.expected.separator", {}, input.pos);
    consumed = input.pos;
    if (!tests.empty()) {
        filter->accept = [codec, context = context ? *context : ComponentContext{}, tests = std::move(tests)](const contracts::ItemStack& stack, const std::vector<ItemFilter::Test>& parts) {
            if (!stack.components.empty() && stack.components.protocol() != codec->protocol()) return false;
            const auto holds = [&](const ComponentTest& test) {
                const bool yes = test.kind == ComponentTest::count ? stack.count >= test.amount && stack.count <= test.most
                    : test.kind == ComponentTest::part ? parts.at(test.part_index)(stack) : check_test(test, *codec, context, stack);
                return yes != test.negated;
            };
            return std::ranges::all_of(tests, [&](const auto& group) { return std::ranges::any_of(group, holds); });
        };
        result->filter = std::move(filter);
    }
    return result;
}

std::optional<Bytes> component_argument(std::uint16_t type, const Tag& value, const ContentTables& tables, const ComponentCodec& codec,
                                        const ComponentContext& context) {
    if (const auto form = anvil::nested::layout(codec.type_name(type)))
        return nested_argument::Components{tables, codec, context}.encode(*form, value);
    return encode(codec, context, type, value);
}

std::optional<Tag> item_components(const contracts::ItemStack& stack, const ContentTables& tables,
                                   const ComponentCodec& codec, const ComponentContext& context, ItemComponentUse use) {
    const auto* info = items::info(stack.item);
    const auto parts = items::split_damage(stack);
    if (!parts) return {};
    const auto& patch = parts->rest;
    if (!info || !tables.item_id(info->name) || tables.protocol() != codec.protocol() || stack.empty() ||
        stack.count > items::max_stack(stack) || stack.damage > items::max_damage(stack) ||
        (use == ItemComponentUse::command && items::max_stack(stack) > 1 && items::max_damage(stack) > 0) ||
        (!patch.empty() && patch.protocol() != codec.protocol()) || patch.value_bytes() > 32767) return {};
    auto result = Tag::compound();
    if (parts->damage) result.set("minecraft:damage", Tag::int_(*parts->damage));
    if (patch.empty()) return result;
    const auto checked = codec.check(patch, context);
    if (!checked || *checked != patch || (projectile(stack.item) && !arrow_effects(codec, stack))) return {};
    nested_argument::Components nested{tables, codec, context};
    nested.inspect_existing = use == ItemComponentUse::inspection;
    // Default removals precede added values when their display fields
    // share a bucket, as with !max_stack_size and max_damage.
    for (const auto type : patch.removed()) {
        const auto key = codec.type_name(type);
        if (item_metadata::accepts(key)) result.set("!" + qualified(key), Tag::compound());
    }
    for (const auto& part : patch.added()) {
        const auto key = codec.type_name(part.type);
        if (const auto form = anvil::nested::layout(key)) {
            auto saved = nested.describe(*form, part.value);
            if (!saved) return {};
            result.set(qualified(key), std::move(*saved));
        } else if (key == "potion_contents") {
            const auto form = PotionForm::saved;
            auto saved = potion_to_tag(codec, patch, part, form);
            if (!saved) return {};
            result.set(qualified(key), std::move(*saved));
        } else if (block_predicate_key(key)) {
            const auto saved = block_predicate_to_tag(codec, part.type, part.value, context);
            if (!saved) return {};
            result.set(qualified(key), storage_order(*saved, codec.protocol() == 769));
        } else if (decorative(key) || instrument_argument::accepts(key) || item_metadata::accepts(key) || farm_variant(key)) {
            auto saved = codec.to_save(part.type, part.value, context);
            if (!saved) return {};
            // Command literals normalize negative zero. Inspection must
            // retain the original bits of a stored or incoming Float.
            if (key == "food" || item_metadata::has_actions(key)) {
                if (codec.from_save(part.type, *saved, context) != part.value) return {};
            } else if (encode(codec, context, part.type, *saved) != part.value) return {};
            // The outer stack writes raw entity tags into a fresh map.
            // Nested stacks follow the copy rules in Components::describe.
            const bool compact = codec.protocol() == 769 && !item_metadata::entity_data(key);
            // These structured fields first fill a fresh compound. A 769
            // copy preserves its order for keys that land in the same bucket.
            if (compact && (key == "block_state" || key == "bees" || key == "food" ||
                            item_metadata::firework(key) || item_metadata::has_actions(key)))
                *saved = storage_order(*saved, false);
            result.set(qualified(key), codec.protocol() == 772 && item_metadata::text(key)
                ? item_metadata::text_fields(*saved) : storage_order(*saved, compact));
        } else if (key == "attribute_modifiers") {
            const auto saved = codec.to_save(part.type, part.value, context);
            if (!saved || encode(codec, context, part.type, *saved) != part.value) return {};
            result.set(qualified(key), storage_order(*saved, codec.protocol() == 769));
        } else if (key == "suspicious_stew_effects") {
            auto saved = stew_to_tag(codec, patch, part);
            if (!saved) return {};
            result.set(qualified(key), std::move(*saved));
        } else if (key == "intangible_projectile" || key == "custom_data" ||
                   key == "enchantments" || key == "equippable" ||
                   (key == "unbreakable" && (info->max_damage || items::max_damage(stack)))) {
            auto saved = codec.to_save(part.type, part.value, context);
            if (!saved || saved->type() != TagType::compound ||
                encode(codec, context, part.type, *saved) != part.value) return {};
            if (key == "equippable") *saved = equipment_fields(*saved, codec.protocol() == 769);
            result.set(qualified(key), std::move(*saved));
        } else {
            auto saved = codec.to_save(part.type, part.value, context);
            if (!saved) return {};
            result.set(qualified(key), storage_order(*saved, codec.protocol() == 769));
        }
    }
    for (const auto type : patch.removed()) {
        const auto key = codec.type_name(type);
        if (item_metadata::accepts(key)) continue;
        if (!nested_argument::has_default(stack.item, key) && !instrument_argument::has_default(stack.item, key, codec.protocol()) &&
            !item_defaults::present(stack.item, key, codec.protocol()) && key != "damage" && !block_predicate_key(key) &&
            !(key == "banner_patterns" && patterned(stack.item))) return {};
        result.set("!" + qualified(key), Tag::compound());
    }
    return result;
}

std::expected<ItemArgument, ItemArgumentError> item_argument(
    std::string_view text, const ContentTables& tables, const ComponentCodec& codec, const ComponentContext& context) {
    Input input(text);
    using Error = ItemArgumentError;
    const auto malformed = [&] { return std::unexpected(Error{Error::malformed, input.pos}); };
    const auto refuse = [&](std::string key, std::vector<CommandArgument> arguments, std::optional<std::size_t> cursor) {
        return std::unexpected(Error{Error::malformed, input.pos, {std::move(key), std::move(arguments), cursor}});
    };
    if (tables.protocol() != codec.protocol() || text.size() > 32767 || !contracts::utf16_length(text)) return malformed();
    const auto name = qualified(input.resource());
    const auto item = items::by_name(name);
    if (!item || !tables.item_id(name)) return std::unexpected(Error{Error::unknown_item, 0});
    contracts::ItemStack stack{*item, 1};
    if (input.take('[')) {
        nested_argument::Components nested{tables, codec, context};
        std::vector<ComponentPatch::Added> added;
        std::vector<std::uint16_t> seen, removed;
        std::optional<std::int32_t> damage;
        input.space();
        if (!input.take(']')) {
            do {
                input.space();
                // A list may end in a comma, but not be open.
                if (!seen.empty() && input.pos < text.size() && text[input.pos] == ']') break;
                if (input.pos == text.size()) return refuse("parsing.expected", {"]"}, input.pos);
                const bool remove = input.take('!');
                const auto named = input.pos;
                auto key = input.resource();
                const auto full = qualified(key);
                if (key.starts_with("minecraft:")) key.remove_prefix(10);
                const auto type = codec.type_id(key);
                if (!type || key == "creative_slot_lock" || key == "map_post_processing")
                    return refuse("arguments.item.component.unknown", {full}, named);
                if (std::ranges::find(seen, *type) != seen.end()) return refuse("arguments.item.component.repeated", {full}, {});
                seen.push_back(*type);
                input.space();
                const auto form = anvil::nested::layout(key);
                if (remove) {
                    if (block_predicate_key(key) || key == "intangible_projectile") continue;
                    if (key == "damage") {
                        if (items::info(*item)->max_damage) removed.push_back(*type);
                    } else if (item_metadata::accepts(key)) {
                        if (item_metadata::has_default(*item, key, codec.protocol())) removed.push_back(*type);
                    } else if (form || key == "potion_contents" || key == "suspicious_stew_effects") {
                        if (nested_argument::has_default(*item, key)) removed.push_back(*type);
                    } else if (instrument_argument::accepts(key)) {
                        if (instrument_argument::has_default(*item, key, codec.protocol())) removed.push_back(*type);
                    } else if (key == "banner_patterns") {
                        if (patterned(*item)) removed.push_back(*type);
                    } else if (item_defaults::present(*item, key, codec.protocol())) removed.push_back(*type);
                    continue;
                }
                if (!input.take('=')) return refuse("parsing.expected", {"="}, input.pos);
                input.space();
                const auto begin = input.pos;
                // The value again, as far as it can be read, for the reason.
                const auto refused = [&] {
                    const auto read = snbt::read(text, begin, codec.protocol() == 772);
                    return std::unexpected(Error{Error::malformed, begin,
                        read ? component_fault(key, read->tag, codec, context, begin) : read.error()});
                };
                input.modern = codec.protocol() == 772;
                input.nested_items = form.has_value() || block_predicate_key(key);
                input.fractional = form.has_value() || instrument_argument::accepts(key) || item_metadata::accepts(key) ||
                                   key == "equippable" || key == "potion_contents" || key == "dyed_color" || key == "attribute_modifiers";
                const bool entity = item_metadata::entity_data(key) || key == "bees";
                const bool custom = key == "custom_data" || key == "block_state" || key == "food" ||
                                    key == "intangible_projectile" || item_metadata::firework(key) || item_metadata::has_actions(key);
                std::optional<Tag> value;
                if (general(key)) {
                    if (auto read = snbt::read(text, begin, input.modern)) {
                        value = std::move(read->tag);
                        input.pos = read->end;
                    }
                } else value = input.value(custom || entity, 0, item_metadata::text(key) || entity);
                if (value && key == "custom_data") value = custom_fields(input.modern ? std::move(*value) : packed_lists(*value), input.modern);
                if (!value) return refused();
                if (key == "damage") {
                    damage = whole_number(*value);
                    if (!damage || *damage < 0) return refused();
                } else {
                    auto bytes = form ? nested.encode(*form, *value) : encode(codec, context, *type, *value);
                    if (!bytes) return refused();
                    if ((item_metadata::accepts(key) && item_metadata::default_value(*item, key, codec.protocol()) == bytes) ||
                        nested_argument::matches_default(*item, key, *bytes, codec.protocol()) ||
                        item_defaults::value(*item, key, codec, context) == bytes ||
                        (key == "use_cooldown" && instrument_argument::matches_cooldown(*item, *bytes))) {
                        input.space();
                        continue;
                    }
                    // Empty lists match the default on banners and shields.
                    if (key == "banner_patterns" && patterned(*item) && bytes->size() == 1 && bytes->front() == std::byte{}) {
                        input.space();
                        continue;
                    }
                    // The default empty enchantment set with tooltips enabled
                    // is absent on the wire, including on a plain bow.
                    if (key != "enchantments" || bytes->empty() || bytes->front() != std::byte{0} ||
                        (codec.protocol() == 769 && bytes->back() == std::byte{0}))
                        added.push_back({*type, std::move(*bytes)});
                }
                input.space();
            } while (input.take(','));
            if (!input.take(']')) return refuse("parsing.expected", {"]"}, input.pos);
        }
        // Read the complete patch once before testing limits. A custom
        // maximum may follow damage in the same argument.
        Writer writer;
        writer.varint(static_cast<std::int32_t>(added.size())).varint(static_cast<std::int32_t>(removed.size()));
        for (const auto& part : added) writer.varint(part.type).raw(part.value);
        for (const auto type : removed) writer.varint(type);
        Reader reader(writer.bytes());
        auto patch = codec.read(reader, context);
        if (!patch || patch->damage || reader.remaining()) return malformed();
        stack.components = std::move(patch->rest);
        if (items::max_stack(stack) > 1 && items::max_damage(stack))
            return refuse("arguments.item.malformed", {"Item cannot be both damageable and stackable"}, input.pos);
        if (!items::assign_damage(stack, codec.protocol(), damage)) return malformed();
        if (!item_components(stack, tables, codec, context)) return malformed();
    }
    if (input.pos != text.size() && text[input.pos] != ' ')
        return std::unexpected(Error{Error::separator, input.pos});
    return ItemArgument{std::move(stack), input.pos};
}
} // namespace circuit::server
