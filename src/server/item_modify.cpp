// SPDX-License-Identifier: AGPL-3.0-only
#include "item_modify.hpp"
#include "text_component.hpp"
#include "reward_tables.hpp"
#include "item_argument.hpp"
#include "predicate_snbt.hpp"
#include "snbt.hpp"
#include "wire.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <format>

namespace circuit::server {
namespace {
const gameplay::GameData& game(const CommandSource& source) {
    static const gameplay::GameData empty{};
    return source.inventory_data ? *source.inventory_data : empty;
}

// The registry of loot functions, the same in both releases.
constexpr std::array<std::string_view, 40> loot_functions{
    "apply_bonus", "copy_components", "copy_custom_data", "copy_name", "copy_state", "enchant_randomly", "enchant_with_levels",
    "enchanted_count_increase", "exploration_map", "explosion_decay", "fill_player_head", "filtered", "furnace_smelt", "limit_count",
    "modify_contents", "reference", "sequence", "set_attributes", "set_banner_pattern", "set_book_cover", "set_components",
    "set_contents", "set_count", "set_custom_data", "set_custom_model_data", "set_damage", "set_enchantments",
    "set_firework_explosion", "set_fireworks", "set_instrument", "set_item", "set_loot_table", "set_lore", "set_name",
    "set_ominous_bottle_amplifier", "set_potion", "set_stew_effect", "set_writable_book_pages", "set_written_book_pages",
    "toggle_tooltips"};

// The text of a definition in the form that the packs use. Flags are the only
// bytes in it. The numbers in components keep their type, and
// in custom data also an Int, which a pack would make as small as it fits.
std::optional<std::string> pack_text(const protocol::nbt::Tag& tag, bool flags, std::string_view field = {}, bool typed = false,
                                     bool whole = false) {
    using enum protocol::nbt::TagType;
    const auto kept = [](std::string text) { return "{\"" + json_escape(text::typed_number) + "\":\"" + text + "\"}"; };
    if (typed) {
        const auto array = [&](const char* kind, const char* suffix) {
            std::string out(kind);
            for (std::size_t i = 0; i < tag.array().size(); ++i) out += (i ? "," : "") + std::to_string(tag.array()[i]) + suffix;
            return kept(out + "]");
        };
        switch (tag.type()) {
        case byte_: return kept(std::to_string(tag.integer()) + "b");
        case short_: return kept(std::to_string(tag.integer()) + "s");
        case int_: if (whole) return kept(std::to_string(tag.integer())); break;
        case long_: return kept(std::to_string(tag.integer()) + "L");
        case float_: if (std::isfinite(tag.real())) return kept(std::format("{}f", static_cast<float>(tag.real()))); break;
        case double_: if (std::isfinite(tag.real())) return kept(std::format("{}d", tag.real())); break;
        case byte_array: return array("[B;", "b");
        case int_array: return array("[I;", "");
        case long_array: return array("[L;", "L");
        default: break;
        }
    }
    switch (tag.type()) {
    case byte_:
        if (field == "add" || field == "replace" || (flags && (tag.integer() == 0 || tag.integer() == 1))) return tag.integer() ? "true" : "false";
        return std::to_string(tag.integer());
    case short_: case int_: case long_: return std::to_string(tag.integer());
    case float_: case double_:
        return std::isfinite(tag.real()) ? std::optional(std::format("{}", tag.real())) : std::nullopt;
    case string: return '"' + json_escape(tag.text()) + '"';
    case compound: case list: {
        const bool named = tag.type() == compound;
        std::string out(1, named ? '{' : '[');
        for (std::size_t i = 0; i < tag.items().size(); ++i) {
            const auto name = named ? std::string_view(tag.keys()[i]) : std::string_view{};
            // Texts take a flag as true or false.
            const auto words = name.ends_with("custom_name") || name.ends_with("item_name") || name.ends_with("lore");
            const auto value = pack_text(tag.items()[i], flags, name, (typed && !words) || (flags && named && name == "components"),
                                         whole || (typed && name.ends_with("custom_data")));
            if (!value) return {};
            if (i) out += ',';
            if (named) out += '"' + json_escape(name) + "\":";
            out += *value;
        }
        return out + (named ? '}' : ']');
    }
    default: return {};
    }
}

std::optional<auth::Json> inline_modifier(std::string_view input, bool modern) {
    // Every list of 1.21.4 holds values of one kind, whatever JSON allows.
    const auto read = snbt::read(input, 0, modern);
    if (!read) return {};
    if (auto json = auth::Json::parse(input)) return std::move(*json);
    const auto text = pack_text(read->tag, false);
    if (!text) return {};
    auto json = auth::Json::parse(*text);
    if (!json) return {};
    return std::move(*json);
}

std::optional<contracts::StorageValue> stored(const CommandSource::DataField& field) {
    if (!field) return {};
    protocol::Writer w;
    protocol::nbt::write_network(w, *field);
    auto value = contracts::StorageValue::read(w.bytes());
    if (!value) return {};
    return std::move(*value);
}
} // namespace

std::optional<std::pair<std::string, std::size_t>> inline_json(std::string_view command, std::size_t at, bool modern) {
    const auto read = snbt::read(command, at, modern);
    if (!read) return {};
    auto text = pack_text(read->tag, true);
    if (!text) return {};
    return std::pair{std::move(*text), read->end};
}

std::optional<std::pair<auth::Json, std::size_t>> inline_predicate(std::string_view command, std::size_t at, bool modern) {
    const auto text = inline_json(command, at, modern);
    if (!text) return {};
    auto json = auth::Json::parse(text->first);
    if (!json) return {};
    return std::pair{std::move(*json), text->second};
}

std::shared_ptr<const gameplay::ItemModifier> modifier_argument(const CommandSource& source, std::string_view input) {
    const auto& data = game(source);
    if (!input.starts_with('{') && !input.starts_with('[')) {
        if (input.starts_with(':')) input.remove_prefix(1);
        const auto id = input.contains(':') ? std::string(input) : "minecraft:" + std::string(input);
        const auto it = data.item_modifiers.find(id);
        return it == data.item_modifiers.end() ? nullptr : it->second;
    }
    if (input.size() > 32767 || !source.summon_wire) return {};
    const auto node = inline_modifier(input, source.bundle.protocol == 772);
    if (!node) return {};
    static const data::DataPacks empty;
    return compile_item_modifier(*node, data, source.packs ? *source.packs : empty,
        *protocol::ContentTables::for_protocol(source.bundle.protocol),
        *protocol::ComponentCodec::for_protocol(source.bundle.schema.component_schema),
        source.summon_wire->component_context());
}

std::optional<CommandFailure> modifier_failure(std::string_view command, std::size_t at, bool modern) {
    auto input = command.substr(at);
    if (!input.starts_with('{') && !input.starts_with('[')) {
        if (input.starts_with(':')) input.remove_prefix(1);
        const auto id = (input.contains(':') ? "" : "minecraft:") + std::string(input);
        if (!protocol::valid_identifier(id)) return {};
        if (modern) return CommandFailure{"argument.resource_or_id.no_such_element", {id, "minecraft:item_modifier"}, command.size()};
        return CommandFailure{"argument.resource_or_id.failed_to_parse",
            {"Failed to get element ResourceKey[minecraft:item_modifier / " + id + "]"}, command.size()};
    }
    const auto read = snbt::read(command, at, modern);
    if (!read) return read.error();
    const auto refused = [&](std::string why) {
        return CommandFailure{"argument.resource_or_id.failed_to_parse", {std::move(why)}, read->end};
    };
    using protocol::nbt::TagType;
    const auto word = [&](std::string_view key) {
        const auto* tag = read->tag.type() == TagType::compound ? read->tag.find(key) : nullptr;
        return tag && tag->type() == TagType::string ? std::optional(tag->text()) : std::nullopt;
    };
    if (const auto name = word("function"); name && (*name == "set_count" || *name == "minecraft:set_count")) {
        const auto whole = predicate_snbt(read->tag, modern);
        if (!read->tag.find("count"))
            return whole ? std::optional(refused(std::format("Failed to parse either. First: No key count in MapLike[{0}]; Second: Not a list: {0}", *whole)))
                         : std::nullopt;
        const auto count = word("count") ? macro_snbt(*read->tag.find("count"), modern) : std::nullopt;
        if (whole && count)
            return refused(std::format("Failed to parse either. First: Failed to parse either. First: Not a number; Second: Failed to parse either. "
                                       "First: Not a map: {0}; Second: Not a map: {0}; Second: Not a list: {1}", *count, *whole));
    }
    constexpr std::string_view roles[]{"this", "attacker", "direct_attacker", "attacking_player"};
    if (const auto role = word("entity"); role && word("function") && !std::ranges::contains(roles, std::string_view(*role)))
        return refused("Unknown element name:" + *role);
    // Recorded for a function that no release has.
    const auto* function = read->tag.type() == protocol::nbt::TagType::compound ? read->tag.find("function") : nullptr;
    if (!function || function->type() != protocol::nbt::TagType::string || read->tag.keys().size() != 1) return {};
    const auto id = (function->text().contains(':') ? "" : "minecraft:") + function->text();
    if (id.starts_with("minecraft:") && std::ranges::contains(loot_functions, std::string_view(id).substr(10))) return {};
    return CommandFailure{"argument.resource_or_id.failed_to_parse",
        {std::format("Failed to parse either. First: Unknown registry key in ResourceKey[minecraft:root / minecraft:loot_function_type]: {}; "
                     "Second: Not a list: {{function:\"{}\"}}", id, function->text())}, read->end};
}

std::optional<contracts::ItemStack> modify_stack(const CommandSource& source, const gameplay::ItemModifier& program,
                                                 gameplay::RewardContext context, const contracts::ItemStack& stack) {
    // Recorded: an empty slot is modified without an effect.
    if (stack.empty()) return contracts::ItemStack{};
    if (context.subject.type == "minecraft:player" && source.read_player)
        context.queries.data = [&](gameplay::RewardSource which) -> std::optional<contracts::StorageValue> {
            if (which != gameplay::RewardSource::subject) return {};
            // The player data reader supplies one field at a time. Keep
            // the same types as data get, including the list of doubles.
            auto data = protocol::nbt::Tag::compound();
            for (const auto* key : {"Pos", "Health", "Air", "SelectedItemSlot"})
                if (const auto root = source.read_player(context.subject.player, key))
                    if (const auto* item = root->find(key)) data.set(key, *item);
            return stored(data);
        };
    bool unavailable{};
    if (source.read_storage)
        context.queries.storage = [&](std::string_view id) -> contracts::StorageValue {
            auto value = stored(source.read_storage(id));
            if (!value) unavailable = true;
            return value ? std::move(*value) : contracts::StorageValue{};
        };
    gameplay::RewardRandom random;
    auto result = program.apply(game(source), random, context, stack);
    if (unavailable || random.level != gameplay::LevelRandom{}) return {};
    return result;
}
} // namespace circuit::server
