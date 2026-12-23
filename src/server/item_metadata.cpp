// SPDX-License-Identifier: AGPL-3.0-only
#include "item_metadata.hpp"
#include "item_consumption.hpp"
#include "item_text.hpp"
#include "item_argument.hpp"
#include <circuit/gameplay/items.hpp>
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
std::optional<std::int32_t> bee_time(const Tag* field) {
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

std::optional<Tag> bees(const Tag& raw, bool modern) {
    if (raw.type() != TagType::list) return {};
    auto result = Tag::list(TagType::end);
    for (const auto& entry : raw.items()) {
        const auto elapsed = bee_time(entry.find("ticks_in_hive"));
        const auto minimum = bee_time(entry.find("min_ticks_in_hive"));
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
} // namespace

bool text(std::string_view key) {
    return key == "custom_name" || key == "item_name" || key == "lore";
}

bool entity_data(std::string_view key) {
    return key == "entity_data" || key == "bucket_entity_data" || key == "block_entity_data";
}

bool accepts(std::string_view key) {
    return text(key) || entity_data(key) || key == "item_model" || key == "tooltip_style" || key == "rarity" ||
           key == "enchantment_glint_override" || key == "repair_cost" || key == "glider" ||
           key == "max_stack_size" || key == "max_damage" || key == "block_state" || key == "bees" ||
           key == "food" || key == "consumable";
}

bool has_default(std::uint16_t item, std::string_view key, std::int32_t version) {
    if (key == "consumable") return gameplay::food::of(item) != nullptr;
    return default_value(item, key, version).has_value();
}

std::optional<Bytes> default_value(std::uint16_t item, std::string_view key, std::int32_t version) {
    if (key == "food" || key == "consumable") return item_consumption::default_value(item, key, version);
    const auto* info = items::info(item);
    if (!info) return {};
    const bool hive = item == items::bee_nest || item == items::beehive;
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
    if (key == "food" || key == "consumable") {
        auto fields = item_consumption::argument(key, raw);
        if (!fields) return {};
        value = std::move(*fields);
    } else if (key == "block_state") value = raw;
    else if (key == "bees") {
        auto entries = bees(raw, codec.protocol() == 772);
        if (!entries) return {};
        value = std::move(*entries);
    } else if (key == "item_model" || key == "tooltip_style") {
        if (raw.type() != TagType::string || !valid_identifier(raw.text()) || raw.text().starts_with(':')) return {};
        const auto name = raw.text().contains(':') ? raw.text() : "minecraft:" + raw.text();
        if (!valid_identifier(name)) return {};
        value = Tag::string(name);
    } else if (key == "glider" || key == "rarity") {
        value = raw;
    } else {
        const auto n = integer(raw);
        if (!n) return {};
        if (key == "enchantment_glint_override") value = Tag::boolean(static_cast<std::uint8_t>(*n) != 0);
        else {
            if ((key == "max_stack_size" && (*n < 1 || *n > contracts::max_stack_size)) ||
                (key == "max_damage" && *n <= 0) || (key == "repair_cost" && *n < 0)) return {};
            value = Tag::int_(*n);
        }
    }
    auto encoded = codec.from_save(type, value, ctx);
    if (!encoded) return {};
    return std::move(*encoded);
}

} // namespace circuit::server::item_metadata
