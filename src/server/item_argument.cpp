// SPDX-License-Identifier: AGPL-3.0-only
#include "item_argument.hpp"
#include "item_predicate.hpp"
#include "arrow_effects.hpp"
#include <circuit/contracts/text.hpp>
#include <circuit/gameplay/effects.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/potions.hpp>
#include <algorithm>
#include <charconv>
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

// The command subset admits untyped lists, compounds, strings and signed
// integral scalars. Unrecognized numeric forms must not become strings.
class Input {
public:
    explicit Input(std::string_view line) : text(line) {}
    std::size_t pos{};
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
    std::optional<Tag> value(bool custom, int depth = 0) {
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
                // Only custom_data accepts repeated keys. Tag::set keeps the
                // last value, after each input has consumed its parse budget.
                if (!key || key->empty() || (!custom && out.find(*key))) return {};
                space();
                if (!take(':')) return {};
                auto item = value(custom, depth + 1);
                if (!item) return {};
                out.set(std::move(*key), std::move(*item));
                space();
            } while (take(','));
            if (take('}')) return out;
            return {};
        }
        if (take('[')) {
            Tag out = Tag::list(TagType::end);
            space();
            if (take(']')) return out;
            do {
                auto item = value(custom, depth + 1);
                if (!item || (!out.items().empty() && out.element() != item->type())) return {};
                out.push(std::move(*item));
                space();
            } while (take(','));
            if (take(']')) return out;
            return {};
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

std::optional<bool> flag(const Tag& effect, std::string_view key, bool fallback) {
    const auto* part = effect.find(key);
    if (!part) return fallback;
    if (part->type() != TagType::byte_ || (part->integer() != 0 && part->integer() != 1)) return {};
    return part->integer() != 0;
}

std::optional<Bytes> potion(const Tag& input) {
    const bool shorthand = input.type() == TagType::string;
    if (!shorthand && !fields(input, {"potion", "custom_color", "custom_effects"})) return {};
    Writer w;
    const auto* base = shorthand ? &input : input.find("potion");
    w.boolean(base != nullptr);
    if (base) {
        if (base->type() != TagType::string) return {};
        const auto id = gameplay::potions::id(qualified(base->text()));
        if (!id) return {};
        w.varint(static_cast<std::int32_t>(*id));
    }
    const auto* color = input.find("custom_color");
    w.boolean(color != nullptr);
    if (color) {
        if (color->type() != TagType::int_) return {};
        w.i32(static_cast<std::int32_t>(color->integer()));
    }
    if (const auto* list = input.find("custom_effects")) {
        if (list->type() != TagType::list) return {};
        w.varint(static_cast<std::int32_t>(list->items().size()));
        for (const auto& item : list->items()) {
            if (!fields(item, {"id", "amplifier", "duration", "ambient", "show_particles", "show_icon"})) return {};
            const auto* name = item.find("id");
            const auto* ticks = item.find("duration");
            const auto* level = item.find("amplifier");
            if (!name || name->type() != TagType::string || !ticks || ticks->type() != TagType::int_ ||
                ticks->integer() <= 0 || (level && (level->type() != TagType::int_ ||
                level->integer() < 0 || level->integer() > 255))) return {};
            const auto id = gameplay::effects::id(name->text());
            const auto ambient = flag(item, "ambient", false);
            const auto particles = flag(item, "show_particles", true);
            const auto icon = flag(item, "show_icon", particles.value_or(true));
            if (!id || !ambient || !particles || !icon) return {};
            w.varint(*id).varint(level ? static_cast<std::int32_t>(level->integer()) : 0)
                .varint(static_cast<std::int32_t>(ticks->integer())).boolean(*ambient)
                .boolean(*particles).boolean(*icon).boolean(false);
        }
    } else w.varint(0);
    w.boolean(false); // no custom name
    return w.take();
}

std::optional<Tag> potion_tag(const ComponentCodec& codec, const ComponentPatch& patch,
                              const ComponentPatch::Added& part) {
    const auto contents = codec.potion_contents_of(patch);
    if (!contents) return {};
    auto result = Tag::compound();
    if (contents->potion) {
        if (*contents->potion >= gameplay::potions::names().size()) return {};
        result.set("potion", Tag::string(std::string(gameplay::potions::names()[*contents->potion])));
    }
    if (contents->color) result.set("custom_color", Tag::int_(*contents->color));
    if (!contents->effects.empty()) {
        auto list = Tag::list(TagType::compound);
        for (const auto& e : contents->effects) {
            if (e.effect < 0 || static_cast<std::size_t>(e.effect) >= gameplay::effects::names().size()) return {};
            auto entry = Tag::compound();
            entry.set("id", Tag::string(qualified(gameplay::effects::names()[e.effect])));
            if (e.amplifier) entry.set("amplifier", Tag::int_(e.amplifier));
            entry.set("duration", Tag::int_(e.duration));
            if (e.ambient) entry.set("ambient", Tag::boolean(true));
            if (!e.particles) entry.set("show_particles", Tag::boolean(false));
            if (e.icon != e.particles || !e.icon) entry.set("show_icon", Tag::boolean(e.icon));
            list.push(std::move(entry));
        }
        result.set("custom_effects", std::move(list));
    }
    // A custom name or any other unmapped value would be lost in the hover.
    if (potion(result) != part.value) return {};
    return result;
}

bool projectile(std::uint16_t item) {
    return item == items::arrow || item == items::tipped_arrow || item == items::spectral_arrow;
}

bool bottle(std::uint16_t item) {
    return item == items::potion || item == items::splash_potion || item == items::lingering_potion;
}

std::optional<Bytes> encode(const ComponentCodec& codec, const ComponentContext& context,
                            std::uint16_t type, const Tag& value) {
    const auto key = codec.type_name(type);
    if (key == "potion_contents") {
        const auto raw = potion(value);
        if (!raw) return {};
        if (auto bytes = codec.canonical_value(type, *raw, context)) return std::move(*bytes);
        return {};
    }
    if (key == "intangible_projectile" && fields(value, {})) {
        Writer writer;
        nbt::write_network(writer, value);
        if (auto bytes = codec.canonical_value(type, writer.bytes(), context)) return std::move(*bytes);
        return {};
    }
    if (value.type() != TagType::compound) return {};
    if (key == "enchantments") {
        if (const auto levels = enchantments(value, codec.protocol() == 769))
            if (auto bytes = codec.from_save(type, *levels, context)) return std::move(*bytes);
    } else if (key == "custom_data" || (key == "unbreakable" &&
               (codec.protocol() == 769 || value.keys().empty()))) {
        if (auto bytes = codec.from_save(type, value, context)) return std::move(*bytes);
    }
    return {};
}

// A compiled filter owns its values. The caller's input and the registry
// callbacks may disappear immediately after a data pack reload.
struct ComponentTest {
    enum Kind { presence, exact, subset, levels, damage } kind{};
    std::uint16_t type{};
    bool negated{};
    int amount{};
    Bytes value;
    std::optional<Tag> required;
    std::vector<std::pair<std::uint32_t, std::int32_t>> enchantments;
};

bool partial_value(const Tag& value) {
    if (value.type() == TagType::list) return false;
    return std::ranges::all_of(value.items(), partial_value);
}

bool contains_fields(const Tag& actual, const Tag& expected) {
    if (expected.type() != TagType::compound) return expected == actual;
    if (actual.type() != TagType::compound) return false;
    for (std::size_t i = 0; i < expected.keys().size(); ++i) {
        const auto* member = actual.find(expected.keys()[i]);
        if (!member || !contains_fields(*member, expected.items()[i])) return false;
    }
    return true;
}

bool check_test(const ComponentTest& test, const ComponentCodec& codec, const contracts::ItemStack& stack) {
    const auto& patch = stack.components;
    if (std::ranges::binary_search(patch.removed(), test.type)) return false;
    const auto key = codec.type_name(test.type);
    if (key == "damage")
        return items::max_damage(stack) > 0 && (test.kind == ComponentTest::presence || stack.damage == test.amount);
    const auto parts = patch.added();
    const auto part = std::ranges::find(parts, test.type, &ComponentPatch::Added::type);
    if (test.kind == ComponentTest::presence)
        return part != parts.end() || key == "enchantments" ||
               (key == "potion_contents" && (bottle(stack.item) || stack.item == items::tipped_arrow));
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
    if (part == parts.end()) return false;
    if (test.kind == ComponentTest::exact) return part->value == test.value;
    Reader reader(part->value);
    const auto data = nbt::read_network(reader);
    return data && !reader.remaining() && contains_fields(*data, *test.required);
}
} // namespace

std::expected<ItemPredicate, ItemPredicateError> parse_item_filter(
    std::string_view text, const ContentTables& tables, const ComponentContext* context, std::size_t& consumed) {
    const auto* codec = ComponentCodec::for_protocol(tables.protocol());
    const auto start = text.find_first_of("[ ");
    const auto bad = [&](std::size_t offset) {
        return std::unexpected(ItemPredicateError{"command.unknown.argument", offset});
    };
    if (!codec || text.size() > 32767 || !contracts::utf16_length(text)) return bad(0);
    consumed = text.substr(0, start).size();
    auto result = parse_item_predicate(text.substr(0, start), tables);
    if (!result || start == text.npos || text[start] != '[') return result;
    Input input(text);
    input.pos = start + 1;
    auto filter = std::make_shared<ItemFilter>();
    std::vector<ComponentTest> tests;
    constexpr std::size_t limit = 16;
    do {
        if (tests.size() + result->count.has_value() >= limit) return bad(input.pos);
        input.space();
        const auto at = input.pos;
        ComponentTest test;
        test.negated = input.take('!');
        auto key = input.resource();
        if (key.starts_with("minecraft:")) key.remove_prefix(10);
        input.space();
        const bool equal = input.take('=');
        const bool partial = !equal && input.take('~');
        if (key == "count") {
            if (!equal || test.negated || result->count) return bad(at);
            input.space();
            unsigned count{};
            const auto [end, error] = std::from_chars(text.data() + input.pos, text.data() + text.size(), count);
            if (error != std::errc{} || !count || count > contracts::max_stack_size) return bad(at);
            result->count = static_cast<std::uint8_t>(count);
            input.pos = end - text.data();
            input.space();
            continue;
        }
        const auto type = codec->type_id(key);
        if (!type || (partial && key != "custom_data") ||
            (key != "damage" && key != "custom_data" && key != "potion_contents" &&
             key != "enchantments" && key != "unbreakable" && key != "intangible_projectile"))
            return bad(at);
        test.type = *type;
        if (equal || partial) {
            auto value = input.value(key == "custom_data");
            if (!value) return bad(input.pos);
            if (key == "damage") {
                if (value->type() != TagType::int_ || value->integer() < 0) return bad(at);
                test.amount = static_cast<int>(value->integer());
                test.kind = ComponentTest::damage;
            } else if (partial) {
                if (value->type() != TagType::compound || !partial_value(*value)) return bad(at);
                test.required = std::move(*value);
                test.kind = ComponentTest::subset;
            } else {
                const ComponentContext empty;
                auto encoded = encode(*codec, context ? *context : empty, *type, *value);
                if (!encoded) return bad(at);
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
                        filter->registry.emplace_back(*name, id);
                    }
                }
            }
        }
        tests.push_back(std::move(test));
        input.space();
    } while (input.take(','));
    if (!input.take(']') || (input.pos < text.size() && text[input.pos] != ' ')) return bad(input.pos);
    consumed = input.pos;
    if (!tests.empty()) {
        filter->accept = [codec, tests = std::move(tests)](const contracts::ItemStack& stack) {
            if (!stack.components.empty() && stack.components.protocol() != codec->protocol()) return false;
            return std::ranges::all_of(tests, [&](const auto& test) {
                return check_test(test, *codec, stack) != test.negated;
            });
        };
        result->filter = std::move(filter);
    }
    return result;
}

std::optional<Tag> item_components(const contracts::ItemStack& stack, const ContentTables& tables,
                                   const ComponentCodec& codec, const ComponentContext& context) {
    const auto* info = items::info(stack.item);
    const auto& patch = stack.components;
    if (!info || !tables.item_id(info->name) || tables.protocol() != codec.protocol() || stack.empty() ||
        stack.count > info->max_stack || stack.damage > info->max_damage ||
        (!patch.empty() && patch.protocol() != codec.protocol()) || !patch.removed().empty() ||
        patch.value_bytes() > 32767 || patch.added().size() > 5) return {};
    auto result = Tag::compound();
    if (stack.damage) result.set("minecraft:damage", Tag::int_(stack.damage));
    if (patch.empty()) return result;
    const auto checked = codec.check(patch, context);
    if (!checked || *checked != patch || (projectile(stack.item) && !arrow_effects(codec, stack))) return {};
    for (const auto& part : patch.added()) {
        const auto key = codec.type_name(part.type);
        if (key == "potion_contents" && (stack.item == items::tipped_arrow || bottle(stack.item))) {
            auto saved = potion_tag(codec, patch, part);
            if (!saved) return {};
            result.set(qualified(key), std::move(*saved));
        } else if (key == "intangible_projectile" && projectile(stack.item)) {
            result.set(qualified(key), Tag::compound());
        } else if (key == "custom_data" || key == "enchantments" ||
                   (key == "unbreakable" && info->max_damage)) {
            auto saved = codec.to_save(part.type, part.value, context);
            if (!saved || saved->type() != TagType::compound ||
                encode(codec, context, part.type, *saved) != part.value) return {};
            result.set(qualified(key), std::move(*saved));
        } else return {};
    }
    return result;
}

std::expected<ItemArgument, ItemArgumentError> item_argument(
    std::string_view text, const ContentTables& tables, const ComponentCodec& codec, const ComponentContext& context) {
    Input input(text);
    using Error = ItemArgumentError;
    const auto malformed = [&] { return std::unexpected(Error{Error::malformed, input.pos}); };
    if (tables.protocol() != codec.protocol() || text.size() > 32767 || !contracts::utf16_length(text)) return malformed();
    const auto name = qualified(input.resource());
    const auto item = items::by_name(name);
    if (!item || !tables.item_id(name)) return std::unexpected(Error{Error::unknown_item, 0});
    contracts::ItemStack stack{*item, 1};
    if (input.take('[')) {
        std::vector<ComponentPatch::Added> added;
        std::vector<std::uint16_t> seen;
        input.space();
        if (!input.take(']')) {
            do {
                input.space();
                auto key = input.resource();
                if (key.starts_with("minecraft:")) key.remove_prefix(10);
                const auto type = codec.type_id(key);
                if (!type || std::ranges::find(seen, *type) != seen.end()) return malformed();
                seen.push_back(*type);
                input.space();
                if (!input.take('=')) return malformed();
                auto value = input.value(key == "custom_data");
                if (!value) return malformed();
                if (key == "damage") {
                    if (value->type() != TagType::int_ || value->integer() < 0 ||
                        !items::max_damage(stack) || value->integer() > items::max_damage(stack)) return malformed();
                    stack.damage = static_cast<std::uint16_t>(value->integer());
                } else {
                    auto bytes = encode(codec, context, *type, *value);
                    if (!bytes) return malformed();
                    // The default empty enchantment set with tooltips enabled
                    // is absent on the wire, including on a plain bow.
                    if (key != "enchantments" || bytes->empty() || bytes->front() != std::byte{0} ||
                        (codec.protocol() == 769 && bytes->back() == std::byte{0}))
                        added.push_back({*type, std::move(*bytes)});
                }
                input.space();
            } while (input.take(','));
            if (!input.take(']')) return malformed();
        }
        std::ranges::sort(added, {}, &ComponentPatch::Added::type);
        stack.components = ComponentPatch::make(codec.protocol(), std::move(added), {}, {});
        if (!item_components(stack, tables, codec, context)) return malformed();
    }
    if (input.pos != text.size() && text[input.pos] != ' ')
        return std::unexpected(Error{Error::separator, input.pos});
    return ItemArgument{std::move(stack), input.pos};
}
} // namespace circuit::server
