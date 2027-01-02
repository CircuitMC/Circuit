// SPDX-License-Identifier: AGPL-3.0-only
#include "reward_attributes.hpp"
#include "reward_program.hpp"
#include "text_component.hpp"
#include "instrument_argument.hpp"
#include "item_argument.hpp"
#include "item_defaults.hpp"
#include "item_metadata.hpp"
#include "item_text.hpp"
#include "nested_argument.hpp"
#include <circuit/gameplay/bundle.hpp>
#include <circuit/protocol/nbt_list.hpp>
#include <limits>

// Loot functions which edit the data of a stack. The rules follow what both
// official servers did with each function (docs/VERIFICATION.md).
namespace circuit::server::rewards {
namespace {
using protocol::Bytes;
using protocol::Reader;
using protocol::Writer;
using protocol::nbt::Tag;
using protocol::nbt::TagType;
namespace items = gameplay::items;

struct Parts {
    std::map<std::uint16_t, Bytes> added;
    std::set<std::uint16_t> removed;
    std::optional<std::int32_t> damage;
};

Parts open(const Kit& kit, const ItemStack& stack) {
    require(stack.components.empty() || stack.components.protocol() == kit.codec.protocol());
    auto split = items::split_damage(stack);
    require(split.has_value());
    Parts out;
    out.damage = split->damage;
    for (const auto& part : split->rest.added()) out.added.emplace(part.type, part.value);
    out.removed.insert(split->rest.removed().begin(), split->rest.removed().end());
    return out;
}

// False when the components do not fit together.
bool close(const Kit& kit, ItemStack& stack, const Parts& parts) {
    Writer w;
    w.varint(static_cast<std::int32_t>(parts.added.size())).varint(static_cast<std::int32_t>(parts.removed.size()));
    for (const auto& [type, value] : parts.added) w.varint(type).raw(value);
    for (const auto type : parts.removed) w.varint(type);
    Reader in(w.bytes());
    auto patch = kit.codec.read(in, kit.context);
    require(patch && !patch->damage && !in.remaining());
    ItemStack next{stack.item, stack.count, 0, std::move(patch->rest)};
    if (!items::assign_damage(next, kit.codec.protocol(), parts.damage)) return false;
    if (items::max_stack(next) > 1 && items::max_damage(next) > 0) return false;
    stack = std::move(next);
    return true;
}

Bytes zeros(std::size_t n) { return Bytes(n, std::byte{}); }

std::optional<Bytes> default_component(const Kit& kit, std::uint16_t item, std::string_view key) {
    const auto version = kit.codec.protocol();
    if (key == "attribute_modifiers") {
        const auto type = kit.codec.type_id(key);
        auto value = kit.codec.from_save(*type, default_attributes(item, version), kit.context);
        require(value.has_value());
        return std::move(*value);
    }
    if (key == "enchantments" || (key == "stored_enchantments" && item == items::enchanted_book))
        return version == 769 ? Bytes{std::byte{0}, std::byte{1}} : zeros(1);
    if (key == "tooltip_display") return zeros(2);
    if (key == "jukebox_playable") {
        // A disc of the game names the song it is called after.
        constexpr std::string_view disc = "minecraft:music_disc_";
        const auto* info = items::info(item);
        if (!info || !info->name.starts_with(disc)) return {};
        auto song = Tag::string("minecraft:" + std::string(info->name.substr(disc.size())));
        if (version == 769) {
            auto wrapped = Tag::compound();
            wrapped.set("song", std::move(song));
            song = std::move(wrapped);
        }
        auto value = kit.codec.from_save(*kit.codec.type_id(key), song, kit.context);
        require(value.has_value());
        return std::move(*value);
    }
    if (key == "writable_book_content" && item == items::writable_book) return zeros(1);
    if (key == "banner_patterns") {
        const auto* info = items::info(item);
        if (item == items::shield || (info && info->name.ends_with("_banner"))) return zeros(1);
        return {};
    }
    if (nested_argument::has_default(item, key)) {
        if (key == "potion_contents") return zeros(4);
        require(key != "use_remainder");
        return zeros(1);
    }
    if (auto value = item_metadata::default_value(item, key, version)) return value;
    return item_defaults::value(item, key, kit.codec, kit.context);
}

// Whether removing the component of this item leaves a mark.
bool has_default(const Kit& kit, std::uint16_t item, std::string_view key) {
    if (key == "damage") return items::info(item)->max_damage != 0;
    if (instrument_argument::accepts(key)) return instrument_argument::has_default(item, key, kit.codec.protocol());
    return item_defaults::present(item, key, kit.codec.protocol()) || nested_argument::has_default(item, key) ||
           default_component(kit, item, key).has_value();
}

std::string component_key(const Kit& kit, std::string_view raw) {
    const auto full = key(raw);
    require(full.starts_with("minecraft:") && kit.codec.type_id(full.substr(10)));
    return full.substr(10);
}

int whole(const Json& v) {
    return integer(v, std::numeric_limits<int>::min(), std::numeric_limits<int>::max());
}

// How a list of a pack joins the list of a component.
struct Splice {
    enum class Mode { replace_all, append, insert, section } mode{};
    std::size_t offset{};
    std::optional<std::size_t> size{};

    template<class T>
    void apply(std::vector<T>& list, const std::vector<T>& add) const {
        if (mode == Mode::replace_all) {
            list = add;
            return;
        }
        const auto at = mode == Mode::append ? list.size() : offset;
        // An offset past the end leaves the list as it was.
        if (at > list.size()) return;
        if (mode == Mode::section) {
            const auto n = std::min(size.value_or(add.size()), list.size() - at);
            list.erase(list.begin() + at, list.begin() + at + n);
        }
        list.insert(list.begin() + at, add.begin(), add.end());
    }
};
Splice splice(const Json& node) {
    const auto& mode = field(node, "mode");
    require(mode.kind() == Json::Kind::string);
    Splice out;
    constexpr int most = std::numeric_limits<int>::max();
    if (const auto* v = node.find("offset")) out.offset = integer(*v, 0, most);
    if (const auto* v = node.find("size")) out.size = integer(*v, 0, most);
    if (mode.as_string() == "replace_all") out.mode = Splice::Mode::replace_all;
    else if (mode.as_string() == "append") out.mode = Splice::Mode::append;
    else if (mode.as_string() == "insert") out.mode = Splice::Mode::insert;
    else if (mode.as_string() == "replace_section") out.mode = Splice::Mode::section;
    else throw Unavailable{};
    return out;
}
const std::vector<Json>& array(const Json& v) {
    require(v.kind() == Json::Kind::array && v.items().size() <= 4096);
    return v.items();
}

std::string words(const Json& v) {
    require(v.kind() == Json::Kind::string);
    return v.as_string();
}

template<class T>
struct Filterable {
    T raw{};
    std::optional<T> filtered{};
};
template<class T, class F>
Filterable<T> filterable(const Json& v, F read) {
    if (v.kind() != Json::Kind::object || !v.find("raw")) return {read(v)};
    fields(v, {"raw", "filtered"});
    Filterable<T> out{read(field(v, "raw"))};
    if (const auto* f = v.find("filtered")) out.filtered = read(*f);
    return out;
}

// A written book's content, or a book and quill's (its pages alone).
struct Book {
    Filterable<std::string> title;
    std::string author;
    std::int32_t generation{};
    std::vector<Filterable<Tag>> pages; // plain strings in a book and quill
    bool resolved{};
};
std::string read_words(Reader& in) {
    auto v = in.string();
    require(v.has_value());
    return std::move(*v);
}
bool read_flag(Reader& in) {
    const auto v = in.boolean();
    require(v.has_value());
    return *v;
}
std::int32_t read_count(Reader& in) {
    const auto v = in.varint();
    require(v && *v >= 0 && std::cmp_less_equal(*v, in.remaining()));
    return *v;
}
Tag read_page(Reader& in, bool written) {
    if (!written) return Tag::string(read_words(in));
    auto v = protocol::nbt::read_network(in);
    require(v.has_value());
    return std::move(*v);
}
Book read_book(std::span<const std::byte> bytes, bool written) {
    Reader in(bytes);
    Book book;
    if (written) {
        book.title.raw = read_words(in);
        if (read_flag(in)) book.title.filtered = read_words(in);
        book.author = read_words(in);
        const auto generation = in.varint();
        require(generation.has_value());
        book.generation = *generation;
    }
    const auto n = read_count(in);
    for (std::int32_t i = 0; i < n; ++i) {
        auto& page = book.pages.emplace_back(read_page(in, written));
        if (read_flag(in)) page.filtered = read_page(in, written);
    }
    if (written) book.resolved = read_flag(in);
    require(!in.remaining());
    return book;
}
Bytes write_book(const Book& book, bool written) {
    Writer w;
    const auto page = [&](const Tag& text) {
        if (written) protocol::nbt::write_network(w, text);
        else w.string(text.text());
    };
    if (written) {
        w.string(book.title.raw).boolean(book.title.filtered.has_value());
        if (book.title.filtered) w.string(*book.title.filtered);
        w.string(book.author).varint(book.generation);
    }
    w.varint(static_cast<std::int32_t>(book.pages.size()));
    for (const auto& p : book.pages) {
        page(p.raw);
        w.boolean(p.filtered.has_value());
        if (p.filtered) page(*p.filtered);
    }
    if (written) w.boolean(book.resolved);
    return w.take();
}

std::vector<Tag> list_of(const std::optional<Tag>& saved) {
    std::vector<Tag> out;
    if (saved) for (const auto& v : saved->items()) out.push_back(v);
    return out;
}
Tag list_from(const std::vector<Tag>& values) {
    auto out = Tag::list(TagType::end);
    for (const auto& v : values) out.push(v);
    return out;
}

std::optional<Tag> saved_component(const Kit& kit, const ItemStack& stack, std::string_view key) {
    const auto value = component_of(kit, stack, key);
    if (!value) return {};
    auto saved = kit.codec.to_save(*kit.codec.type_id(key), *value, kit.context);
    require(saved.has_value());
    return std::move(*saved);
}
void save_component(const Kit& kit, ItemStack& stack, std::string_view key, const Tag& saved) {
    auto value = kit.codec.from_save(*kit.codec.type_id(key), saved, kit.context);
    require(value.has_value());
    set_component(kit, stack, key, std::move(*value));
}

Tag star(const Kit& kit, const Json& node) {
    fields(node, {"shape", "colors", "fade_colors", "has_trail", "has_twinkle"});
    auto bytes = item_metadata::encode(kit.codec, *kit.codec.type_id("firework_explosion"), literal(node), kit.context);
    require(bytes.has_value());
    auto saved = kit.codec.to_save(*kit.codec.type_id("firework_explosion"), *bytes, kit.context);
    require(saved.has_value());
    return std::move(*saved);
}
Tag color_list(const Kit& kit, const Json& node) {
    std::vector<std::int32_t> values;
    for (const auto& v : array(node)) values.push_back(whole(v));
    if (!modern(kit)) return Tag::int_array(std::move(values));
    auto out = Tag::list(TagType::int_);
    for (const auto v : values) out.push(Tag::int_(v));
    return out;
}

} // namespace

Tag stored_data(const Tag& value, bool modern) {
    if (value.type() == TagType::compound) {
        auto out = Tag::compound();
        for (std::size_t i = 0; i < value.keys().size(); ++i) out.set(value.keys()[i], stored_data(value.items()[i], modern));
        return out;
    }
    if (value.type() != TagType::list) return value;
    const auto pack = [&]<class T>(Tag (*make)(std::vector<T>)) {
        std::vector<T> values;
        for (const auto& v : value.items()) values.push_back(static_cast<T>(v.integer()));
        return make(std::move(values));
    };
    if (!modern && value.element() == TagType::byte_) return pack(Tag::byte_array);
    if (!modern && value.element() == TagType::int_) return pack(Tag::int_array);
    if (!modern && value.element() == TagType::long_) return pack(Tag::long_array);
    auto out = Tag::list(value.element());
    for (const auto& v : value.items()) out.push(stored_data(v, modern));
    return out;
}
namespace {
// Compounds merge, everything else is replaced.
Tag merged(Tag value, const Tag& patch) {
    for (std::size_t i = 0; i < patch.keys().size(); ++i) {
        const auto* old = value.find(patch.keys()[i]);
        const auto& next = patch.items()[i];
        const bool both = old && old->type() == TagType::compound && next.type() == TagType::compound;
        value.set(patch.keys()[i], both ? merged(*old, next) : next);
    }
    return value;
}
// JSON as data: a number takes the smallest type that holds it.
Tag data_value(const Json& v, bool modern) {
    switch (v.kind()) {
    case Json::Kind::string: return Tag::string(v.as_string());
    case Json::Kind::boolean: return Tag::boolean(v.as_bool());
    case Json::Kind::number: {
        const auto f = v.as_number();
        require(std::isfinite(f));
        if (std::trunc(f) != f) return static_cast<float>(f) == f ? Tag::float_(static_cast<float>(f)) : Tag::double_(f);
        // Larger integers have lost digits in the JSON reader.
        require(std::abs(f) <= 0x1p53);
        const auto n = static_cast<std::int64_t>(f);
        if (std::in_range<std::int8_t>(n)) return Tag::byte(static_cast<std::int8_t>(n));
        if (std::in_range<std::int16_t>(n)) return Tag::short_(static_cast<std::int16_t>(n));
        if (std::in_range<std::int32_t>(n)) return Tag::int_(static_cast<std::int32_t>(n));
        return Tag::long_(n);
    }
    case Json::Kind::object: {
        if (auto number = typed_value(v)) return std::move(*number);
        auto out = Tag::compound();
        for (const auto& [name, value] : v.members()) out.set(name, data_value(value, modern));
        return out;
    }
    case Json::Kind::array: {
        std::vector<Tag> values;
        for (const auto& value : v.items()) values.push_back(data_value(value, modern));
        if (modern) return storage_list(std::move(values));
        for (const auto& value : values) require(value.type() == values.front().type());
        return list_from(values);
    }
    default: throw Unavailable{};
    }
}

// The contents of a container, bundle or crossbow.
struct Contents {
    std::string key;
    bool bundle{}, charged{};

    explicit Contents(const Json& name) : key(rewards::type(name, "component")) {
        bundle = key == "bundle_contents";
        charged = key == "charged_projectiles";
        require(bundle || charged || key == "container");
    }
    std::vector<ItemStack> read(const GameData& data, const contracts::ComponentPatch& patch) const {
        const auto& hook = bundle ? data.bundle_of : charged ? data.charged_projectiles_of : data.container_of;
        require(static_cast<bool>(hook));
        auto stacks = hook(patch);
        require(stacks.has_value());
        return std::move(*stacks);
    }
    void write(Draw& d, const Kit& kit, ItemStack& stack, const std::vector<ItemStack>& values) const {
        if (std::ranges::all_of(values, &ItemStack::empty)) {
            // An empty list is the default of the items that have one.
            set_component(kit, stack, key, nested_argument::has_default(stack.item, key)
                                               ? std::optional(Bytes(1, std::byte{})) : std::nullopt);
            return;
        }
        const auto& hook = bundle ? d.data.with_bundle : charged ? d.data.with_charged_projectiles : d.data.with_container;
        require(static_cast<bool>(hook));
        auto patch = hook(stack.components, values);
        require(patch.has_value());
        stack.components = std::move(*patch);
    }
};
} // namespace

bool modern(const Kit& kit) { return kit.codec.protocol() == 772; }

std::shared_ptr<const Kit> Compiler::kit() {
    if (!shared) shared = std::make_shared<const Kit>(Kit{codec, context});
    return shared;
}

std::optional<Bytes> component_of(const Kit& kit, const ItemStack& stack, std::string_view key) {
    const auto type = kit.codec.type_id(key);
    require(type && key != "damage");
    const auto parts = open(kit, stack);
    if (const auto it = parts.added.find(*type); it != parts.added.end()) return it->second;
    if (parts.removed.contains(*type)) return {};
    return default_component(kit, stack.item, key);
}

void set_component(const Kit& kit, ItemStack& stack, std::string_view key, std::optional<Bytes> value) {
    const auto type = kit.codec.type_id(key);
    require(type && key != "damage");
    auto parts = open(kit, stack);
    parts.added.erase(*type);
    parts.removed.erase(*type);
    if (value) {
        if (default_component(kit, stack.item, key) != value) parts.added.emplace(*type, std::move(*value));
    } else if (has_default(kit, stack.item, key)) parts.removed.insert(*type);
    require(close(kit, stack, parts));
}

void settle_components(const Kit& kit, ItemStack& stack) {
    if (stack.components.empty()) return;
    auto parts = open(kit, stack);
    std::erase_if(parts.added, [&](const auto& part) {
        return default_component(kit, stack.item, kit.codec.type_name(part.first)) == part.second;
    });
    std::erase_if(parts.removed, [&](std::uint16_t type) { return !has_default(kit, stack.item, kit.codec.type_name(type)); });
    require(close(kit, stack, parts));
}

ItemText item_text(const Json& v, const Json* entity, const protocol::ContentTables& tables) {
    auto form = item_metadata::pack_text(v, tables.protocol());
    if (!form) form = text::read(v, tables);
    if (!form) unsupported("item text");
    // Without an entity the parts stay in the item as they are written.
    if (!entity || !text::dynamic(*form)) return {std::move(*form)};
    require(entity->kind() == Json::Kind::string);
    return {std::move(*form), entity_role(entity->as_string())};
}

Tag ItemText::shown(Draw& d) const {
    if (!reader) return form;
    require(static_cast<bool>(d.context.queries.text));
    Writer w;
    protocol::nbt::write_network(w, form);
    const auto bytes = d.context.queries.text(*reader, w.bytes());
    require(bytes.has_value());
    return read_tag(*bytes);
}

Tag plain_text(const Json& v, const protocol::ContentTables& tables) { return item_text(v, nullptr, tables).form; }

Bytes Compiler::component_value(std::string_view name, const Json& value) {
    const auto type = codec.type_id(name);
    require(type && name != "damage");
    std::optional<Bytes> out;
    if (item_metadata::text(name) && name != "lore") {
        // In a table of components 1.21.4 has text as a string of JSON.
        if (!modern(*kit()) && value.kind() != Json::Kind::string) invalid("text that is not a string");
        out = item_metadata::text_value(codec, *type, literal(value), context, false);
        if (!out && !modern(*kit())) invalid("text that is not JSON");
    } else if (item_metadata::accepts(name) && name != "lore") {
        out = item_metadata::encode(codec, *type, literal(value), context);
    } else {
        const auto data = [&] {
            // Data may also be written as its text.
            auto read = value.kind() == Json::Kind::string ? storage_literal(value.as_string(), modern(*kit())) : data_value(value, modern(*kit()));
            require(read.has_value());
            return stored_data(*read, modern(*kit()));
        };
        out = component_argument(*type, name == "custom_data" ? data() : literal(value), tables, codec, context);
    }
    require(out.has_value());
    return std::move(*out);
}

std::vector<Compiler::ComponentChange> Compiler::component_changes(const Json& components) {
    if (components.kind() != Json::Kind::object) invalid("components are not an object");
    std::vector<ComponentChange> changes;
    for (const auto& [name, value] : components.members()) {
        const bool remove = name.starts_with('!');
        const auto full = key(std::string_view(name).substr(remove));
        if (!full.starts_with("minecraft:") || !codec.type_id(full.substr(10))) invalid("unknown component " + full);
        auto& change = changes.emplace_back(full.substr(10));
        if (remove) continue; // whatever the value is
        if (change.key == "damage") {
            const auto typed = typed_value(value);
            const bool whole = typed && typed->type() >= TagType::byte_ && typed->type() <= TagType::long_;
            const bool real = typed && (typed->type() == TagType::float_ || typed->type() == TagType::double_);
            if (!whole && !real && value.kind() != Json::Kind::number) invalid("damage that is not a number");
            // The fraction is cut off.
            const auto n = whole ? static_cast<double>(typed->integer()) : std::trunc(real ? typed->real() : value.as_number());
            if (n < 0) invalid("negative damage");
            require(n <= std::numeric_limits<std::int32_t>::max());
            change.damage = static_cast<std::int32_t>(n);
        } else change.value = component_value(change.key, value);
    }
    return changes;
}

bool change_components(const Kit& kit, ItemStack& stack, const std::vector<Compiler::ComponentChange>& changes) {
    auto next = open(kit, stack);
    for (const auto& [name, value, damage] : changes) {
        const auto type = *kit.codec.type_id(name);
        next.added.erase(type);
        next.removed.erase(type);
        if (name == "damage") next.damage = damage;
        if (!value && !damage) {
            if (has_default(kit, stack.item, name)) next.removed.insert(type);
        } else if (value && default_component(kit, stack.item, name) != value) next.added.emplace(type, *value);
    }
    return close(kit, stack, next);
}

Modifier Compiler::edit(const Json& node, std::string_view kind, int depth) {
    const auto parts = kit();
    if (kind == "set_custom_data") {
        fields(node, {"function", "conditions", "tag"});
        const auto& tag = field(node, "tag");
        std::optional<Tag> value;
        if (tag.kind() == Json::Kind::string) value = storage_literal(tag.as_string(), modern(*parts));
        else value = data_value(tag, modern(*parts));
        require(value && value->type() == TagType::compound);
        return [parts, patch = stored_data(*value, modern(*parts))](Draw&, Draft& s) {
            const auto old = saved_component(*parts, s.item, "custom_data");
            const auto data = merged(old ? *old : Tag::compound(), patch);
            if (data.keys().empty()) set_component(*parts, s.item, "custom_data", {});
            else save_component(*parts, s.item, "custom_data", data);
        };
    }
    if (kind == "set_lore") {
        fields(node, {"function", "conditions", "lore", "mode", "offset", "size", "entity"});
        std::vector<ItemText> texts;
        for (const auto& line : array(field(node, "lore"))) texts.push_back(item_text(line, node.find("entity"), tables));
        return [parts, texts = std::move(texts), join = splice(node)](Draw& d, Draft& s) {
            std::vector<Tag> lines;
            for (const auto& text : texts) lines.push_back(text.shown(d));
            std::vector<Tag> lore;
            if (const auto old = component_of(*parts, s.item, "lore")) {
                Reader in(*old);
                for (auto n = read_count(in); n > 0; --n) lore.push_back(read_page(in, true));
            }
            join.apply(lore, lines);
            require(lore.size() <= 256);
            auto value = item_metadata::text_value(parts->codec, *parts->codec.type_id("lore"), protocol::nbt::list_elements(std::move(lore)),
                                                   parts->context, true);
            require(value.has_value());
            set_component(*parts, s.item, "lore", std::move(*value));
        };
    }
    if (kind == "set_attributes") {
        fields(node, {"function", "conditions", "modifiers", "replace"});
        struct Change {
            Tag fixed;
            Number amount;
            std::vector<std::string> slots;
        };
        std::vector<Change> changes;
        for (const auto& v : array(field(node, "modifiers"))) {
            fields(v, {"id", "attribute", "operation", "amount", "slot"});
            auto& change = changes.emplace_back(Tag::compound(), number(field(v, "amount"), depth + 1));
            change.fixed.set("type", Tag::string(key(field(v, "attribute"))));
            change.fixed.set("id", Tag::string(key(field(v, "id"))));
            change.fixed.set("operation", Tag::string(words(field(v, "operation"))));
            const auto& slot = field(v, "slot");
            if (slot.kind() == Json::Kind::string) change.slots.push_back(slot.as_string());
            else for (const auto& name : array(slot)) change.slots.push_back(words(name));
            require(!change.slots.empty());
        }
        return [parts, changes = std::move(changes), replace = flag(node, "replace", true)](Draw& d, Draft& s) {
            std::vector<Tag> list;
            const bool wrapped = !modern(*parts);
            auto old = saved_component(*parts, s.item, "attribute_modifiers");
            const auto* shown = old && wrapped ? old->find("show_in_tooltip") : nullptr;
            if (old && !replace) list = list_of(wrapped ? *old->find("modifiers") : *old);
            for (const auto& change : changes) {
                auto entry = change.fixed;
                entry.set("amount", Tag::double_(change.amount(d, false)));
                const auto n = static_cast<int>(change.slots.size());
                entry.set("slot", Tag::string(change.slots[n == 1 ? 0 : d.random.next_int(n)]));
                std::erase_if(list, [&](const Tag& other) {
                    return *other.find("type") == *entry.find("type") && *other.find("id") == *entry.find("id");
                });
                list.push_back(std::move(entry));
            }
            auto value = list_from(list);
            if (wrapped) {
                auto outer = Tag::compound();
                outer.set("modifiers", std::move(value));
                if (shown && !replace) outer.set("show_in_tooltip", *shown);
                value = std::move(outer);
            }
            save_component(*parts, s.item, "attribute_modifiers", value);
        };
    }
    if (kind == "set_banner_pattern") {
        fields(node, {"function", "conditions", "patterns", "append"});
        (void)field(node, "append");
        std::vector<Tag> layers;
        for (const auto& v : array(field(node, "patterns"))) {
            fields(v, {"pattern", "color"});
            auto& layer = layers.emplace_back(Tag::compound());
            layer.set("pattern", Tag::string(key(field(v, "pattern"))));
            layer.set("color", Tag::string(words(field(v, "color"))));
        }
        return [parts, layers = std::move(layers), append = flag(node, "append")](Draw&, Draft& s) {
            auto list = append ? list_of(saved_component(*parts, s.item, "banner_patterns")) : std::vector<Tag>{};
            list.insert(list.end(), layers.begin(), layers.end());
            save_component(*parts, s.item, "banner_patterns", list_from(list));
        };
    }
    if (kind == "set_book_cover") {
        fields(node, {"function", "conditions", "title", "author", "generation"});
        std::optional<Filterable<std::string>> title;
        std::optional<std::string> author;
        std::optional<int> generation;
        if (const auto* v = node.find("title")) title = filterable<std::string>(*v, words);
        if (const auto* v = node.find("author")) author = words(*v);
        if (const auto* v = node.find("generation")) {
            if (v->as_number() < 0 || v->as_number() > 3) invalid("book generation outside 0 to 3");
            generation = integer(*v, 0, 3);
        }
        return [parts, title, author, generation](Draw&, Draft& s) {
            Book book;
            // A book made here counts as resolved.
            if (const auto old = component_of(*parts, s.item, "written_book_content")) book = read_book(*old, true);
            else book.resolved = true;
            if (title) book.title = *title;
            if (author) book.author = *author;
            if (generation) book.generation = *generation;
            set_component(*parts, s.item, "written_book_content", write_book(book, true));
        };
    }
    if (kind == "set_written_book_pages" || kind == "set_writable_book_pages") {
        fields(node, {"function", "conditions", "pages", "mode", "offset", "size"});
        const bool written = kind == "set_written_book_pages";
        std::vector<Filterable<Tag>> pages;
        for (const auto& v : array(field(node, "pages")))
            pages.push_back(filterable<Tag>(v, [&](const Json& page) {
                return written ? plain_text(page, tables) : Tag::string(words(page));
            }));
        return [parts, written, pages = std::move(pages), join = splice(node)](Draw&, Draft& s) {
            const auto name = written ? "written_book_content" : "writable_book_content";
            Book book;
            if (const auto old = component_of(*parts, s.item, name)) book = read_book(*old, written);
            join.apply(book.pages, pages);
            set_component(*parts, s.item, name, write_book(book, written));
        };
    }
    if (kind == "set_custom_model_data") {
        fields(node, {"function", "conditions", "floats", "flags", "strings", "colors"});
        struct Lists {
            std::optional<Splice> floats, flags, strings, colors;
            std::vector<Number> numbers;
            std::vector<std::int32_t> dyes;
            std::vector<std::uint8_t> bits;
            std::vector<std::string> words;
        } lists;
        const auto read = [&](const char* name, std::optional<Splice>& join, auto value) {
            const auto* v = node.find(name);
            if (!v) return;
            fields(*v, {"values", "mode", "offset", "size"});
            join = splice(*v);
            for (const auto& entry : array(field(*v, "values"))) value(entry);
        };
        read("floats", lists.floats, [&](const Json& v) { lists.numbers.push_back(number(v, depth + 1)); });
        read("flags", lists.flags, [&](const Json& v) {
            require(v.kind() == Json::Kind::boolean);
            lists.bits.push_back(v.as_bool());
        });
        read("strings", lists.strings, [&](const Json& v) { lists.words.push_back(words(v)); });
        read("colors", lists.colors, [&](const Json& v) {
            if (v.kind() == Json::Kind::number) {
                lists.dyes.push_back(whole(v));
                return;
            }
            // Red, green and blue. How a fraction rounds was not observed.
            require(array(v).size() == 3);
            std::uint32_t color = 0xff;
            for (const auto& part : v.items()) color = color << 8 | (integer(part, 0, 1) ? 0xffu : 0u);
            lists.dyes.push_back(static_cast<std::int32_t>(color));
        });
        return [parts, lists = std::move(lists)](Draw& d, Draft& s) {
            std::vector<float> floats;
            std::vector<std::uint8_t> flags;
            std::vector<std::string> strings;
            std::vector<std::int32_t> colors;
            if (const auto old = component_of(*parts, s.item, "custom_model_data")) {
                Reader in(*old);
                for (auto n = read_count(in); n > 0; --n) floats.push_back(in.f32().value());
                for (auto n = read_count(in); n > 0; --n) flags.push_back(read_flag(in));
                for (auto n = read_count(in); n > 0; --n) strings.push_back(read_words(in));
                for (auto n = read_count(in); n > 0; --n) colors.push_back(in.i32().value());
            }
            if (lists.floats) {
                std::vector<float> values;
                for (const auto& n : lists.numbers) values.push_back(n(d, false));
                lists.floats->apply(floats, values);
            }
            if (lists.flags) lists.flags->apply(flags, lists.bits);
            if (lists.strings) lists.strings->apply(strings, lists.words);
            if (lists.colors) lists.colors->apply(colors, lists.dyes);
            Writer w;
            w.varint(static_cast<std::int32_t>(floats.size()));
            for (const auto v : floats) w.f32(v);
            w.varint(static_cast<std::int32_t>(flags.size()));
            for (const auto v : flags) w.boolean(v);
            w.varint(static_cast<std::int32_t>(strings.size()));
            for (const auto& v : strings) w.string(v);
            w.varint(static_cast<std::int32_t>(colors.size()));
            for (const auto v : colors) w.i32(v);
            set_component(*parts, s.item, "custom_model_data", w.take());
        };
    }
    if (kind == "set_fireworks") {
        fields(node, {"function", "conditions", "explosions", "flight_duration"});
        std::optional<Splice> join;
        std::vector<Tag> stars;
        if (const auto* v = node.find("explosions")) {
            fields(*v, {"values", "mode", "offset", "size"});
            join = splice(*v);
            for (const auto& entry : array(field(*v, "values"))) stars.push_back(star(*parts, entry));
        }
        std::optional<std::int8_t> flight;
        // Only the low byte is kept.
        if (const auto* v = node.find("flight_duration")) flight = static_cast<std::int8_t>(whole(*v));
        return [parts, join, stars = std::move(stars), flight](Draw&, Draft& s) {
            auto rocket = saved_component(*parts, s.item, "fireworks").value_or(Tag::compound());
            std::vector<Tag> list;
            if (const auto* old = rocket.find("explosions")) list = old->items();
            if (join) join->apply(list, stars);
            auto out = Tag::compound();
            const auto* duration = rocket.find("flight_duration");
            if (const auto n = flight ? *flight : duration ? duration->integer() : 0)
                out.set("flight_duration", Tag::byte(static_cast<std::int8_t>(n)));
            if (!list.empty()) out.set("explosions", list_from(list));
            save_component(*parts, s.item, "fireworks", out);
        };
    }
    if (kind == "set_firework_explosion") {
        fields(node, {"function", "conditions", "shape", "colors", "fade_colors", "trail", "twinkle"});
        auto changes = Tag::compound();
        if (const auto* v = node.find("shape")) changes.set("shape", Tag::string(words(*v)));
        for (auto name : {"colors", "fade_colors"})
            if (const auto* v = node.find(name)) changes.set(name, color_list(*parts, *v));
        if (node.find("trail")) changes.set("has_trail", Tag::boolean(flag(node, "trail")));
        if (node.find("twinkle")) changes.set("has_twinkle", Tag::boolean(flag(node, "twinkle")));
        return [parts, changes = std::move(changes)](Draw&, Draft& s) {
            auto star = Tag::compound();
            star.set("shape", Tag::string("small_ball"));
            if (auto old = saved_component(*parts, s.item, "firework_explosion")) star = std::move(*old);
            save_component(*parts, s.item, "firework_explosion", merged(std::move(star), changes));
        };
    }
    if (kind == "toggle_tooltips") {
        fields(node, {"function", "conditions", "toggles"});
        const auto& toggles = field(node, "toggles");
        require(toggles.kind() == Json::Kind::object);
        std::vector<std::pair<std::string, bool>> shown;
        for (const auto& [name, value] : toggles.members()) {
            require(value.kind() == Json::Kind::boolean);
            shown.emplace_back(component_key(*parts, name), value.as_bool());
            // 1.21.4 keeps the flag in the components that have one.
            static constexpr std::string_view flagged[]{"attribute_modifiers", "can_break", "can_place_on", "dyed_color",
                "enchantments", "jukebox_playable", "stored_enchantments", "trim", "unbreakable"};
            if (!modern(*parts) && !std::ranges::contains(flagged, shown.back().first))
                invalid("component has no tooltip flag in this version");
        }
        return [parts, shown = std::move(shown)](Draw&, Draft& s) {
            if (!modern(*parts)) {
                for (const auto& [name, show] : shown) {
                    auto value = component_of(*parts, s.item, name);
                    if (!value) continue;
                    require(!value->empty());
                    value->back() = std::byte{show};
                    set_component(*parts, s.item, name, std::move(value));
                }
                return;
            }
            const auto old = component_of(*parts, s.item, "tooltip_display");
            require(old.has_value());
            Reader in(*old);
            const bool hide = read_flag(in);
            std::vector<std::int32_t> hidden;
            for (auto n = read_count(in); n > 0; --n) hidden.push_back(in.varint().value());
            for (const auto& [name, show] : shown) {
                const std::int32_t type = *parts->codec.type_id(name);
                if (show) std::erase(hidden, type);
                else if (!std::ranges::contains(hidden, type)) hidden.push_back(type);
            }
            Writer w;
            w.boolean(hide).varint(static_cast<std::int32_t>(hidden.size()));
            for (const auto type : hidden) w.varint(type);
            set_component(*parts, s.item, "tooltip_display", w.take());
        };
    }
    if (kind == "set_loot_table") {
        fields(node, {"function", "conditions", "type", "name", "seed"});
        (void)key(field(node, "type"));
        auto loot = Tag::compound();
        loot.set("loot_table", Tag::string(key(field(node, "name"))));
        if (const auto* v = node.find("seed")) {
            require(v->kind() == Json::Kind::number && std::abs(v->as_number()) <= 0x1p53 &&
                    std::trunc(v->as_number()) == v->as_number());
            if (v->as_number() != 0) loot.set("seed", Tag::long_(static_cast<std::int64_t>(v->as_number())));
        }
        return [parts, loot = std::move(loot)](Draw&, Draft& s) { save_component(*parts, s.item, "container_loot", loot); };
    }
    if (kind == "set_contents") {
        fields(node, {"function", "conditions", "component", "entries"});
        std::vector<Entry> entries;
        for (const auto& v : array(field(node, "entries"))) entries.push_back(entry(v, depth + 1));
        return [parts, entries = std::move(entries), contents = Contents(node)](Draw& d, Draft& s) {
            std::vector<Draft> drafts;
            for (const auto& e : entries) expand_all(d, e, drafts);
            std::vector<ItemStack> stacks;
            for (auto& [stack, count] : drafts) {
                const int limit = items::max_stack(stack);
                require(limit > 0);
                for (; count > 0; count -= stack.count) {
                    require(stacks.size() < 4096);
                    stack.count = static_cast<std::uint8_t>(std::min(count, limit));
                    stacks.push_back(stack);
                }
            }
            if (contents.bundle) stacks = gameplay::bundles::filled(d.data, stacks);
            require(contents.charged || stacks.size() <= 256);
            contents.write(d, *parts, s.item, stacks);
        };
    }
    if (kind == "modify_contents") {
        fields(node, {"function", "conditions", "component", "modifier"});
        return [parts, change = modifier(field(node, "modifier"), depth + 1), contents = Contents(node)](Draw& d, Draft& s) {
            if (!component_of(*parts, s.item, contents.key)) return;
            auto stacks = contents.read(d.data, s.item.components);
            for (auto& stack : stacks) {
                if (stack.empty()) continue;
                Draft draft{stack, stack.count};
                change(d, draft);
                // What becomes of a larger stack was not observed.
                require(draft.count <= items::max_stack(draft.item));
                stack = draft.count > 0 ? std::move(draft.item) : ItemStack{};
                stack.count = static_cast<std::uint8_t>(std::max(draft.count, 0));
            }
            if (contents.bundle) stacks = gameplay::bundles::filled(d.data, stacks);
            else if (contents.charged) std::erase_if(stacks, &ItemStack::empty);
            contents.write(d, *parts, s.item, stacks);
        };
    }
    if (kind == "set_components") {
        fields(node, {"function", "conditions", "components"});
        const auto& components = field(node, "components");
        return [parts, changes = component_changes(components)](Draw&, Draft& s) { (void)change_components(*parts, s.item, changes); };
    }
    return copy(node, kind, depth);
}

} // namespace circuit::server::rewards
