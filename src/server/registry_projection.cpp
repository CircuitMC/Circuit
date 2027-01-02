// SPDX-License-Identifier: AGPL-3.0-only
#include "registry_projection.hpp"
#include "item_argument.hpp"
#include "density_preset.hpp"
#include "wire.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/protocol/framing.hpp>
#include <algorithm>
#include <cmath>
#include <format>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <set>
#include <utility>

namespace circuit::server {
namespace {
using protocol::nbt::Tag;
using protocol::nbt::TagType;
using auth::Json;
using Value = Json::Kind;
using Result = std::expected<Tag, std::string>;

// The format comes from field order and NBT types observed during empty
// known-pack negotiation on protocols 769 and 772. Registry IDs and all
// scalar values come from the selected tables and the operator's pack.
enum class Kind {
    boolean, integer, wide, real, precise, text, identifier, reference, position, empty, omitted, absent,
    biome, ambience, track, music, mood, additions, particle, typed,
    chat, decoration, style, translation, colored, trim_pattern, trim_material, overrides,
    wolf, assets, sounds, model, variant, painting, dimension, light, damage, banner,
    enchantment, cost, levels, components, modifier, charging, conditional, immunity, effect, level, pitch,
    condition, predicate, flag, motion, minimum, block, tag, location, state, block_state, properties,
    position_provider, velocity, horizontal_velocity, song, instrument, environment, instance, dialog, button,
};

struct Registry {
    std::string_view key;
    Kind kind;
    bool newer{};
};
constexpr Registry definitions[]{
    {"minecraft:worldgen/biome", Kind::biome}, {"minecraft:chat_type", Kind::chat},
    {"minecraft:trim_pattern", Kind::trim_pattern}, {"minecraft:trim_material", Kind::trim_material},
    {"minecraft:wolf_variant", Kind::wolf}, {"minecraft:wolf_sound_variant", Kind::sounds, true},
    {"minecraft:pig_variant", Kind::model, true}, {"minecraft:frog_variant", Kind::variant, true},
    {"minecraft:cat_variant", Kind::variant, true}, {"minecraft:cow_variant", Kind::model, true},
    {"minecraft:chicken_variant", Kind::model, true}, {"minecraft:painting_variant", Kind::painting},
    {"minecraft:dimension_type", Kind::dimension}, {"minecraft:damage_type", Kind::damage},
    {"minecraft:banner_pattern", Kind::banner}, {"minecraft:enchantment", Kind::enchantment},
    {"minecraft:jukebox_song", Kind::song}, {"minecraft:instrument", Kind::instrument},
    {"minecraft:test_environment", Kind::environment, true}, {"minecraft:test_instance", Kind::instance, true},
    {"minecraft:dialog", Kind::dialog, true},
};

// Limit allocation before parsing. The node budget includes server-only
// branches, which need no network type but must still be unambiguous.
constexpr std::size_t max_source = 256 * 1024;
constexpr std::size_t max_nodes = 16 * 1024;
constexpr std::size_t max_depth = 48;
constexpr std::size_t max_total = protocol::FrameLimits{}.max_uncompressed;
// Leave room for a compression header and zlib expansion at any threshold.
constexpr std::size_t max_packet = protocol::FrameLimits{}.max_frame / 2;

std::expected<void, std::string> validate(const Json& node, std::size_t& remaining) {
    if (!remaining) return std::unexpected("too many JSON nodes");
    --remaining;
    if (node.kind() == Value::object) {
        std::set<std::string_view> seen;
        for (const auto& [key, child] : node.members()) {
            if (!seen.insert(key).second) return std::unexpected("duplicate field");
            if (auto valid = validate(child, remaining); !valid) return valid;
        }
    }
    for (const auto& child : node.items())
        if (auto valid = validate(child, remaining); !valid) return valid;
    return {};
}

bool valid_name(std::string_view text) {
    return !text.starts_with(':') && protocol::valid_identifier(text);
}

struct Field {
    std::string_view name;
    Kind kind;
    bool optional{};
    bool list{};
};
using Fields = std::initializer_list<Field>;
Field optional(std::string_view name, Kind kind) { return {name, kind, true}; }
Field list(std::string_view name, Kind kind, bool optional = false) { return {name, kind, optional, true}; }

// Any JSON as NBT. Clients read every numeric tag as the number they need.
Result any(const Json& node) {
    switch (node.kind()) {
    case Value::boolean: return Tag::boolean(node.as_bool());
    case Value::string:
        if (protocol::nbt::to_modified_utf8(node.as_string()).size() > std::numeric_limits<std::uint16_t>::max())
            return std::unexpected("NBT string too long");
        return Tag::string(node.as_string());
    case Value::number: {
        const auto n = node.as_number();
        if (std::trunc(n) == n && std::abs(n) <= std::numeric_limits<std::int32_t>::max()) return Tag::int_(static_cast<std::int32_t>(n));
        return Tag::double_(n);
    }
    case Value::object: {
        auto out = Tag::compound();
        for (const auto& [key, child] : node.members()) {
            if (child.kind() == Value::null) continue;
            auto tag = any(child);
            if (!tag) return tag;
            out.set(key, std::move(*tag));
        }
        return out;
    }
    case Value::array: {
        std::vector<Tag> items;
        for (const auto& child : node.items()) {
            auto tag = any(child);
            if (!tag) return tag;
            items.push_back(std::move(*tag));
        }
        return storage_list(std::move(items));
    }
    case Value::null: break;
    }
    return std::unexpected("expected a value");
}

struct Projection {
    bool modern;
    bool lenient{}; // for external packs (project_pack_entry)
    Result project(const Json& node, Kind kind) const;

    Result sequence(const Json& node, Kind kind) const {
        if (node.kind() != Value::array) return std::unexpected("expected list");
        auto out = Tag::list(TagType::end);
        for (const auto& item : node.items()) {
            auto child = project(item, kind);
            if (!child) return std::unexpected(std::format("[{}]: {}", out.items().size(), child.error()));
            if (out.element() != TagType::end && out.element() != child->type())
                return std::unexpected("heterogeneous list");
            out.push(std::move(*child));
        }
        return out;
    }

    Result compound(const Json& node, Fields fields) const {
        if (node.kind() != Value::object) return std::unexpected("expected object");
        auto out = Tag::compound();
        std::size_t used = 0;
        for (const auto& field : fields) {
            const auto* value = node.find(field.name);
            if (lenient && field.kind == Kind::absent) continue;
            if (!value) {
                if (field.optional) continue;
                if (lenient && field.name == "decal") {
                    out.set("decal", Tag::boolean(false));
                    continue;
                }
                return std::unexpected(std::format("missing {}", field.name));
            }
            ++used;
            if (field.kind == Kind::omitted) continue;
            // The official servers leave out a default that a pack spells out.
            if (field.name == "death_message_type" && value->kind() == Value::string && value->as_string() == "default") continue;
            auto tag = field.list ? sequence(*value, field.kind) : project(*value, field.kind);
            if (!tag) return std::unexpected(std::format("{}: {}", field.name, tag.error()));
            out.set(std::string(field.name), std::move(*tag));
        }
        if (used != node.members().size() && !lenient) return std::unexpected("unexpected field in object");
        return out;
    }

    // Alternatives below have distinct sets of required keys. Choose by
    // structure first, so a bad value cannot silently change its NBT type.
    Result alternative(const Json& node, std::initializer_list<Fields> cases) const {
        if (node.kind() != Value::object) return std::unexpected("expected object");
        const Fields* selected = nullptr;
        for (const auto& fields : cases) {
            if (node.members().size() != fields.size()) continue;
            if (!std::ranges::all_of(fields, [&](const auto& field) { return node.find(field.name); })) continue;
            if (selected) return std::unexpected("ambiguous object shape");
            selected = &fields;
        }
        if (!selected && lenient) return any(node);
        if (!selected) return std::unexpected("unsupported object shape");
        return compound(node, *selected);
    }
};

bool is_integer(const Json& node) {
    return node.kind() == Value::number && std::trunc(node.as_number()) == node.as_number();
}

Result Projection::project(const Json& node, Kind kind) const {
    using enum Kind;
    const auto fields = [&](Fields members) { return compound(node, members); };
    const auto choice = [&](std::initializer_list<Fields> options) { return alternative(node, options); };
    const double number = node.as_number();
    if (lenient) {
        if (kind == colored || kind == translation) {
            // A text without style is sent as plain words.
            const auto* words = node.members().size() == 1 ? node.string("text") : nullptr;
            return words ? Result(Tag::string(*words)) : any(node);
        }
        // A list of entries, a sound with a range, damage by level, every key of a map.
        if (((kind == identifier || kind == reference || kind == text) && node.kind() != Value::string) ||
            (kind == real && node.kind() == Value::object) || kind == overrides || kind == state || kind == style || kind == light) return any(node);
    }
    switch (kind) {
    case boolean:
        if (node.kind() == Value::boolean) return Tag::boolean(node.as_bool());
        return std::unexpected("expected boolean");
    case integer:
        if (!is_integer(node) || number < std::numeric_limits<std::int32_t>::min() || number > std::numeric_limits<std::int32_t>::max())
            return std::unexpected("expected signed 32-bit integer");
        return Tag::int_(static_cast<std::int32_t>(number));
    case levels: // as the game data counts them
        if (!is_integer(node)) return std::unexpected("expected an integer");
        return Tag::int_(static_cast<std::int32_t>(std::clamp(number, -double(1 << 22), double(1 << 22))));
    case wide:
        // JSON numbers use double. Reject ambiguous large integers before conversion.
        if (!is_integer(node) || std::abs(number) >= 0x1p53) return std::unexpected("expected exact integer");
        return Tag::long_(static_cast<std::int64_t>(number));
    case real:
        if (node.kind() != Value::number || std::abs(number) > std::numeric_limits<float>::max() ||
            (number != 0 && static_cast<float>(number) == 0))
            return std::unexpected("expected representable float");
        return Tag::float_(static_cast<float>(number));
    case precise:
        if (node.kind() != Value::number) return std::unexpected("expected number");
        return Tag::double_(number);
    case text:
    case identifier:
    case reference: {
        if (node.kind() != Value::string) return std::unexpected("expected string");
        std::string_view value = node.as_string();
        if (kind == reference && value.starts_with('#')) value.remove_prefix(1);
        if (kind != text && !valid_name(value)) return std::unexpected("invalid identifier");
        if (protocol::nbt::to_modified_utf8(node.as_string()).size() > std::numeric_limits<std::uint16_t>::max())
            return std::unexpected("NBT string too long");
        return Tag::string(node.as_string());
    }
    case position: {
        if (node.kind() != Value::array || node.items().size() != 3) return std::unexpected("expected integer position");
        std::vector<std::int32_t> values;
        for (const auto& value : node.items()) {
            auto i = project(value, integer);
            if (!i) return std::unexpected(i.error());
            values.push_back(static_cast<std::int32_t>(i->integer()));
        }
        return Tag::int_array(std::move(values));
    }
    case omitted:
    case absent: return std::unexpected("field unavailable for protocol");
    case empty: return fields({});
    case typed: return fields({{"type", identifier}});
    case biome:
        return fields({{"effects", ambience}, {"has_precipitation", boolean}, {"temperature", real}, {"downfall", real},
                       optional("temperature_modifier", text), optional("carvers", omitted), optional("features", omitted),
                       optional("spawners", omitted), optional("spawn_costs", omitted), optional("creature_spawn_probability", omitted)});
    case ambience:
        return fields({optional("dry_foliage_color", modern ? integer : absent), optional("grass_color_modifier", text),
                       list("music", track, true), optional("music_volume", real), {"sky_color", integer}, optional("ambient_sound", identifier),
                       optional("grass_color", integer), optional("additions_sound", additions), optional("foliage_color", integer),
                       optional("particle", particle), {"water_fog_color", integer}, {"fog_color", integer}, {"water_color", integer},
                       optional("mood_sound", mood)});
    case track: return fields({{"data", music}, {"weight", integer}});
    case music: return fields({{"replace_current_music", boolean}, {"max_delay", integer}, {"sound", identifier}, {"min_delay", integer}});
    case mood: return fields({{"tick_delay", integer}, {"offset", precise}, {"sound", identifier}, {"block_search_extent", integer}});
    case additions: return fields({{"sound", identifier}, {"tick_chance", precise}});
    case particle: return fields({{"probability", real}, {"options", typed}});
    case chat: return fields({{"chat", decoration}, {"narration", decoration}});
    case decoration: return fields({{"translation_key", text}, optional("style", style), list("parameters", text)});
    case style: return fields({{"color", text}, {"italic", boolean}});
    case translation: return fields({{"translate", text}});
    case colored: return fields({{"color", text}, {"translate", text}});
    case trim_pattern:
        return fields({{"template_item", modern ? absent : identifier, modern}, {"description", translation}, {"asset_id", identifier}, {"decal", boolean}});
    case trim_material:
        return fields({optional("override_armor_assets", overrides), {"ingredient", modern ? absent : identifier, modern},
                       {"asset_name", text}, {"description", colored}});
    case overrides:
        return fields({optional("minecraft:diamond", text), optional("minecraft:gold", text),
                       optional("minecraft:iron", text), optional("minecraft:netherite", text)});
    case wolf:
        if (modern) return fields({{"assets", assets}, optional("spawn_conditions", omitted)});
        return fields({{"wild_texture", identifier}, {"angry_texture", identifier}, {"biomes", reference}, {"tame_texture", identifier}});
    case assets: return fields({{"tame", identifier}, {"angry", identifier}, {"wild", identifier}});
    case sounds:
        return fields({{"hurt_sound", identifier}, {"ambient_sound", identifier}, {"death_sound", identifier},
                       {"whine_sound", identifier}, {"pant_sound", identifier}, {"growl_sound", identifier}});
    case model: return fields({optional("model", text), {"asset_id", identifier}, optional("spawn_conditions", omitted)});
    case variant: return fields({{"asset_id", identifier}, optional("spawn_conditions", omitted)});
    case painting: return fields({optional("author", colored), {"width", integer}, {"asset_id", identifier}, optional("title", colored), {"height", integer}});
    case dimension:
        return fields({{"piglin_safe", boolean}, {"natural", boolean}, {"ambient_light", real}, {"monster_spawn_block_light_limit", integer},
                       {"infiniburn", reference}, {"respawn_anchor_works", boolean}, {"has_skylight", boolean}, {"bed_works", boolean},
                       {"effects", identifier}, optional("fixed_time", wide), {"has_raids", boolean}, {"logical_height", integer},
                       {"coordinate_scale", precise}, optional("cloud_height", modern ? integer : absent), {"monster_spawn_light_level", light},
                       {"min_y", integer}, {modern ? "has_ceiling" : "ultrawarm", boolean}, {modern ? "ultrawarm" : "has_ceiling", boolean},
                       {"height", integer}});
    case light:
        if (node.kind() == Value::number) return project(node, integer);
        return fields({{"min_inclusive", integer}, {"max_inclusive", integer}, {"type", identifier}});
    case damage:
        return fields({optional("effects", text), {"scaling", text}, {"exhaustion", real}, {"message_id", text},
                       optional("death_message_type", text)});
    case banner: return fields({{"translation_key", text}, {"asset_id", identifier}});
    case song: return fields({{"sound_event", identifier}, {"length_in_seconds", real}, {"description", translation}, {"comparator_output", integer}});
    case instrument: return fields({{"sound_event", identifier}, {"range", real}, {"description", translation}, {"use_duration", real}});
    case environment: return fields({{"type", identifier}, list("definitions", absent)});
    case instance:
        return fields({{"environment", identifier}, {"function", identifier}, {"max_ticks", integer}, {"type", identifier},
                       {"required", boolean}, {"structure", identifier}, {"setup_ticks", integer}});
    case dialog:
        return fields({{"external_title", translation}, {"button_width", integer}, {"columns", integer}, {"exit_action", button},
                       {"title", translation}, {"type", identifier}, optional("dialogs", reference)});
    case button: return fields({{"width", integer}, {"label", translation}});
    case enchantment:
        return fields({list("slots", text), optional("primary_items", reference), optional("effects", components), {"max_cost", cost},
                       {"min_cost", cost}, {"supported_items", reference}, {"max_level", integer}, {"description", translation},
                       {"anvil_cost", integer}, {"weight", integer}, optional("exclusive_set", reference)});
    case cost: return fields({{"per_level_above_first", levels}, {"base", levels}});
    case components: {
        const auto effects = [](std::string_view name, Kind item = conditional) { return list(name, item, true); };
        return fields({
            effects("minecraft:attributes", modifier), effects("minecraft:damage"), optional("minecraft:prevent_armor_change", empty),
            effects("minecraft:armor_effectiveness"), effects("minecraft:smash_damage_per_fallen_block"),
            effects("minecraft:projectile_spawned"), effects("minecraft:location_changed"), effects("minecraft:ammo_use"),
            effects("minecraft:knockback"), effects("minecraft:equipment_drops"), effects("minecraft:trident_return_acceleration"),
            effects("minecraft:fishing_luck_bonus"), effects("minecraft:fishing_time_reduction"), effects("minecraft:repair_with_xp"),
            effects("minecraft:projectile_spread"), effects("minecraft:projectile_piercing"), effects("minecraft:crossbow_charging_sounds", charging),
            optional("minecraft:trident_spin_attack_strength", level), effects("minecraft:block_experience"), effects("minecraft:item_damage"),
            optional("minecraft:prevent_equipment_drop", empty), effects("minecraft:damage_protection"), effects("minecraft:post_attack"),
            effects("minecraft:damage_immunity", immunity), effects("minecraft:tick"), effects("minecraft:projectile_count"),
            optional("minecraft:crossbow_charge_time", level), effects("minecraft:trident_sound", identifier), effects("minecraft:hit_block"),
        });
    }
    case modifier: return fields({{"amount", level}, {"id", identifier}, {"attribute", identifier}, {"operation", text}});
    case charging: return fields({{"start", identifier}, {"end", identifier}});
    case conditional:
        return fields({optional("requirements", condition), optional("enchanted", text), {"effect", effect}, optional("affected", text)});
    case immunity: return fields({{"requirements", condition}, {"effect", empty}});
    case level:
        if (node.kind() == Value::number) return project(node, real);
        return choice({
            {{"added", real}, {"type", identifier}}, {{"amount", level}, {"type", identifier}},
            {{"min", real}, {"max", real}, {"type", identifier}, {"value", level}},
            {{"per_level_above_first", real}, {"type", identifier}, {"base", real}},
            {{"type", identifier}, {"numerator", level}, {"denominator", level}},
            {{"type", identifier}, {"value", level}}, {list("values", real), {"type", identifier}, {"fallback", level}},
        });
    case pitch:
        if (node.kind() == Value::number) return project(node, real);
        return fields({{"min_inclusive", real}, {"max_exclusive", real}, {"type", identifier}});
    case effect:
        return choice({
            {{"amount", level}, {"id", identifier}, {"attribute", identifier}, {"type", identifier}, {"operation", text}},
            {{"amount", level}, {"type", identifier}}, {{"chance", level}, {"type", identifier}},
            {{"block_interaction", text}, {"immune_blocks", reference}, {"sound", identifier}, {"knockback_multiplier", level},
             {"large_particle", typed}, {"radius", real}, {"type", identifier}, {"small_particle", typed}},
            {{"damage_type", identifier}, {"max_damage", real}, {"min_damage", real}, {"type", identifier}},
            {{"duration", level}, {"type", identifier}}, {list("effects", effect), {"type", identifier}},
            {{"factor", real}, {"type", identifier}},
            {{"horizontal_position", typed}, {"particle", typed}, {"vertical_velocity", velocity}, {"vertical_position", position_provider},
             {"type", identifier}, {"speed", real}, {"horizontal_velocity", horizontal_velocity}},
            {{"min_amplifier", real}, {"to_apply", reference}, {"min_duration", real}, {"type", identifier},
             {"max_duration", level}, {"max_amplifier", real}},
            {{"predicate", predicate}, {"trigger_game_event", identifier}, {"offset", position}, {"block_state", block_state},
             {"radius", level}, {"type", identifier}, {"height", real}},
            {{"type", identifier}, {"entity", reference}}, {{"type", identifier}, {"value", level}},
            {{"volume", real}, {"sound", identifier}, {"pitch", pitch}, {"type", identifier}},
        });
    case condition:
        return choice({
            {{"condition", identifier}, {"active", boolean}}, {{"condition", identifier}, {"block", identifier}},
            {{"condition", identifier}, {"chance", level}}, {{"condition", identifier}, {"term", condition}},
            {{"condition", identifier}, list("terms", condition)}, {{"condition", identifier}, {"thundering", boolean}},
            {{"predicate", predicate}, {"condition", identifier}}, {{"predicate", predicate}, {"condition", identifier}, {"entity", text}},
        });
    case predicate:
        return choice({
            {{"blocks", reference}, {"type", identifier}}, {{"can_see_sky", boolean}}, {{"flags", flag}},
            {{"flags", flag}, {"movement", motion}}, {{"flags", flag}, {"movement_affected_by", location}},
            {{"is_direct", boolean}}, {{"items", reference}}, {{"location", location}}, {{"movement_affected_by", location}},
            {{"offset", position}, {"tag", identifier}, {"type", identifier}},
            {{"periodic_tick", integer}, {"flags", flag}, {"movement_affected_by", location}, {"movement", motion}},
            {list("predicates", predicate), {"type", identifier}}, {list("tags", tag)}, {{"type", reference}},
            {{"type", identifier}, {"fluids", reference}}, {{"vehicle", empty}},
        });
    case position_provider: return fields({optional("offset", real), {"type", identifier}});
    case velocity: return fields({optional("base", real)});
    case horizontal_velocity: return fields({optional("movement_scale", real)});
    case flag: return fields({optional("is_flying", boolean), optional("is_on_ground", boolean)});
    case motion: return choice({{{"horizontal_speed", minimum}}, {{"fall_distance", minimum}}});
    case minimum: return fields({{"min", precise}});
    case location: return choice({{{"block", block}}, {{"can_see_sky", boolean}}});
    case block: return fields({{"blocks", reference}});
    case tag: return fields({{"expected", boolean}, {"id", identifier}});
    case block_state: return fields({{"state", state}, {"type", identifier}});
    case state: return fields({{"Properties", properties}, {"Name", identifier}});
    case properties: return fields({{"age", text}});
    }
    return std::unexpected("unsupported field");
}

Result parse_entry(bool modern, const Registry& registry, std::string_view name, std::string_view json, bool lenient = false) {
    const auto fail = [&](std::string_view error) {
        return std::unexpected(std::format("{} {}: {}", registry.key, name.substr(0, 128), error));
    };
    if (!valid_name(name) || !name.contains(':')) return std::unexpected(std::format("{}: invalid entry identifier", registry.key));
    if (json.size() > max_source) return fail("definition too large");
    if (!protocol::utf16_units(json)) return fail("invalid UTF-8");
    const auto parsed = Json::parse(json, max_depth);
    if (!parsed) return fail(parsed.error());
    auto remaining = max_nodes;
    if (auto ok = validate(*parsed, remaining); !ok) return fail(ok.error());
    auto result = Projection{modern, lenient}.project(*parsed, registry.kind);
    if (!result) return fail(result.error());
    return result;
}

} // namespace

Result project_registry_entry(std::int32_t version, std::string_view registry, std::string_view entry, std::string_view json) {
    if (version != 769 && version != 772) return std::unexpected("unsupported configuration protocol");
    const auto item = std::ranges::find(definitions, registry, &Registry::key);
    if (item == std::end(definitions) || (item->newer && version != 772))
        return std::unexpected("unsupported configuration registry");
    return parse_entry(version == 772, *item, entry, json);
}

Result project_pack_entry(std::int32_t version, std::string_view registry, std::string_view entry, std::string_view json) {
    const auto item = std::ranges::find(definitions, registry, &Registry::key);
    if (item == std::end(definitions) || (item->newer && version != 772))
        return std::unexpected("unsupported configuration registry");
    return parse_entry(version == 772, *item, entry, json, true);
}

std::expected<PackRegistries, std::string> project_pack_registries(
    std::int32_t version, const data::DataPacks& packs, std::span<const RegistryEntries> registries,
    std::span<const std::byte> dialogs, std::span<const std::byte> own_dialogs) {
    const Wire wire(version);
    PackRegistries out{packs.fingerprint(), {registries.begin(), registries.end()}, {}, {}};
    std::size_t total = 0;
    const auto keep = [&](std::vector<protocol::Bytes>& list, protocol::Bytes packet) {
        total += packet.size();
        const bool fits = packet.size() <= max_packet && total <= 2 * max_total;
        list.push_back(std::move(packet));
        return fits;
    };
    for (const auto& registry : registries) {
        const auto kind = registry.registry.substr(registry.registry.find(':') + 1);
        const auto definition = std::ranges::find(definitions, registry.registry, &Registry::key);
        const auto* resources = packs.resources(kind);
        if (definition == std::end(definitions) || !resources)
            return std::unexpected(std::format("{}: no definitions", registry.registry));
        if (registry.registry == "minecraft:dialog") {
            const protocol::Bytes packet(dialogs.begin(), dialogs.end());
            if (!keep(out.full, packet) || !keep(out.shared, protocol::Bytes(own_dialogs.begin(), own_dialogs.end())))
                return std::unexpected("dialog configuration budget exceeded");
            continue;
        }
        std::vector<std::pair<std::string_view, std::optional<Tag>>> known;
        RegistryData all{registry.registry, {}};
        for (const auto name : registry.entries) {
            const auto found = resources->find(std::string(name));
            if (found == resources->end()) return std::unexpected(std::format("{}: missing entry {}", registry.registry, name));
            const bool own = packs.external(kind, name);
            auto tag = parse_entry(version == 772, *definition, name, found->second, own);
            if (!tag) return std::unexpected(tag.error());
            known.emplace_back(name, own ? std::optional(*tag) : std::nullopt);
            all.entries.emplace_back(name, std::move(*tag));
        }
        if (!keep(out.full, wire.registry_data(all.registry, all.entries)) || !keep(out.shared, wire.registry_data(registry.registry, known)))
            return std::unexpected(std::format("{}: configuration packet budget exceeded", registry.registry));
    }
    return out;
}

std::expected<std::vector<protocol::Bytes>, std::string> project_registries(
    std::int32_t version, const data::DataPacks& packs, std::span<const RegistryEntries> registries) {
    return project_registries(version, packs, registries, {});
}

std::expected<std::vector<protocol::Bytes>, std::string> project_registries(
    std::int32_t version, const data::DataPacks& packs, std::span<const RegistryEntries> registries, std::string_view experiment) {
    const auto* canonical = synced_registries(version);
    if (!canonical || (version != 769 && version != 772)) return std::unexpected("unsupported configuration protocol");
    // A user directory could also be named vanilla. Compare the digest
    // already computed by DataPacks to compatibility/versions/java-*.json.
    const std::string_view expected = version == 769
        ? "1066970b09e9c671844572291c4a871cc1ac2b85838bf7004fa0e778e10f1358"
        : "2349d9a8f0d4be2c40e7692890ef46a4b07015e7955b075460d02793be7fbbe7";
    const auto& stack = packs.packs();
    if (packs.builtin_experiment() != experiment || !builtin_stack(packs) || stack.front().sha256 != expected)
        return std::unexpected("complete configuration requires the selected built-in packs from the verified jar");
    const bool modern = version == 772;
    const Wire wire(version);
    std::vector<protocol::Bytes> result;
    std::size_t total = 0, source_bytes = 0;
    for (const auto& registry : definitions) {
        if (registry.newer && !modern) continue;
        if (registries.empty() || registries.front().registry != registry.key)
            return std::unexpected(std::format("expected registry {} in configuration order", registry.key));
        const auto& names = registries.front().entries;
        const auto* resources = packs.resources(registry.key.substr(registry.key.find(':') + 1));
        if (!resources || resources->empty() || names.size() != resources->size())
            return std::unexpected(std::format("{}: incomplete registry", registry.key));
        // The same keys in a different order mean different numeric IDs.
        // Additional core registries follow DataPacks' sorted resource keys.
        const auto same_ids = [&] {
            if (registry.kind == Kind::enchantment) return names == enchantment_registry().entries;
            const auto base = std::ranges::find(*canonical, registry.key, &RegistryEntries::registry);
            if (base != canonical->end()) return names == base->entries;
            return std::ranges::equal(names, *resources, {}, {}, [](const auto& kv) -> std::string_view { return kv.first; });
        };
        if (!same_ids()) return std::unexpected(std::format("{}: entry IDs do not match the standard layout", registry.key));
        RegistryData data{registry.key, {}};
        data.entries.reserve(names.size());
        for (const auto& name : names) {
            const auto found = resources->find(std::string(name));
            if (found == resources->end()) return std::unexpected(std::format("{}: missing entry {}", registry.key, name));
            const auto& json = found->second;
            if (json.size() > max_total - source_bytes) return std::unexpected(std::format("{}: oversized registry source", registry.key));
            source_bytes += json.size();
            auto tag = parse_entry(modern, registry, name, json);
            if (!tag) return std::unexpected(tag.error());
            data.entries.emplace_back(name, std::move(*tag));
        }
        auto packet = wire.registry_data(data.registry, data.entries);
        if (packet.size() > max_packet || packet.size() > max_total - total)
            return std::unexpected(std::format("{}: configuration packet budget exceeded", registry.key));
        total += packet.size();
        result.push_back(std::move(packet));
        registries = registries.subspan(1);
    }
    if (!registries.empty()) return std::unexpected("unexpected trailing configuration registry");
    return result;
}
} // namespace circuit::server
