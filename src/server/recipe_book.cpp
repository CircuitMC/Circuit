// SPDX-License-Identifier: AGPL-3.0-only
// The recipe book (client/recipes, both official servers; minecraft.wiki
// "Recipe book", "Recipe" and "Advancement/JSON format").
#include "recipe_book.hpp"
#include "recipe_compiler.hpp"
#include "item_text.hpp"
#include "registries.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/gameplay/effects.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/recipes.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/components.hpp>
#include <circuit/protocol/content.hpp>
#include <algorithm>
#include <chrono>
#include <circuit/contracts/command_storage.hpp>
#include <cmath>
#include <array>
#include <optional>
#include <string_view>

namespace circuit::server {
namespace {
using auth::Json;

std::string with_namespace(std::string_view id) {
    return id.find(':') == std::string_view::npos ? "minecraft:" + std::string(id) : std::string(id);
}

// The special recipes, whose behavior is code: none has a display but map
// extending, which no book shows (both official servers number it).
constexpr std::array<std::string_view, 12> special_types{
    "minecraft:crafting_special_armordye",     "minecraft:crafting_special_bannerduplicate", "minecraft:crafting_special_bookcloning",
    "minecraft:crafting_special_firework_rocket", "minecraft:crafting_special_firework_star",
    "minecraft:crafting_special_firework_star_fade", "minecraft:crafting_special_mapcloning",
    "minecraft:crafting_special_mapextending", "minecraft:crafting_special_repairitem",
    "minecraft:crafting_special_shielddecoration", "minecraft:crafting_special_tippedarrow", "minecraft:crafting_decorated_pot"};

// recipe_book_category ids (both protocols).
enum Category : std::int32_t {
    crafting_building_blocks, crafting_redstone, crafting_equipment, crafting_misc, furnace_food, furnace_blocks, furnace_misc,
    blast_furnace_blocks, blast_furnace_misc, smoker_food, stonecutter, smithing, campfire
};

struct Bad {};

// A resource's id: a client refuses other names.
std::string location(const Json& ref) {
    if (ref.kind() != Json::Kind::string) throw Bad{};
    auto id = with_namespace(ref.as_string());
    if (!contracts::valid_storage_id(id)) throw Bad{};
    return id;
}

// The tag that "#tag" names.
std::string tag_name(const Json& ref) {
    auto id = with_namespace(ref.as_string().substr(1));
    if (!contracts::valid_storage_id(id)) throw Bad{};
    return id;
}

class Reader {
public:
    Reader(const data::DataPacks& packs, const contracts::VersionBundle& bundle, const std::vector<RegistryEntries>& entries)
        : packs_(packs), tables_(protocol::ContentTables::for_protocol(bundle.protocol)),
          codec_(protocol::ComponentCodec::for_protocol(bundle.schema.component_schema)), protocol_(bundle.schema.component_schema),
          context_(component_context(bundle, entries)) {}

    [[nodiscard]] std::int32_t protocol() const noexcept { return protocol_; }
    const contracts::ItemStack* made{}; // the result of the current recipe when it has components

    std::uint16_t item(std::string_view name) const {
        const auto full = with_namespace(name);
        const auto id = tables_ && tables_->item_id(full) ? gameplay::items::by_name(full) : std::nullopt;
        if (!id) throw Bad{};
        return *id;
    }
    // The items of an item id, a tag ("#minecraft:planks") or a list of ids.
    std::vector<std::uint16_t> items(const Json& j) const {
        std::vector<std::uint16_t> out;
        if (j.kind() == Json::Kind::string && j.as_string().starts_with('#')) {
            const auto* tag = packs_.tag("item", j.as_string().substr(1));
            if (!tag) throw Bad{};
            for (const auto& n : *tag) out.push_back(item(n));
        } else if (j.kind() == Json::Kind::string) {
            out.push_back(item(j.as_string()));
        } else if (j.kind() == Json::Kind::array) {
            for (const auto& v : j.items())
                if (v.kind() == Json::Kind::string) out.push_back(item(v.as_string()));
                else throw Bad{};
        } else {
            throw Bad{};
        }
        return out;
    }
    // An ingredient as a slot shows it: a tag, else its items one by one.
    SlotDisplay ingredient(const Json* j) const {
        if (!j) throw Bad{};
        if (j->kind() == Json::Kind::string && j->as_string().starts_with('#'))
            return {.kind = SlotDisplay::Kind::tag, .tag = tag_name(*j)};
        // An item that leaves something in the grid shows it.
        SlotDisplay out{.kind = SlotDisplay::Kind::composite};
        for (const auto i : items(*j)) {
            SlotDisplay one{.kind = SlotDisplay::Kind::item, .item = i};
            if (const auto left = gameplay::recipes::remainder(i); !left.empty()) {
                auto& pair = out.parts.emplace_back();
                pair.kind = SlotDisplay::Kind::with_remainder;
                pair.parts = {one, {.kind = SlotDisplay::Kind::item_stack, .stack = left}};
            } else {
                out.parts.push_back(std::move(one));
            }
        }
        return out;
    }
    ItemSet requirement(const Json* j) const {
        if (j->kind() == Json::Kind::string && j->as_string().starts_with('#')) return {tag_name(*j), {}};
        return {{}, items(*j)};
    }
    // A result: a stack template ({"id", "count"}), or before 1.21.5 a
    // transmute's item id alone.
    SlotDisplay result(const Json* j) const {
        if (!j) throw Bad{};
        if (j->kind() == Json::Kind::string) return {.kind = SlotDisplay::Kind::item, .item = item(j->as_string())};
        const auto* id = j->string("id");
        if (!id) throw Bad{};
        SlotDisplay out{.kind = SlotDisplay::Kind::item_stack, .stack = {item(*id), 1}};
        // The compiler falls back to one in the same way.
        if (const auto* count = j->find("count"); count && count->kind() == Json::Kind::number && count->as_number() >= 1 && count->as_number() < 100)
            out.stack.count = static_cast<std::uint8_t>(count->as_number());
        // Of result components, suspicious stews' effects (the only ones the
        // official packs give) are shown; others are left out.
        if (const auto* components = j->find("components"); components && components->kind() == Json::Kind::object && codec_)
            for (const auto& [name, value] : components->members()) {
                const auto type = codec_->type_id(with_namespace(name));
                if (with_namespace(name) != "minecraft:suspicious_stew_effects" || !type || value.kind() != Json::Kind::array) continue;
                protocol::Writer w;
                w.varint(static_cast<std::int32_t>(value.items().size()));
                for (const auto& e : value.items()) {
                    const auto* id = e.string("id");
                    // Suspicious stews' results name effects by their registry id.
                    const auto effect = id ? gameplay::effects::id(with_namespace(*id)) : std::nullopt;
                    if (!effect) throw Bad{};
                    const auto* duration = e.find("duration");
                    w.varint(*effect)
                        .varint(duration && duration->kind() == Json::Kind::number ? static_cast<std::int32_t>(duration->as_number()) : 160);
                }
                const auto bytes = w.take();
                out.stack.components = contracts::ComponentPatch::make(protocol_, {{*type, {bytes.begin(), bytes.end()}}}, {}, {});
            }
        return out;
    }

    contracts::ItemStack icon(const Json* icon) const {
        auto stack = result(icon).stack;
        const auto* components = icon->find("components");
        if (!components || !codec_) return stack;
        if (components->kind() != Json::Kind::object) throw Bad{};
        using protocol::nbt::Tag;
        using protocol::nbt::TagType;
        std::vector<contracts::ComponentPatch::Added> added;
        for (const auto& [key, value] : components->members()) {
            const auto name = with_namespace(key);
            const auto type = codec_->type_id(name);
            if (!type) throw Bad{};
            protocol::Writer w;
            if (name == "minecraft:item_name" || name == "minecraft:custom_name") {
                // In a component table 1.21.4 writes text as a string of JSON.
                std::optional<Json> inner;
                if (protocol_ == 769) {
                    if (value.kind() != Json::Kind::string) throw Bad{};
                    auto parsed = Json::parse(value.as_string());
                    if (!parsed) throw Bad{};
                    inner = std::move(*parsed);
                }
                const auto text = item_metadata::pack_text(inner ? *inner : value, protocol_);
                if (!text) throw Bad{};
                protocol::nbt::write_network(w, *text);
            } else if (name == "minecraft:rarity") {
                static constexpr std::string_view choices[] = {"common", "uncommon", "rare", "epic"};
                if (value.kind() != Json::Kind::string) throw Bad{};
                const auto it = std::ranges::find(choices, value.as_string());
                if (it == std::end(choices)) throw Bad{};
                w.varint(static_cast<std::int32_t>(it - choices));
            } else if (name == "minecraft:tooltip_display") {
                if (value.kind() != Json::Kind::object) throw Bad{};
                const auto* hide = value.find("hide_tooltip");
                if (hide && hide->kind() != Json::Kind::boolean) throw Bad{};
                w.boolean(hide && hide->as_bool());
                const auto* hidden = value.find("hidden_components");
                if (hidden && hidden->kind() != Json::Kind::array) throw Bad{};
                w.varint(hidden ? static_cast<std::int32_t>(hidden->items().size()) : 0);
                if (hidden) for (const auto& part : hidden->items()) {
                    if (part.kind() != Json::Kind::string) throw Bad{};
                    const auto index = codec_->type_id(with_namespace(part.as_string()));
                    if (!index) throw Bad{};
                    w.varint(*index);
                }
            } else if (name == "minecraft:pot_decorations" || name == "minecraft:banner_patterns") {
                if (value.kind() != Json::Kind::array) throw Bad{};
                auto list = Tag::list(TagType::end);
                for (const auto& part : value.items()) {
                    if (name == "minecraft:pot_decorations") {
                        if (part.kind() != Json::Kind::string) throw Bad{};
                        list.push(Tag::string(location(part)));
                    } else {
                        const auto* pattern = part.string("pattern");
                        const auto* color = part.string("color");
                        if (!pattern || !color) throw Bad{};
                        auto layer = Tag::compound();
                        layer.set("pattern", Tag::string(location(*part.find("pattern"))));
                        if (color->size() > 32) throw Bad{};
                        layer.set("color", Tag::string(*color));
                        list.push(std::move(layer));
                    }
                }
                auto bytes = codec_->from_save(*type, list, context_);
                if (!bytes) throw Bad{};
                added.push_back({*type, std::move(*bytes)});
                continue;
            } else if (name == "minecraft:suspicious_stew_effects") {
                for (const auto& part : stack.components.added()) if (part.type == *type) added.push_back(part);
                continue;
            } else if (name != "minecraft:hide_additional_tooltip") continue;
            added.push_back({*type, w.take()});
        }
        stack.components = contracts::ComponentPatch::make(protocol_, std::move(added), {}, {});
        return stack;
    }

private:
    const data::DataPacks& packs_;
    const protocol::ContentTables* tables_;
    const protocol::ComponentCodec* codec_;
    std::int32_t protocol_;
    protocol::ComponentContext context_;
};

SlotDisplay station(std::string_view block) { return {.kind = SlotDisplay::Kind::item, .item = *gameplay::items::by_name(with_namespace(block))}; }

std::string category_of(const Json& j) {
    const auto* c = j.string("category");
    return c ? *c : "misc";
}

// A recipe's display, category and requirements; nullopt for a recipe
// without a display.
std::optional<BookRecipe> read_recipe(const Reader& r, const std::string& id, const Json& j, const std::vector<RegistryEntries>& registries) {
    const auto* t = j.string("type");
    if (!t) throw Bad{};
    const auto type = with_namespace(*t);
    BookRecipe out;
    out.id = id;
    if (const auto* n = j.find("show_notification"); n && n->kind() == Json::Kind::boolean) out.notification = n->as_bool();
    auto& d = out.display;
    const auto crafting = [&] {
        const auto c = category_of(j);
        out.category = c == "building" ? crafting_building_blocks : c == "redstone" ? crafting_redstone : c == "equipment" ? crafting_equipment : crafting_misc;
        d.station = station("crafting_table");
    };
    const auto require = [&](const Json* ingredient) { out.requirements.push_back(r.requirement(ingredient)); };
    if (type == "minecraft:crafting_special_mapextending") {
        out.in_book = false;
        return out;
    }
    if (std::ranges::find(special_types, type) != special_types.end()) return std::nullopt;
    if (type == "minecraft:crafting_shaped") {
        crafting();
        d.kind = RecipeDisplay::Kind::shaped;
        const auto* pattern = j.find("pattern");
        const auto* key = j.find("key");
        if (!pattern || !key || pattern->kind() != Json::Kind::array) throw Bad{};
        std::vector<std::string> grid;
        for (const auto& row : pattern->items()) grid.push_back(row.as_string());
        std::size_t x0 = 3, x1 = 0, y0 = 3, y1 = 0;
        for (std::size_t y = 0; y < grid.size(); ++y)
            for (std::size_t x = 0; x < grid[y].size(); ++x)
                if (grid[y][x] != ' ') x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
        if (x0 > x1) throw Bad{};
        d.width = static_cast<std::uint8_t>(x1 - x0 + 1);
        d.height = static_cast<std::uint8_t>(y1 - y0 + 1);
        for (std::size_t y = y0; y <= y1; ++y)
            for (std::size_t x = x0; x <= x1; ++x) {
                if (grid[y][x] == ' ') {
                    d.slots.push_back({});
                    continue;
                }
                const auto* ingredient = key->find(std::string(1, grid[y][x]));
                d.slots.push_back(r.ingredient(ingredient));
                require(ingredient);
            }
        d.result = r.made ? SlotDisplay{.kind = SlotDisplay::Kind::item_stack, .stack = *r.made} : r.result(j.find("result"));
    } else if (type == "minecraft:crafting_shapeless") {
        crafting();
        d.kind = RecipeDisplay::Kind::shapeless;
        const auto* ingredients = j.find("ingredients");
        if (!ingredients || ingredients->kind() != Json::Kind::array) throw Bad{};
        for (const auto& i : ingredients->items()) {
            d.slots.push_back(r.ingredient(&i));
            require(&i);
        }
        d.result = r.made ? SlotDisplay{.kind = SlotDisplay::Kind::item_stack, .stack = *r.made} : r.result(j.find("result"));
    } else if (type == "minecraft:crafting_transmute") {
        crafting();
        d.kind = RecipeDisplay::Kind::shapeless;
        for (const auto* part : {j.find("input"), j.find("material")}) {
            d.slots.push_back(r.ingredient(part));
            require(part);
        }
        d.result = r.made ? SlotDisplay{.kind = SlotDisplay::Kind::item_stack, .stack = *r.made} : r.result(j.find("result"));
    } else if (type == "minecraft:smelting" || type == "minecraft:blasting" || type == "minecraft:smoking" || type == "minecraft:campfire_cooking") {
        const auto c = category_of(j);
        d.kind = RecipeDisplay::Kind::furnace;
        if (type == "minecraft:smelting") {
            out.category = c == "food" ? furnace_food : c == "blocks" ? furnace_blocks : furnace_misc;
            d.station = station("furnace");
            d.duration = 200;
        } else if (type == "minecraft:blasting") {
            out.category = c == "blocks" ? blast_furnace_blocks : blast_furnace_misc;
            d.station = station("blast_furnace");
            d.duration = 100;
        } else if (type == "minecraft:smoking") {
            out.category = smoker_food;
            d.station = station("smoker");
            d.duration = 100;
        } else {
            out.category = campfire;
            d.station = station("campfire");
            d.duration = 100;
        }
        if (const auto* time = j.find("cookingtime"); time && time->kind() == Json::Kind::number) d.duration = static_cast<std::int32_t>(time->as_number());
        if (const auto* xp = j.find("experience"); xp && xp->kind() == Json::Kind::number) d.experience = static_cast<float>(xp->as_number());
        const auto* ingredient = j.find("ingredient");
        d.slots.push_back(r.ingredient(ingredient));
        require(ingredient);
        d.result = r.made ? SlotDisplay{.kind = SlotDisplay::Kind::item_stack, .stack = *r.made} : r.result(j.find("result"));
    } else if (type == "minecraft:stonecutting") {
        out.category = stonecutter;
        d.kind = RecipeDisplay::Kind::stonecutter;
        d.station = station("stonecutter");
        const auto* ingredient = j.find("ingredient");
        d.slots.push_back(r.ingredient(ingredient));
        require(ingredient);
        d.result = r.made ? SlotDisplay{.kind = SlotDisplay::Kind::item_stack, .stack = *r.made} : r.result(j.find("result"));
    } else if (type == "minecraft:smithing_transform" || type == "minecraft:smithing_trim") {
        out.category = smithing;
        d.kind = RecipeDisplay::Kind::smithing;
        d.station = station("smithing_table");
        for (const auto* part : {j.find("template"), j.find("base"), j.find("addition")}) {
            d.slots.push_back(part ? r.ingredient(part) : SlotDisplay{});
            if (part) require(part);
        }
        if (type == "minecraft:smithing_transform") {
            d.result = r.made ? SlotDisplay{.kind = SlotDisplay::Kind::item_stack, .stack = *r.made} : r.result(j.find("result"));
        } else {
            // The trimmed armor: its pattern by registry entry (1.21.5 on),
            // else the template's display.
            d.result.kind = SlotDisplay::Kind::smithing_trim;
            d.result.parts = {d.slots[1], d.slots[2]};
            if (const auto* pattern = j.string("pattern")) {
                for (const auto& reg : registries)
                    if (reg.registry == "minecraft:trim_pattern")
                        if (const auto it = std::ranges::find(reg.entries, with_namespace(*pattern)); it != reg.entries.end())
                            d.result.pattern = static_cast<std::int32_t>(it - reg.entries.begin());
                if (d.result.pattern < 0) throw Bad{};
            } else {
                d.result.parts.push_back(d.slots[0]);
            }
        }
    } else {
        throw Bad{};
    }
    return out;
}

// An advancement's criterion as the rules trigger it.
BookCriterion read_criterion(const Reader& r, const RecipeBook& book, const std::string& name, const Json& j) {
    BookCriterion c{.name = name};
    const auto* trigger = j.string("trigger");
    const auto* conditions = j.find("conditions");
    const auto only = [&](std::initializer_list<std::string_view> keys) {
        if (!conditions) return true;
        return std::ranges::all_of(conditions->members(), [&](const auto& m) { return std::ranges::find(keys, m.first) != keys.end(); });
    };
    if (!trigger) return c;
    const auto t = with_namespace(*trigger);
    try {
        if (t == "minecraft:tick" && !conditions) {
            c.kind = BookCriterion::Kind::tick;
        } else if (t == "minecraft:impossible") {
            c.kind = BookCriterion::Kind::never;
        } else if (t == "minecraft:recipe_unlocked" && conditions && only({"recipe"}) && conditions->string("recipe")) {
            if (const auto it = book.by_id.find(with_namespace(*conditions->string("recipe"))); it != book.by_id.end()) {
                c.kind = BookCriterion::Kind::recipe_unlocked;
                c.recipe = it->second;
            }
        } else if (t == "minecraft:enter_block" && conditions && only({"block"}) && conditions->string("block")
                   && with_namespace(*conditions->string("block")) == "minecraft:water") {
            c.kind = BookCriterion::Kind::in_water;
        } else if (t == "minecraft:inventory_changed" && conditions && only({"items", "slots"})) {
            const auto* items = conditions->find("items");
            const auto* slots = conditions->find("slots");
            if (items && !slots && items->kind() == Json::Kind::array && items->items().size() == 1 && items->items()[0].kind() == Json::Kind::object
                && items->items()[0].members().size() == 1 && items->items()[0].find("items")) {
                c.items = r.items(*items->items()[0].find("items"));
                std::ranges::sort(c.items);
                c.kind = BookCriterion::Kind::inventory_changed;
            } else if (!items && slots && slots->members().size() == 1 && slots->find("occupied")) {
                const auto* occupied = slots->find("occupied");
                const auto* min = occupied->kind() == Json::Kind::object ? occupied->find("min") : nullptr;
                if (min && min->kind() == Json::Kind::number && occupied->members().size() == 1 &&
                    min->as_number() >= 0 && min->as_number() <= INT32_MAX && std::trunc(min->as_number()) == min->as_number()) {
                    c.kind = BookCriterion::Kind::slots_occupied;
                    c.occupied = static_cast<std::int32_t>(min->as_number());
                }
            }
        }
    } catch (const Bad&) {
        c.kind = BookCriterion::Kind::never;
    }
    return c;
}


bool flag_or(const Json& node, std::string_view key, bool fallback) {
    const auto* value = node.find(key);
    if (!value) return fallback;
    if (value->kind() != Json::Kind::boolean) throw Bad{};
    return value->as_bool();
}

void details(const Reader& reader, BookAdvancement& a, const Json& j) {
    if (const auto* parent = j.find("parent")) a.parent = location(*parent);
    a.telemetry = flag_or(j, "sends_telemetry_event", false);
    if (const auto* rewards = j.find("rewards")) {
        if (rewards->kind() != Json::Kind::object) throw Bad{};
        if (const auto* value = rewards->find("experience")) {
            const auto number = value->as_number();
            if (value->kind() != Json::Kind::number || number > INT32_MAX || number < INT32_MIN ||
                std::trunc(number) != number) throw Bad{};
            a.experience = static_cast<std::int32_t>(number);
        }
        if (const auto* fn = rewards->find("function")) a.function = location(*fn);
        if (const auto* loot = rewards->find("loot")) {
            if (loot->kind() != Json::Kind::array || loot->items().size() > 1024) throw Bad{};
            for (const auto& value : loot->items()) a.loot.push_back(location(value));
        }
    }
    if (const auto* display = j.find("display")) {
        const auto* icon = display->find("icon");
        const auto* title = display->find("title");
        const auto* desc = display->find("description");
        if (!icon || icon->kind() != Json::Kind::object || !title || !desc) throw Bad{};
        if (const auto* count = icon->find("count")) {
            const auto n = count->as_number();
            if (count->kind() != Json::Kind::number || n < 1 || n > 99 || n != std::trunc(n)) throw Bad{};
        }
        auto& out = a.display.emplace();
        out.icon = reader.icon(icon);
        // A client that cannot read one of them closes its connection.
        if (!item_metadata::pack_text(*title, reader.protocol()) || !item_metadata::pack_text(*desc, reader.protocol())) throw Bad{};
        out.title = *title;
        out.description = *desc;
        out.toast = flag_or(*display, "show_toast", true);
        out.announce = flag_or(*display, "announce_to_chat", true);
        out.hidden = flag_or(*display, "hidden", false);
        if (const auto* key = display->find("background")) out.background = location(*key);
        if (const auto* frame = display->find("frame")) {
            if (frame->kind() != Json::Kind::string) throw Bad{};
            if (frame->as_string() == "challenge") out.frame = 1;
            else if (frame->as_string() == "goal") out.frame = 2;
            else if (frame->as_string() != "task") throw Bad{};
        }
    }
}

// The triggers that both releases list in reports/registries.json.
constexpr std::string_view triggers[]{
    "allay_drop_item_on_block", "any_block_use", "avoid_vibration", "bee_nest_destroyed", "bred_animals", "brewed_potion",
    "changed_dimension", "channeled_lightning", "construct_beacon", "consume_item", "crafter_recipe_crafted",
    "cured_zombie_villager", "default_block_use", "effects_changed", "enchanted_item", "enter_block", "entity_hurt_player",
    "entity_killed_player", "fall_after_explosion", "fall_from_height", "filled_bucket", "fishing_rod_hooked",
    "hero_of_the_village", "impossible", "inventory_changed", "item_durability_changed", "item_used_on_block",
    "kill_mob_near_sculk_catalyst", "killed_by_arrow", "levitation", "lightning_strike", "location", "nether_travel",
    "placed_block", "player_generates_container_loot", "player_hurt_entity", "player_interacted_with_entity",
    "player_killed_entity", "player_sheared_equipment", "recipe_crafted", "recipe_unlocked", "ride_entity_in_lava",
    "shot_crossbow", "slept_in_bed", "slide_down_block", "started_riding", "summoned_entity", "tame_animal", "target_hit",
    "thrown_item_picked_up_by_entity", "thrown_item_picked_up_by_player", "tick", "used_ender_eye", "used_totem",
    "using_item", "villager_trade", "voluntary_exile"};

// Whether the official servers read this criterion at all
// (tests/fixtures/commands/talk_triggers-*).
bool possible(const Json& criterion, std::int32_t protocol) {
    const auto id = with_namespace(*criterion.string("trigger"));
    const auto name = std::string_view(id).substr(id.find(':') + 1);
    if (!id.starts_with("minecraft:") || !std::ranges::contains(triggers, name) ||
        (name == "player_sheared_equipment" && protocol == 769)) return false;
    const auto* conditions = criterion.find("conditions");
    const auto* needed = name == "recipe_unlocked" ? "recipe"
        : name == "recipe_crafted" || name == "crafter_recipe_crafted" ? "recipe_id"
        : name == "player_generates_container_loot" ? "loot_table" : nullptr;
    if (needed && (!conditions || !conditions->string(needed))) return false;
    const auto* player = conditions && name != "impossible" ? conditions->find("player") : nullptr;
    return !player || player->kind() == Json::Kind::object || player->kind() == Json::Kind::array;
}

BookAdvancement definition(const Reader& reader, const RecipeBook& book, const std::string& id, const Json& j) {
    BookAdvancement a{.id = id};
    if (!contracts::valid_storage_id(id)) throw Bad{};
    const auto* rewards = j.find("rewards");
    const auto* recipes = rewards ? rewards->find("recipes") : nullptr;
    if (!book.journal && (!recipes || recipes->items().empty())) throw Bad{};
    if (book.journal) details(reader, a, j);
    if (recipes) {
        if (recipes->kind() != Json::Kind::array) throw Bad{};
        for (const auto& r : recipes->items()) {
            const auto it = book.by_id.find(location(r));
            if (it != book.by_id.end() && book.recipes[it->second].in_book) a.rewards.push_back(it->second);
        }
    }
    const auto* criteria = j.find("criteria");
    if (!criteria || criteria->kind() != Json::Kind::object || criteria->members().empty() ||
        criteria->members().size() > 4096) throw Bad{};
    std::map<std::string_view, std::size_t> ids;
    for (const auto& [name, c] : criteria->members()) {
        if (name.empty() || name.size() > contracts::Knowledge::max_criterion_bytes ||
            !ids.emplace(name, a.criteria.size()).second || c.kind() != Json::Kind::object || !c.string("trigger"))
            throw Bad{};
        if (book.journal && !possible(c, reader.protocol())) throw Bad{};
        auto& criterion = a.criteria.emplace_back(read_criterion(reader, book, name, c));
        if (book.journal) {
            criterion.event = location(*c.find("trigger"));
            if (const auto* conditions = c.find("conditions")) {
                if (conditions->kind() != Json::Kind::object) throw Bad{};
                criterion.conditions = *conditions;
                if (criterion.event == "minecraft:tick" && conditions->members().empty())
                    criterion.kind = BookCriterion::Kind::tick;
            }
        }
    }
    const auto* req = j.find("requirements");
    if (req && req->kind() != Json::Kind::array) throw Bad{};
    if (!req) {
        for (std::size_t i = 0; i < ids.size(); ++i) a.requirements.push_back({i});
    } else {
        std::set<std::size_t> used;
        for (const auto& group : req->items()) {
            // An empty group is allowed. Nothing ever meets it.
            if (group.kind() != Json::Kind::array) throw Bad{};
            auto& alternatives = a.requirements.emplace_back();
            for (const auto& name : group.items()) {
                if (name.kind() != Json::Kind::string) throw Bad{};
                const auto it = ids.find(name.as_string());
                if (it == ids.end()) throw Bad{};
                alternatives.push_back(it->second);
                used.insert(it->second);
            }
        }
        if (used.size() != ids.size()) throw Bad{};
    }
    return a;
}
} // namespace

RecipeBook compile_recipe_book(const data::DataPacks& packs, const contracts::VersionBundle& bundle, const std::vector<RegistryEntries>& registries,
                               const RecipeCompilation* checked) {
    RecipeCompilation own;
    if (!checked) {
        own = compile_recipes(packs, bundle, registries);
        checked = &own;
    }
    RecipeBook book;
    book.journal = bundle.rules && bundle.rules->id == contracts::portal_rules;
    Reader reader(packs, bundle, registries);
    if (const auto* all = packs.resources("recipe")) {
        // In the official order of ids (display ids and groups follow it).
        std::vector<const std::pair<const std::string, std::string>*> ordered;
        for (const auto& entry : *all) ordered.push_back(&entry);
        std::ranges::stable_sort(ordered, [](const auto* a, const auto* b) { return gameplay::recipes::id_before(a->first, b->first); });
        std::map<std::string, std::int32_t> groups;
        for (const auto* entry : ordered) {
            const auto& [id, text] = *entry;
            if (checked->refused.contains(id)) continue;
            const auto j = Json::parse(text);
            if (!j) continue;
            const auto made = checked->made.find(id);
            reader.made = made == checked->made.end() ? nullptr : &made->second;
            try {
                auto recipe = read_recipe(reader, id, *j, registries);
                ++book.all;
                if (!recipe) {
                    book.hidden.insert(id);
                    continue;
                }
                if (const auto* g = j->string("group"); g && !g->empty() && recipe->in_book)
                    recipe->group = groups.try_emplace(*g, static_cast<std::int32_t>(groups.size()) + 1).first->second;
                book.by_id.emplace(id, book.recipes.size());
                book.recipes.push_back(std::move(*recipe));
            } catch (const Bad&) {
                // A recipe the target version would not load.
            }
        }
    }
    book.by_recipe.resize(book.recipes.size());
    if (const auto* all = packs.resources("advancement")) {
        for (const auto& [id, text] : *all) {
            const auto j = Json::parse(text);
            if (!j || j->kind() != Json::Kind::object) continue;
            try {
                auto advancement = definition(reader, book, id, *j);
                book.advancement_ids.emplace(id, book.advancements.size());
                book.advancements.push_back(std::move(advancement));
            } catch (const Bad&) {
                // A malformed requirement must never become an empty
                // group that accidentally completes on the first event.
            }
        }
    }
    if (book.journal) arrange_advancements(book);
    for (std::size_t a = 0; a < book.advancements.size(); ++a)
        for (std::size_t k = 0; k < book.advancements[a].criteria.size(); ++k) {
            const auto& c = book.advancements[a].criteria[k];
            if (c.kind == BookCriterion::Kind::never) ++book.unsupported;
            if (!c.event.empty() && c.kind == BookCriterion::Kind::never) book.events[c.event].push_back({a, k});
            switch (c.kind) {
            case BookCriterion::Kind::inventory_changed:
                for (const auto item : c.items) book.by_item[item].push_back({a, k});
                break;
            case BookCriterion::Kind::slots_occupied: book.occupied.push_back({a, k}); break;
            case BookCriterion::Kind::recipe_unlocked: book.by_recipe[c.recipe].push_back({a, k}); break;
            case BookCriterion::Kind::tick: book.on_tick.push_back({a, k}); break;
            case BookCriterion::Kind::in_water: book.in_water.push_back({a, k}); break;
            case BookCriterion::Kind::never: break;
            }
        }
    for (auto& [item, refs] : book.by_item) {
        std::ranges::sort(refs);
        refs.erase(std::ranges::unique(refs).begin(), refs.end());
    }
    return book;
}

namespace {
// Gives the recipes the player does not know yet, and adds the criteria that
// knowing them meets, in order.
void learn(const RecipeBook& book, PlayerBook& player, std::span<const std::size_t> recipes, Unlocks& out,
           std::vector<CriterionRef>& unlocked) {
    std::vector<std::size_t> fresh;
    for (const auto r : recipes)
        if (r < book.recipes.size() && book.recipes[r].in_book && player.known.insert(r).second) {
            if (book.journal) player.dirty = true;
            player.highlighted.insert(r);
            fresh.push_back(r);
        }
    if (fresh.empty()) return;
    for (const auto r : fresh) unlocked.insert(unlocked.end(), book.by_recipe[r].begin(), book.by_recipe[r].end());
    std::ranges::sort(unlocked);
    out.push_back(std::move(fresh));
}

// Meets the criteria. An advancement's recipes, and what they lead to, come
// before the next criterion. A pack decides how long such a chain is, so it
// is kept here and not on the call stack.
void follow(const RecipeBook& book, PlayerBook& player, std::vector<CriterionRef> criteria, Unlocks& out) {
    struct Step { std::vector<CriterionRef> criteria; std::size_t next{}; };
    std::vector<Step> steps;
    steps.push_back({std::move(criteria)});
    while (!steps.empty()) {
        if (steps.back().next == steps.back().criteria.size()) {
            steps.pop_back();
            continue;
        }
        const auto [a, k] = steps.back().criteria[steps.back().next++];
        if (player.done.contains(a)) continue;
        auto& progress = player.progress[a];
        if (!progress.insert(k).second) continue;
        const auto& adv = book.advancements[a];
        if (book.journal) {
            // This clock is read only at the server boundary. The named
            // absolute timestamp is included in the recorded input.
            const auto now = std::chrono::system_clock::now().time_since_epoch();
            player.acquired[{a, k}] = std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
            player.dirty = true;
            player.changed.insert(a);
        }
        if (!satisfied(adv, progress)) continue;
        player.progress.erase(a);
        player.done.insert(a);
        if (book.journal) player.earned.push_back(a);
        std::vector<CriterionRef> unlocked;
        learn(book, player, adv.rewards, out, unlocked);
        if (!unlocked.empty()) steps.push_back({std::move(unlocked)});
    }
}
} // namespace

Unlocks award(const RecipeBook& book, PlayerBook& player, std::span<const std::size_t> recipes) {
    Unlocks out;
    std::vector<CriterionRef> unlocked;
    learn(book, player, recipes, out, unlocked);
    follow(book, player, std::move(unlocked), out);
    return out;
}

Unlocks trigger(const RecipeBook& book, PlayerBook& player, std::vector<CriterionRef> criteria) {
    std::ranges::sort(criteria);
    Unlocks out;
    follow(book, player, std::move(criteria), out);
    return out;
}

std::vector<CriterionRef> inventory_criteria(const RecipeBook& book, const PlayerBook& player, std::span<const std::uint16_t> changed,
                                             std::int32_t occupied) {
    std::vector<CriterionRef> out;
    for (const auto item : changed)
        if (const auto it = book.by_item.find(item); it != book.by_item.end())
            for (const auto& ref : it->second)
                if (!player.done.contains(ref.first)) out.push_back(ref);
    for (const auto& ref : book.occupied)
        if (!player.done.contains(ref.first) && occupied >= book.advancements[ref.first].criteria[ref.second].occupied) out.push_back(ref);
    return out;
}

std::vector<std::size_t> forget(PlayerBook& player, std::span<const std::size_t> recipes) {
    std::vector<std::size_t> out;
    for (const auto r : recipes)
        if (player.known.erase(r)) {
            player.dirty = true;
            player.highlighted.erase(r);
            out.push_back(r);
        }
    std::ranges::sort(out);
    return out;
}

} // namespace circuit::server
