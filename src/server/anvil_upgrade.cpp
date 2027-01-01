// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_upgrade.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/protocol/nbt_list.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace circuit::server::anvil::upgrade {
namespace {
using auth::Json;
using protocol::nbt::Tag;
using protocol::nbt::TagType;

// A compound that is being rewritten. Untouched fields keep their place.
class Fields {
public:
    explicit Fields(const Tag& source) {
        for (std::size_t i = 0; i < source.keys().size(); ++i) rows_.emplace_back(source.keys()[i], source.items()[i]);
    }
    [[nodiscard]] Tag* find(std::string_view key) {
        for (auto& [name, value] : rows_)
            if (name == key) return &value;
        return nullptr;
    }
    std::optional<Tag> take(std::string_view key) {
        for (auto at = rows_.begin(); at != rows_.end(); ++at)
            if (at->first == key) {
                auto value = std::move(at->second);
                rows_.erase(at);
                return value;
            }
        return {};
    }
    void put(std::string key, Tag value) {
        if (auto* old = find(key)) *old = std::move(value);
        else rows_.emplace_back(std::move(key), std::move(value));
    }
    void rename(std::string_view from, std::string to) {
        if (auto value = take(from)) put(std::move(to), std::move(*value));
    }
    // Rewrites a field in its place.
    template <class F> void edit(std::string_view key, F&& change) {
        if (auto* value = find(key)) *value = change(*value);
    }
    [[nodiscard]] Tag tag() && {
        auto out = Tag::compound();
        for (auto& [name, value] : rows_) out.set(std::move(name), std::move(value));
        return out;
    }

private:
    std::vector<std::pair<std::string, Tag>> rows_;
};

[[nodiscard]] bool compound(const Tag* tag) { return tag && tag->type() == TagType::compound; }
[[nodiscard]] bool number(const Tag* tag) { return tag && tag->type() >= TagType::byte_ && tag->type() <= TagType::double_; }
[[nodiscard]] bool whole(const Tag* tag) { return tag && tag->type() >= TagType::byte_ && tag->type() <= TagType::long_; }

template <class F> Tag each(const Tag& list, F&& change) {
    if (list.type() != TagType::list || list.items().empty()) return list;
    std::vector<Tag> values;
    for (const auto& value : list.items()) values.push_back(change(value));
    return protocol::nbt::list_elements(std::move(values));
}

// ---- Text ----

Tag component(const Json& json);

Tag plain(const Json& json) {
    switch (json.kind()) {
    case Json::Kind::boolean: return Tag::boolean(json.as_bool());
    case Json::Kind::number: {
        const double v = json.as_number();
        // The smallest type that holds the number.
        if (v == std::trunc(v) && std::abs(v) <= 2147483647.) {
            const auto n = static_cast<std::int32_t>(v);
            if (n >= -128 && n <= 127) return Tag::byte(static_cast<std::int8_t>(n));
            if (n >= -32768 && n <= 32767) return Tag::short_(static_cast<std::int16_t>(n));
            return Tag::int_(n);
        }
        return Tag::double_(v);
    }
    case Json::Kind::string: return Tag::string(json.as_string());
    case Json::Kind::array: {
        std::vector<Tag> values;
        for (const auto& value : json.items()) values.push_back(component(value));
        return protocol::nbt::list_elements(std::move(values));
    }
    default: return component(json);
    }
}

// A value without the special meaning that a component gives its fields.
Tag literal(const Json& json) {
    if (json.kind() == Json::Kind::number && json.as_number() == std::trunc(json.as_number()) && std::abs(json.as_number()) <= 2147483647.)
        return Tag::int_(static_cast<std::int32_t>(json.as_number()));
    if (json.kind() == Json::Kind::array) {
        std::vector<Tag> values;
        for (const auto& value : json.items()) values.push_back(literal(value));
        return protocol::nbt::list_elements(std::move(values));
    }
    if (json.kind() != Json::Kind::object) return plain(json);
    auto out = Tag::compound();
    for (const auto& [key, value] : json.members()) out.set(key, literal(value));
    return out;
}

std::optional<Tag> click_event(const Json& json) {
    const auto* action = json.string("action");
    const auto* value = json.find("value");
    if (!action || !value) return {};
    auto out = Tag::compound();
    out.set("action", Tag::string(*action));
    if (*action == "open_url") out.set("url", plain(*value));
    else if (*action == "run_command" || *action == "suggest_command") out.set("command", plain(*value));
    else if (*action == "change_page") {
        const auto* page = json.string("value");
        int number{};
        if (page)
            for (const char c : *page) {
                if (c < '0' || c > '9' || number > 100'000'000) return {};
                number = number * 10 + (c - '0');
            }
        else if (value->kind() == Json::Kind::number) number = static_cast<int>(value->as_number());
        out.set("page", Tag::int_(number));
    } else out.set("value", plain(*value));
    return out;
}

std::optional<Tag> hover_event(const Json& json) {
    const auto* action = json.string("action");
    const auto* contents = json.find("contents");
    if (!contents) contents = json.find("value");
    if (!action || !contents) return {};
    auto out = Tag::compound();
    out.set("action", Tag::string(*action));
    if (*action == "show_item") {
        if (contents->kind() == Json::Kind::string) out.set("id", Tag::string(contents->as_string()));
        else if (contents->kind() == Json::Kind::object) {
            const auto stack = item(literal(*contents));
            for (std::size_t i = 0; i < stack.keys().size(); ++i) out.set(stack.keys()[i], stack.items()[i]);
        }
    } else if (*action == "show_entity") {
        if (const auto* type = contents->find("type")) out.set("id", plain(*type));
        if (const auto* id = contents->find("id")) {
            std::vector<std::int32_t> words;
            if (id->kind() == Json::Kind::array)
                for (const auto& word : id->items())
                    if (word.kind() == Json::Kind::number) words.push_back(static_cast<std::int32_t>(word.as_number()));
            out.set("uuid", words.size() == 4 ? Tag::int_array(std::move(words)) : literal(*id));
        }
        if (const auto* name = contents->find("name")) out.set("name", component(*name));
    } else out.set("value", component(*contents));
    return out;
}

Tag component(const Json& json) {
    if (json.kind() != Json::Kind::object) return plain(json);
    auto out = Tag::compound();
    for (const auto& [key, value] : json.members()) {
        if (key == "clickEvent") {
            if (auto event = click_event(value)) out.set("click_event", std::move(*event));
        } else if (key == "hoverEvent") {
            if (auto event = hover_event(value)) out.set("hover_event", std::move(*event));
        } else out.set(key, component(value));
    }
    return out;
}

// ---- Items ----

Tag items(const Tag& list) {
    return each(list, [](const Tag& stack) { return stack.type() == TagType::compound ? item(stack) : stack; });
}

Tag texts(const Tag& list) {
    return each(list, [](const Tag& value) { return text(value); });
}

// A list of pages or messages whose entries are a text or a pair of a text and its filtered form.
Tag pages(const Tag& list) {
    return each(list, [](const Tag& page) {
        if (page.type() != TagType::compound) return text(page);
        Fields out(page);
        out.edit("raw", text);
        out.edit("filtered", text);
        return std::move(out).tag();
    });
}

// The entity of a spawner or an egg can name no kind. Its parts are rewritten all the same.
Tag entity_data(const Tag& saved) { return saved.type() == TagType::compound ? entity(saved) : saved; }

// A hidden or empty holder becomes its contents: {levels:{...},show_in_tooltip:0b} is {...}. Returns whether the old
// one was hidden.
bool unhide(Fields& holder) {
    const auto shown = holder.take("show_in_tooltip");
    return whole(shown ? &*shown : nullptr) && shown->integer() == 0;
}

void keep(Fields& out, std::string_view field, Tag left) {
    if (left.keys().empty()) out.take(field);
    else out.put(std::string(field), std::move(left));
}

// The look of a fish or an axolotl leaves the data of its bucket for components of its own.
void bucket(Fields& out, std::string_view id) {
    auto* data = out.find("minecraft:bucket_entity_data");
    if (!compound(data)) return;
    Fields parts(*data);
    if (id == "minecraft:axolotl_bucket") {
        constexpr std::array<std::string_view, 5> names{"lucy", "wild", "gold", "cyan", "blue"};
        if (const auto variant = parts.take("Variant"); number(variant ? &*variant : nullptr)) {
            const auto n = variant->integer();
            out.put("minecraft:axolotl/variant", Tag::string(std::string(names[n >= 0 && n < 5 ? static_cast<std::size_t>(n) : 0])));
        }
    } else if (id == "minecraft:salmon_bucket") {
        if (auto size = parts.take("type")) out.put("minecraft:salmon/size", std::move(*size));
    } else if (id == "minecraft:tropical_fish_bucket") {
        constexpr std::array<std::array<std::string_view, 6>, 2> patterns{
            {{"kob", "sunstreak", "snooper", "dasher", "brinely", "spotty"}, {"flopper", "stripey", "glitter", "blockfish", "betty", "clayfish"}}};
        constexpr std::array<std::string_view, 16> dyes{"white", "orange", "magenta", "light_blue", "yellow", "lime", "pink", "gray",
                                                        "light_gray", "cyan", "purple", "blue", "brown", "green", "red", "black"};
        if (const auto variant = parts.take("BucketVariantTag"); number(variant ? &*variant : nullptr)) {
            const auto bits = static_cast<std::uint32_t>(variant->integer());
            const auto size = bits & 255, pattern = bits >> 8 & 255, base = bits >> 16 & 255, over = bits >> 24;
            const auto dye = [&](std::uint32_t n) { return Tag::string(std::string(dyes[n < 16 ? n : 0])); };
            out.put("minecraft:tropical_fish/pattern", Tag::string(std::string(size < 2 && pattern < 6 ? patterns[size][pattern] : "kob")));
            out.put("minecraft:tropical_fish/base_color", dye(base));
            out.put("minecraft:tropical_fish/pattern_color", dye(over));
        }
    }
    keep(out, "minecraft:bucket_entity_data", std::move(parts).tag());
}

Tag components(const Tag& saved, std::string_view id) {
    if (saved.type() != TagType::compound) return saved;
    Fields out(saved);
    std::vector<std::string> hidden;
    const auto inner = [&](std::string_view name, std::string_view field) {
        auto* value = out.find(name);
        if (!compound(value)) return;
        Fields parts(*value);
        if (unhide(parts)) hidden.emplace_back(name);
        if (field.empty()) *value = std::move(parts).tag();
        else if (auto contents = parts.take(field)) *value = std::move(*contents);
        else if (std::move(parts).tag().keys().empty()) *value = Tag::compound();
    };
    for (const auto* name : {"minecraft:custom_name", "minecraft:item_name"}) out.edit(name, text);
    out.edit("minecraft:lore", texts);
    for (const auto* name : {"minecraft:enchantments", "minecraft:stored_enchantments"}) inner(name, "levels");
    inner("minecraft:attribute_modifiers", "modifiers");
    for (const auto* name : {"minecraft:can_break", "minecraft:can_place_on"}) {
        auto* value = out.find(name);
        if (!compound(value)) continue;
        if (value->find("predicates")) inner(name, "predicates");
        else inner(name, "");
        // A single predicate stands alone.
        if (value->type() == TagType::list && value->items().size() == 1) *value = Tag(value->items().front());
    }
    inner("minecraft:dyed_color", "rgb");
    inner("minecraft:jukebox_playable", "song");
    for (const auto* name : {"minecraft:unbreakable", "minecraft:trim"}) inner(name, "");
    // The picture is a component of its own before the hidden ones are named.
    if (id == "minecraft:painting")
        if (auto* data = out.find("minecraft:entity_data"); compound(data)) {
            Fields parts(*data);
            if (auto variant = parts.take("variant")) out.put("minecraft:painting/variant", std::move(*variant));
            parts.take("id");
            keep(out, "minecraft:entity_data", std::move(parts).tag());
        }
    const auto additional = out.take("minecraft:hide_additional_tooltip");
    const auto everything = out.take("minecraft:hide_tooltip");
    if (additional)
        for (const auto* name : {"minecraft:banner_patterns", "minecraft:bees", "minecraft:block_entity_data",
                                 "minecraft:block_state", "minecraft:bundle_contents", "minecraft:charged_projectiles",
                                 "minecraft:container", "minecraft:container_loot", "minecraft:firework_explosion",
                                 "minecraft:fireworks", "minecraft:instrument", "minecraft:map_id", "minecraft:painting/variant",
                                 "minecraft:pot_decorations", "minecraft:potion_contents", "minecraft:tropical_fish/pattern",
                                 "minecraft:written_book_content"})
            if (out.find(name)) hidden.emplace_back(name);
    if (everything || !hidden.empty()) {
        auto display = Tag::compound();
        if (everything) display.set("hide_tooltip", Tag::boolean(true));
        if (!hidden.empty()) {
            auto names = Tag::list(TagType::string);
            for (auto& name : hidden) names.push(Tag::string(std::move(name)));
            display.set("hidden_components", std::move(names));
        }
        out.put("minecraft:tooltip_display", std::move(display));
    }
    out.edit("minecraft:written_book_content", [](const Tag& book) {
        if (book.type() != TagType::compound) return book;
        Fields parts(book);
        parts.edit("pages", pages);
        return std::move(parts).tag();
    });
    out.edit("minecraft:container", [](const Tag& list) {
        return each(list, [](const Tag& slot) {
            if (slot.type() != TagType::compound) return slot;
            Fields parts(slot);
            parts.edit("item", item);
            return std::move(parts).tag();
        });
    });
    for (const auto* name : {"minecraft:bundle_contents", "minecraft:charged_projectiles"}) out.edit(name, items);
    out.edit("minecraft:use_remainder", item);
    out.edit("minecraft:entity_data", entity_data);
    out.edit("minecraft:block_entity_data", [](const Tag& data) { return data.type() == TagType::compound ? block_entity(data) : data; });
    out.edit("minecraft:bees", [](const Tag& list) {
        return each(list, [](const Tag& bee) {
            if (bee.type() != TagType::compound) return bee;
            Fields parts(bee);
            parts.edit("entity_data", entity_data);
            return std::move(parts).tag();
        });
    });
    if (id.ends_with("_bucket")) bucket(out, id);
    return std::move(out).tag();
}

// ---- Entities ----

constexpr std::array<std::string_view, 4> armor{"feet", "legs", "chest", "head"};
constexpr std::array<std::string_view, 2> hands{"mainhand", "offhand"};
constexpr float usual_chance = .085F;

void equipment(Fields& out) {
    auto worn = Tag::compound(), chances = Tag::compound();
    const auto wear = [&](std::string_view slot, const Tag& stack) {
        if (stack.type() == TagType::compound && !stack.keys().empty()) worn.set(std::string(slot), item(stack));
    };
    const auto drop = [&](std::string_view slot, const Tag& chance) {
        if (number(&chance) && static_cast<float>(chance.real()) != usual_chance) chances.set(std::string(slot), chance);
    };
    const auto spread = [&](std::string_view field, std::span<const std::string_view> slots, auto&& put) {
        const auto list = out.take(field);
        if (!list || list->type() != TagType::list) return;
        for (std::size_t i = 0; i < std::min(slots.size(), list->items().size()); ++i) put(slots[i], list->items()[i]);
    };
    spread("ArmorItems", armor, wear);
    spread("HandItems", hands, wear);
    if (const auto stack = out.take("body_armor_item")) wear("body", *stack);
    const auto saddle = out.take("SaddleItem");
    if (saddle) wear("saddle", *saddle);
    if (worn.find("saddle")) chances.set("saddle", Tag::float_(2.F)); // it always drops
    spread("ArmorDropChances", armor, drop);
    spread("HandDropChances", hands, drop);
    if (const auto chance = out.take("body_armor_drop_chance")) drop("body", *chance);
    if (const auto flag = out.take("Saddle"); whole(flag ? &*flag : nullptr) && flag->integer()) {
        auto stack = Tag::compound();
        stack.set("id", Tag::string("minecraft:saddle"));
        stack.set("count", Tag::int_(1));
        worn.set("saddle", std::move(stack));
        chances.set("saddle", Tag::float_(2.F));
    }
    if (!worn.keys().empty()) out.put("equipment", std::move(worn));
    if (!chances.keys().empty()) out.put("drop_chances", std::move(chances));
}

// Three numbers become one position.
void position(Fields& out, std::string_view prefix, std::array<std::string_view, 3> axes, std::string to) {
    std::vector<std::int32_t> at;
    for (const auto axis : axes) {
        const auto value = out.take(std::string(prefix) + std::string(axis));
        if (value && number(&*value)) at.push_back(static_cast<std::int32_t>(value->integer()));
    }
    if (at.size() == 3) out.put(std::move(to), Tag::int_array(std::move(at)));
}
constexpr std::array<std::string_view, 3> capitals{"X", "Y", "Z"};

void flag_item(Fields& out, std::string_view field) { out.edit(field, [](const Tag& stack) {
    return stack.type() == TagType::compound && !stack.keys().empty() ? item(stack) : stack;
}); }

Tag offers(const Tag& saved) {
    if (saved.type() != TagType::compound) return saved;
    Fields out(saved);
    out.edit("Recipes", [](const Tag& list) {
        return each(list, [](const Tag& offer) {
            if (offer.type() != TagType::compound) return offer;
            Fields parts(offer);
            for (const auto* name : {"buy", "buyB", "sell"}) flag_item(parts, name);
            return std::move(parts).tag();
        });
    });
    return std::move(out).tag();
}

Tag spawn_data(const Tag& saved) {
    if (saved.type() != TagType::compound) return saved;
    Fields out(saved);
    out.edit("entity", entity_data);
    return std::move(out).tag();
}

Tag spawn_choices(const Tag& list) {
    return each(list, [](const Tag& choice) {
        if (choice.type() != TagType::compound) return choice;
        Fields out(choice);
        out.edit("data", spawn_data);
        return std::move(out).tag();
    });
}

void spawner(Fields& out) {
    out.edit("SpawnData", spawn_data);
    out.edit("SpawnPotentials", spawn_choices);
}

Tag sign_text(const Tag& saved) {
    if (saved.type() != TagType::compound) return saved;
    Fields out(saved);
    out.edit("messages", texts);
    out.edit("filtered_messages", texts);
    return std::move(out).tag();
}

std::string_view name_of(const Tag& saved) {
    const auto* id = saved.find("id");
    return id && id->type() == TagType::string ? std::string_view(id->text()) : std::string_view();
}

std::string_view local(std::string_view id) {
    return id.starts_with("minecraft:") ? id.substr(10) : id;
}
} // namespace

Tag text(const Tag& json) {
    if (json.type() != TagType::string) return json;
    const auto parsed = Json::parse(json.text());
    return parsed ? component(*parsed) : json;
}

// Commands may leave the namespace out.
void full_name(Fields& out) {
    out.edit("id", [](const Tag& id) {
        if (id.type() != TagType::string || id.text().empty() || id.text().contains(':')) return id;
        return Tag::string("minecraft:" + std::string(id.text()));
    });
}

// The state of a creaking heart was a flag (official 1.21.8).
Tag block_state(const Tag& saved) {
    if (saved.type() != TagType::compound) return saved;
    const auto* name = saved.find("Name");
    if (!name || name->type() != TagType::string || local(name->text()) != "creaking_heart") return saved;
    Fields out(saved);
    out.edit("Properties", [](const Tag& held) {
        if (held.type() != TagType::compound) return held;
        Fields parts(held);
        if (const auto active = parts.take("active"); active && active->type() == TagType::string)
            parts.put("creaking_heart_state", Tag::string(active->text() == "true" ? "awake" : "uprooted"));
        return std::move(parts).tag();
    });
    return std::move(out).tag();
}

Tag section(const Tag& saved) {
    if (saved.type() != TagType::compound) return saved;
    Fields out(saved);
    out.edit("block_states", [](const Tag& cells) {
        if (cells.type() != TagType::compound) return cells;
        Fields parts(cells);
        parts.edit("palette", [](const Tag& list) { return each(list, block_state); });
        return std::move(parts).tag();
    });
    return std::move(out).tag();
}

Tag item(const Tag& stack) {
    if (stack.type() != TagType::compound) return stack;
    Fields out(stack);
    full_name(out);
    const auto id = std::string(name_of(stack));
    out.edit("components", [&](const Tag& saved) { return components(saved, id); });
    if (const auto* kept = out.find("components"); compound(kept) && kept->keys().empty()) out.take("components");
    return std::move(out).tag();
}

Tag entity(const Tag& saved) {
    if (saved.type() != TagType::compound) return saved;
    Fields out(saved);
    full_name(out);
    const auto kind = std::string(local(name_of(saved)));
    if (const auto fallen = out.take("FallDistance")) out.put("fall_distance", Tag::double_(fallen->real()));
    out.edit("CustomName", text);
    out.edit("Passengers", [](const Tag& list) { return each(list, [](const Tag& rider) { return entity(rider); }); });
    equipment(out);
    for (const auto* name : {"Items", "Inventory"}) out.edit(name, items);
    for (const auto* name : {"Item", "item", "weapon", "FireworksItem"}) flag_item(out, name);
    out.edit("Offers", offers);
    if (kind == "item_frame" || kind == "glow_item_frame" || kind == "painting" || kind == "leash_knot")
        position(out, "Tile", capitals, "block_pos");
    if (kind == "villager" || saved.find("SleepingX")) position(out, "Sleeping", capitals, "sleeping_pos");
    if (kind == "turtle") {
        position(out, "HomePos", capitals, "home_pos");
        for (const auto axis : capitals) out.take("TravelPos" + std::string(axis));
        out.rename("HasEgg", "has_egg");
    } else if (kind == "dolphin") {
        for (const auto axis : capitals) out.take("TreasurePos" + std::string(axis));
    } else if (kind == "vex") {
        position(out, "Bound", capitals, "bound_pos");
        out.rename("LifeTicks", "life_ticks");
    } else if (kind == "phantom") {
        position(out, "A", capitals, "anchor_pos");
        out.rename("Size", "size");
    } else if (kind == "area_effect_cloud") {
        out.rename("Particle", "custom_particle");
    } else if (kind == "block_display") {
        out.edit("block_state", block_state);
    } else if (kind == "text_display") {
        out.edit("text", text);
    } else if (kind == "command_block_minecart") {
        out.edit("LastOutput", text);
    } else if (kind == "spawner_minecart") {
        spawner(out);
    } else if (kind == "falling_block") {
        out.edit("TileEntityData", [](const Tag& data) { return block_entity(data); });
    } else if (kind == "potion") {
        const auto* stack = out.find("Item");
        const bool lingering = compound(stack) && local(name_of(*stack)) == "lingering_potion";
        out.put("id", Tag::string(lingering ? "minecraft:lingering_potion" : "minecraft:splash_potion"));
    }
    return std::move(out).tag();
}

Tag block_entity(const Tag& saved) {
    if (saved.type() != TagType::compound) return saved;
    Fields out(saved);
    full_name(out);
    const auto kind = std::string(local(name_of(saved)));
    out.edit("CustomName", text);
    out.edit("custom_name", text);
    out.edit("LastOutput", text);
    out.edit("Items", items);
    for (const auto* name : {"item", "RecordItem", "Book"}) flag_item(out, name);
    // Some items name their sign after the block. The upgrade does not know that kind and leaves its text.
    if (kind == "sign" || kind == "hanging_sign")
        for (const auto* name : {"front_text", "back_text"}) out.edit(name, sign_text);
    if (kind == "mob_spawner") spawner(out);
    if (kind == "vault")
        out.edit("config", [](const Tag& data) {
            if (data.type() != TagType::compound) return data;
            Fields parts(data);
            flag_item(parts, "key_item");
            return std::move(parts).tag();
        });
    // The creatures of its two configurations stay as they were (official 1.21.8).
    if (kind == "trial_spawner") out.edit("spawn_data", spawn_data);
    out.edit("bees", [](const Tag& list) {
        return each(list, [](const Tag& bee) {
            if (bee.type() != TagType::compound) return bee;
            Fields parts(bee);
            parts.edit("entity_data", entity_data);
            return std::move(parts).tag();
        });
    });
    out.edit("components", [](const Tag& kept) { return components(kept, {}); });
    return std::move(out).tag();
}

namespace {
// The areas that players keep loaded: one long for each column, or a ticket each.
Tag forced_areas(const Tag& saved) {
    Fields out(saved);
    const auto marks = out.take("Forced");
    if (!marks || marks->type() != TagType::long_array) return std::move(out).tag();
    auto tickets = Tag::list(TagType::compound);
    for (const auto mark : marks->array()) {
        const auto bits = static_cast<std::uint64_t>(mark);
        auto ticket = Tag::compound();
        ticket.set("type", Tag::string("minecraft:forced"));
        ticket.set("level", Tag::int_(31));
        ticket.set("chunk_pos", Tag::int_array({static_cast<std::int32_t>(bits), static_cast<std::int32_t>(bits >> 32)}));
        tickets.push(std::move(ticket));
    }
    if (!tickets.items().empty()) out.put("tickets", std::move(tickets));
    return std::move(out).tag();
}

Tag raids(const Tag& saved) {
    Fields out(saved);
    out.rename("NextAvailableID", "next_id");
    out.rename("Tick", "tick");
    out.rename("Raids", "raids");
    out.edit("raids", [](const Tag& list) {
        return each(list, [](const Tag& raid) {
            if (raid.type() != TagType::compound) return raid;
            Fields parts(raid);
            constexpr std::pair<std::string_view, std::string_view> names[]{
                {"Id", "id"}, {"Started", "started"}, {"Active", "active"}, {"TicksActive", "ticks_active"},
                {"BadOmenLevel", "raid_omen_level"}, {"GroupsSpawned", "groups_spawned"}, {"PreRaidTicks", "cooldown_ticks"},
                {"PostRaidTicks", "post_raid_ticks"}, {"TotalHealth", "total_health"}, {"NumGroups", "group_count"},
                {"Status", "status"}, {"HeroesOfTheVillage", "heroes_of_the_village"}};
            for (const auto& [old, now] : names) parts.rename(old, std::string(now));
            position(parts, "C", capitals, "center");
            return std::move(parts).tag();
        });
    });
    return std::move(out).tag();
}

Tag numbered(const Tag& saved, std::string_view field) {
    if (saved.type() != TagType::compound) return saved;
    Fields out(saved);
    out.edit(field, text);
    return std::move(out).tag();
}

Tag scoreboard(const Tag& saved) {
    Fields out(saved);
    const auto format = [](const Tag& shown) {
        const auto* type = shown.find("type");
        return type && type->text() == "minecraft:fixed" ? numbered(shown, "value") : shown;
    };
    out.edit("Objectives", [&](const Tag& list) {
        return each(list, [&](const Tag& entry) {
            if (entry.type() != TagType::compound) return entry;
            Fields parts(entry);
            parts.edit("DisplayName", text);
            parts.edit("format", format);
            return std::move(parts).tag();
        });
    });
    out.edit("PlayerScores", [&](const Tag& list) {
        return each(list, [&](const Tag& entry) {
            if (entry.type() != TagType::compound) return entry;
            Fields parts(entry);
            parts.edit("display", text);
            parts.edit("format", format);
            return std::move(parts).tag();
        });
    });
    out.edit("Teams", [](const Tag& list) {
        return each(list, [](const Tag& entry) {
            if (entry.type() != TagType::compound) return entry;
            Fields parts(entry);
            for (const auto* name : {"DisplayName", "MemberNamePrefix", "MemberNameSuffix"}) parts.edit(name, text);
            return std::move(parts).tag();
        });
    });
    return std::move(out).tag();
}

Tag level(const Tag& saved) {
    if (saved.type() != TagType::compound) return saved;
    Fields out(saved);
    out.edit("CustomBossEvents", [](const Tag& bars) {
        if (bars.type() != TagType::compound) return bars;
        Fields each_bar(bars);
        for (const auto& key : bars.keys()) each_bar.edit(key, [](const Tag& bar) { return numbered(bar, "Name"); });
        return std::move(each_bar).tag();
    });
    out.edit("Player", [](const Tag& body) { return raise(body, Record::player); });
    if (out.find("DataVersion")) out.put("DataVersion", Tag::int_(to));
    out.edit("Version", [](const Tag& release) {
        if (release.type() != TagType::compound) return release;
        Fields parts(release);
        parts.put("Id", Tag::int_(to));
        parts.put("Name", Tag::string("1.21.8"));
        return std::move(parts).tag();
    });
    return std::move(out).tag();
}
// The slots of worn items leave the inventory list.
void worn_by_player(Fields& out) {
    const auto list = out.take("Inventory");
    if (!list || list->type() != TagType::list) {
        if (list) out.put("Inventory", *list);
        return;
    }
    constexpr std::pair<int, std::string_view> slots[]{{100, "feet"}, {101, "legs"}, {102, "chest"}, {103, "head"}, {-106, "offhand"}};
    auto worn = Tag::compound();
    std::vector<Tag> rest;
    for (const auto& stack : list->items()) {
        const auto* slot = stack.find("Slot");
        const auto place = std::ranges::find(slots, slot && whole(slot) ? static_cast<int>(slot->integer()) : 0,
                                             &std::pair<int, std::string_view>::first);
        if (place == std::end(slots)) {
            rest.push_back(stack);
            continue;
        }
        Fields parts(stack);
        parts.take("Slot");
        worn.set(std::string(place->second), std::move(parts).tag());
    }
    out.put("Inventory", rest.empty() ? Tag::list(TagType::end) : protocol::nbt::list_elements(std::move(rest)));
    if (!worn.keys().empty()) out.put("equipment", std::move(worn));
}

void home(Fields& out) {
    auto point = Tag::compound();
    position(out, "Spawn", capitals, "respawn");
    if (auto at = out.take("respawn"); at && at->type() == TagType::int_array) point.set("pos", std::move(*at));
    for (const auto& [old, now] : {std::pair{"SpawnAngle", "angle"}, {"SpawnForced", "forced"}, {"SpawnDimension", "dimension"}})
        if (auto value = out.take(old)) point.set(now, std::move(*value));
    if (point.find("pos")) out.put("respawn", std::move(point));
    if (const auto entered = out.take("enteredNetherPosition"); entered && entered->type() == TagType::compound) {
        auto at = Tag::list(TagType::double_);
        for (const auto* axis : {"x", "y", "z"})
            if (const auto* value = entered->find(axis); number(value)) at.push(Tag::double_(value->real()));
        if (at.items().size() == 3) out.put("entered_nether_pos", std::move(at));
    }
}
} // namespace

Tag raise(const Tag& root, Record kind, std::string_view file) {
    if (root.type() != TagType::compound) return root;
    Fields out(root);
    const auto apply = [](auto&& change) {
        return [change](const Tag& data) { return data.type() == TagType::compound ? change(data) : data; };
    };
    switch (kind) {
    case Record::level: out.edit("Data", level); break;
    case Record::chunk:
        out.edit("sections", [](const Tag& list) { return each(list, section); });
        out.edit("block_entities", [](const Tag& list) { return each(list, block_entity); });
        out.edit("entities", [](const Tag& list) { return each(list, entity); });
        break;
    case Record::entities: out.edit("Entities", [](const Tag& list) { return each(list, entity); }); break;
    case Record::player: {
        out.edit("EnderItems", items);
        for (const auto* name : {"ShoulderEntityLeft", "ShoulderEntityRight"}) out.edit(name, entity_data);
        out.edit("ender_pearls", [](const Tag& list) { return each(list, entity_data); });
        out.edit("RootVehicle", [](const Tag& ridden) {
            if (ridden.type() != TagType::compound) return ridden;
            Fields parts(ridden);
            parts.edit("Entity", entity_data);
            return std::move(parts).tag();
        });
        Fields body(entity(std::move(out).tag()));
        worn_by_player(body);
        home(body);
        if (body.find("DataVersion")) body.put("DataVersion", Tag::int_(to));
        return std::move(body).tag();
    }
    case Record::saved_data:
        if (file.starts_with("chunks")) out.edit("data", apply(forced_areas));
        else if (file.starts_with("raids")) out.edit("data", apply(raids));
        else if (file.starts_with("scoreboard")) out.edit("data", apply(scoreboard));
        break;
    }
    if (out.find("DataVersion")) out.put("DataVersion", Tag::int_(to));
    return std::move(out).tag();
}

} // namespace circuit::server::anvil::upgrade
