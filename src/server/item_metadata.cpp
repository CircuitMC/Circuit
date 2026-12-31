// SPDX-License-Identifier: AGPL-3.0-only
#include "item_metadata.hpp"
#include "item_consumption.hpp"
#include "item_text.hpp"
#include "item_argument.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/item_resistance.hpp>
#include <circuit/protocol/content.hpp>
#include <cmath>
#include <limits>
#include <utility>

namespace circuit::server::item_metadata {
namespace {
using namespace protocol;
using nbt::Tag;
using nbt::TagType;
namespace items = gameplay::items;

// Setting each rarity in turn on the official servers leaves one
// unpatched stack per item. The two registries agree for shared items.
int rarity(std::uint16_t item, std::string_view name) {
    using namespace gameplay::items;
    switch (item) {
    case heavy_core: case dragon_egg: case command_block: case barrier: case light:
    case repeating_command_block: case chain_command_block: case structure_void: case elytra:
    case structure_block: case jigsaw: case test_block: case test_instance_block: case mace:
    case dragon_head: case command_block_minecart: case knowledge_book: case debug_stick:
    case silence_armor_trim_smithing_template:
        return 3;
    case beacon: case enchanted_golden_apple: case wither_skeleton_skull: case nether_star:
    case music_disc_creator: case music_disc_lava_chicken: case music_disc_otherside: case music_disc_pigstep:
    case trident: case skull_banner_pattern: case mojang_banner_pattern: case flow_banner_pattern:
    case guster_banner_pattern: case ward_armor_trim_smithing_template: case eye_armor_trim_smithing_template:
    case vex_armor_trim_smithing_template: case spire_armor_trim_smithing_template:
        return 2;
    case sniffer_egg: case conduit: case chainmail_helmet: case chainmail_chestplate: case chainmail_leggings:
    case chainmail_boots: case recovery_compass: case experience_bottle: case skeleton_skull: case player_head:
    case zombie_head: case creeper_head: case piglin_head: case enchanted_book: case dragon_breath:
    case totem_of_undying: case disc_fragment_5: case nautilus_shell: case heart_of_the_sea:
    case creeper_banner_pattern: case piglin_banner_pattern: case goat_horn: case echo_shard: case ominous_bottle:
        return 1;
    default:
        return name.starts_with("minecraft:music_disc_") || name.ends_with("_pottery_sherd") ||
               name.ends_with("_smithing_template") ? 1 : 0;
    }
}

bool glint(std::uint16_t item) {
    using namespace gameplay::items;
    switch (item) {
    case enchanted_golden_apple: case experience_bottle: case written_book: case nether_star:
    case enchanted_book: case end_crystal: case debug_stick:
        return true;
    default: return false;
    }
}

std::optional<std::int32_t> integer(const Tag& value) {
    using enum TagType;
    switch (value.type()) {
    case byte_: case short_: case int_: case long_:
        if (!std::in_range<std::int32_t>(value.integer())) return {};
        return static_cast<std::int32_t>(value.integer());
    case float_: case double_: {
        const double n = std::trunc(value.real());
        if (!std::isfinite(n) || n < std::numeric_limits<std::int32_t>::min() ||
            n > std::numeric_limits<std::int32_t>::max()) return {};
        return static_cast<std::int32_t>(n);
    }
    default: return {};
    }
}

// Command numbers are read as Java Numbers. Converting a Long keeps its
// low 32 bits while a floating point value saturates at the Int bounds.
std::optional<std::int32_t> command_int(const Tag* field) {
    if (!field) return {};
    if (field->type() == TagType::long_) return static_cast<std::int32_t>(field->integer());
    if (field->type() == TagType::float_ || field->type() == TagType::double_) {
        const double value = field->real();
        if (!std::isfinite(value)) return {};
        if (value <= INT32_MIN) return INT32_MIN;
        if (value >= INT32_MAX) return INT32_MAX;
        return static_cast<std::int32_t>(value);
    }
    return integer(*field);
}

std::optional<Tag> star_argument(const Tag& raw, bool legacy) {
    if (raw.type() != TagType::compound) return {};
    const auto* shape = raw.find("shape");
    if (!shape || shape->type() != TagType::string) return {};
    auto out = Tag::compound();
    out.set("shape", *shape);
    for (auto key : {"colors", "fade_colors"}) {
        const auto* input = raw.find(key);
        if (!input) continue;
        std::vector<std::int32_t> colors;
        if (input->type() == TagType::list) {
            for (const auto& entry : input->items()) {
                const auto color = command_int(&entry);
                if (!color) return {};
                colors.push_back(*color);
            }
        } else if (input->type() == TagType::byte_array || input->type() == TagType::int_array ||
                   input->type() == TagType::long_array) {
            for (const auto color : input->array()) colors.push_back(static_cast<std::int32_t>(color));
        } else return {};
        if (colors.empty()) continue;
        if (legacy) out.set(key, Tag::int_array(std::move(colors)));
        else {
            auto list = Tag::list(TagType::int_);
            for (const auto color : colors) list.push(Tag::int_(color));
            out.set(key, std::move(list));
        }
    }
    for (auto key : {"has_trail", "has_twinkle"}) {
        const auto* input = raw.find(key);
        if (!input) continue;
        const auto flag = command_int(input);
        if (!flag) return {};
        if (static_cast<std::uint8_t>(*flag)) out.set(key, Tag::boolean(true));
    }
    return out;
}

std::optional<Tag> rocket_argument(const Tag& raw, bool legacy) {
    if (raw.type() != TagType::compound) return {};
    auto result = Tag::compound();
    if (const auto* duration = raw.find("flight_duration")) {
        const auto ticks = command_int(duration);
        if (!ticks) return {};
        const auto flight = static_cast<std::int8_t>(*ticks);
        if (flight) result.set("flight_duration", Tag::byte(flight));
    }
    if (const auto* input = raw.find("explosions")) {
        if (input->type() != TagType::list) {
            if ((input->type() != TagType::byte_array && input->type() != TagType::int_array &&
                 input->type() != TagType::long_array) || !input->array().empty()) return {};
            return result;
        }
        if (input->items().size() > 256) return {};
        auto stars = Tag::list(TagType::compound);
        for (const auto& entry : input->items()) {
            auto star = star_argument(entry, legacy);
            if (!star) return {};
            stars.push(std::move(*star));
        }
        if (!stars.items().empty()) result.set("explosions", std::move(stars));
    }
    return result;
}

std::optional<Tag> bees(const Tag& raw, bool modern) {
    if (raw.type() != TagType::list) return {};
    auto result = Tag::list(TagType::end);
    for (const auto& entry : raw.items()) {
        const auto elapsed = command_int(entry.find("ticks_in_hive"));
        const auto minimum = command_int(entry.find("min_ticks_in_hive"));
        if (!elapsed || !minimum) return {};
        auto saved = Tag::compound();
        if (const auto* actor = entry.find("entity_data")) {
            std::optional<Tag> parsed;
            if (actor->type() == TagType::string) {
                parsed = storage_literal(actor->text(), modern);
                if (!parsed) return {};
                actor = &*parsed;
            }
            if (actor->type() != TagType::compound) return {};
            if (!actor->keys().empty()) saved.set("entity_data", *actor);
        }
        saved.set("ticks_in_hive", Tag::int_(*elapsed));
        saved.set("min_ticks_in_hive", Tag::int_(*minimum));
        result.push(std::move(saved));
    }
    return result;
}
bool fish_variant(std::string_view key) {
    return key == "axolotl/variant" || key == "salmon/size" || key == "tropical_fish/pattern" ||
           key == "tropical_fish/base_color" || key == "tropical_fish/pattern_color";
}
} // namespace

bool text(std::string_view key) {
    return key == "custom_name" || key == "item_name" || key == "lore";
}

bool entity_data(std::string_view key) {
    return key == "entity_data" || key == "bucket_entity_data" || key == "block_entity_data";
}

bool firework(std::string_view key) {
    return key == "fireworks" || key == "firework_explosion";
}

// What the world wrote into an item: its book, map or lodestone.
static bool recorded(std::string_view key) {
    return key == "written_book_content" || key == "writable_book_content" || key == "map_id" || key == "lodestone_tracker";
}

bool accepts(std::string_view key) {
    return text(key) || entity_data(key) || firework(key) || fish_variant(key) ||
           key == "item_model" || key == "tooltip_style" || key == "rarity" ||
           key == "enchantment_glint_override" || key == "repair_cost" || key == "glider" ||
           key == "max_stack_size" || key == "max_damage" || key == "block_state" || key == "bees" ||
           key == "pot_decorations" ||
           key == "food" || has_actions(key) || key == "ominous_bottle_amplifier" ||
           key == "potion_duration_scale" || key == "damage_resistant" || recorded(key);
}

bool has_default(std::uint16_t item, std::string_view key, std::int32_t version) {
    if (key == "consumable") return gameplay::food::of(item) != nullptr;
    if (key == "death_protection") return item == items::totem_of_undying;
    return default_value(item, key, version).has_value();
}

std::optional<Bytes> default_value(std::uint16_t item, std::string_view key, std::int32_t version) {
    if (key == "damage_resistant") {
        const auto tag = items::native_resistance(item);
        if (tag.empty()) return {};
        return Writer{}.string(tag).take();
    }
    if (key == "fireworks" && item == items::firework_rocket) return Writer{}.varint(1).varint(0).take();
    if (key == "food" || has_actions(key)) return item_consumption::default_value(item, key, version);
    const auto* info = items::info(item);
    if (!info) return {};
    const bool hive = item == items::bee_nest || item == items::beehive;
    if (key == "ominous_bottle_amplifier" && item == items::ominous_bottle) return Bytes{std::byte{}};
    if (key == "bees" && hive) return Bytes{std::byte{0}};
    if (key == "block_state") {
        if (item == items::light) return Writer{}.varint(1).string("level").string("15").take();
        if (version == 772 && hive) return Writer{}.varint(1).string("honey_level").string("0").take();
        if (version == 772 && item == items::test_block) return Writer{}.varint(1).string("mode").string("start").take();
        return {};
    }
    if (key == "bucket_entity_data") {
        switch (item) {
        case items::axolotl_bucket: case items::cod_bucket: case items::pufferfish_bucket:
        case items::salmon_bucket: case items::tadpole_bucket: case items::tropical_fish_bucket:
            return Bytes{std::byte{10}, std::byte{0}}; // empty network compound
        default: return {};
        }
    }
    if (key == "max_stack_size") return Writer{}.varint(info->max_stack).take();
    if (key == "max_damage" && info->max_damage) return Writer{}.varint(info->max_damage).take();
    if (key == "repair_cost" || key == "lore") return Bytes{std::byte{}};
    if (key == "rarity") return Writer{}.varint(rarity(item, info->name)).take();
    if (key == "enchantment_glint_override" && glint(item)) return Bytes{std::byte{1}};
    if (key == "glider" && item == items::elytra) return Bytes{};
    if (key == "item_model") return Writer{}.string(info->name).take();
    if (key != "item_name") return {};
    const auto* tables = ContentTables::for_protocol(version);
    if (!tables) return {};
    const bool block = tables->block_id(info->name) && item != items::resin_clump && item != items::wheat &&
                       item != items::nether_wart;
    auto label = Tag::compound();
    label.set("translate", Tag::string(std::string(block ? "block.minecraft." : "item.minecraft.") +
                                      std::string(info->name.substr(10))));
    Writer out;
    nbt::write_network(out, label);
    return out.take();
}

std::optional<Bytes> encode(const ComponentCodec& codec, std::uint16_t type, const Tag& raw, const ComponentContext& ctx) {
    const auto key = codec.type_name(type);
    if (text(key)) return text_value(codec, type, raw, ctx);
    if (key == "potion_duration_scale") {
        const auto encoded = codec.from_save(type, raw, ctx);
        if (!encoded) return {};
        Reader reader(*encoded);
        const auto scale = reader.f32();
        if (!scale || !std::isfinite(*scale) || *scale < 0 || reader.remaining()) return {};
        return std::move(*encoded);
    }
    if (entity_data(key)) {
        // A quoted SNBT compound is also an accepted command argument.
        std::optional<Tag> parsed;
        if (raw.type() == TagType::string) {
            parsed = storage_literal(raw.text(), codec.protocol() == 772);
            if (!parsed) return {};
        }
        auto bytes = codec.from_save(type, parsed ? *parsed : raw, ctx);
        if (!bytes) return {};
        return std::move(*bytes);
    }
    Tag value;
    if (key == "damage_resistant") {
        const auto* types = raw.find("types");
        if (!types || types->type() != TagType::string || !types->text().starts_with('#')) return {};
        const auto tag = std::string_view(types->text()).substr(1);
        if (!valid_identifier(tag) || tag.starts_with(':')) return {};
        value = Tag::compound();
        value.set("types", Tag::string(tag.contains(':') ? types->text() : "#minecraft:" + std::string(tag)));
    } else if (firework(key)) {
        auto normalized = key == "fireworks" ? rocket_argument(raw, codec.protocol() == 769)
                                             : star_argument(raw, codec.protocol() == 769);
        if (!normalized) return {};
        value = std::move(*normalized);
    } else if (key == "food" || has_actions(key)) {
        auto fields = item_consumption::argument(key, raw);
        if (!fields) return {};
        value = std::move(*fields);
    } else if (key == "block_state" || key == "pot_decorations") value = raw;
    else if (key == "bees") {
        auto entries = bees(raw, codec.protocol() == 772);
        if (!entries) return {};
        value = std::move(*entries);
    } else if (key == "item_model" || key == "tooltip_style") {
        if (raw.type() != TagType::string || !valid_identifier(raw.text()) || raw.text().starts_with(':')) return {};
        const auto name = raw.text().contains(':') ? raw.text() : "minecraft:" + raw.text();
        if (!valid_identifier(name)) return {};
        value = Tag::string(name);
    } else if (key == "glider" || key == "rarity" || fish_variant(key) || recorded(key)) {
        value = raw;
    } else {
        const auto n = integer(raw);
        if (!n) return {};
        if (key == "enchantment_glint_override") value = Tag::boolean(static_cast<std::uint8_t>(*n) != 0);
        else {
            if ((key == "max_stack_size" && (*n < 1 || *n > contracts::max_stack_size)) ||
                (key == "ominous_bottle_amplifier" && (*n < 0 || *n > 4)) ||
                (key == "max_damage" && *n <= 0) || (key == "repair_cost" && *n < 0)) return {};
            value = Tag::int_(*n);
        }
    }
    auto encoded = codec.from_save(type, value, ctx);
    if (!encoded) return {};
    return std::move(*encoded);
}

} // namespace circuit::server::item_metadata
