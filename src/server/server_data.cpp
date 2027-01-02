// SPDX-License-Identifier: AGPL-3.0-only
#include "enchantment_script.hpp"
#include "biome_flowers.hpp"
#include "server_data.hpp"
#include <circuit/contracts/villager.hpp>
#include "banner_data.hpp"
#include "banner_io.hpp"
#include "reward_tables.hpp"
#include "registry_projection.hpp"
#include "dialog_pack.hpp"
#include <circuit/contracts/command_storage.hpp>
#include <circuit/server/data_report.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <circuit/gameplay/block.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/enchantments.hpp>
#include <circuit/gameplay/equipment.hpp>
#include <circuit/gameplay/item_resistance.hpp>
#include <circuit/gameplay/player.hpp>
#include "arrow_effects.hpp"
#include "egg_data.hpp"
#include "fish_bucket.hpp"
#include "hive_data.hpp"
#include "fishing_loot.hpp"
#include "bonus_loot.hpp"
#include "reward_program.hpp"
#include "trial_data.hpp"
#include "item_argument.hpp"
#include "placed_container.hpp"
#include "instruments.hpp"
#include "jukebox_songs.hpp"
#include "splash_effects.hpp"
#include "potion_label.hpp"
#include "consumption.hpp"
#include "item_consumption.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/gameplay/potions.hpp>
#include <circuit/protocol/content.hpp>
#include <algorithm>
#include <functional>
#include <array>
#include <cctype>
#include <format>
#include <initializer_list>
#include <iostream>
#include <map>
#include <mutex>
#include <ranges>
#include <set>
#include <span>
#include <stdexcept>
#include <tuple>
#include <unordered_map>

namespace circuit::server {
namespace {
void bind_block_rewards(gameplay::GameData& game, LootCompilation& loot, const data::DataPacks& packs, std::string_view release, bool live) {
    namespace registry = gameplay::registry;
    const auto* tables = packs.resources("loot_table");
    // Use one program for the entire table, including any referenced tables.
    // Under the older rule sets such a block keeps dropping what it did without.
    // Keep the original diagnostic if the general compiler cannot resolve it.
    if (live) std::erase_if(loot.refusals_by_block, [&](const auto& row) {
        const auto& [id, reason] = row;
        if (reason != "function minecraft:copy_components" && reason != "entry minecraft:loot_table") return false;
        std::string name(registry::game_name(id));
        if (name == "beehive" || name == "bee_nest" || name == "decorated_pot") return false;
        // An explicit wall table still owns the block if compilation failed.
        if (const auto wall = name.find("wall_"); wall != std::string::npos && tables && !tables->contains("minecraft:blocks/" + name))
            name.erase(wall, 5);
        const auto it = game.reward_tables.find("minecraft:blocks/" + name);
        if (it == game.reward_tables.end()) return false;
        const auto& program = it->second;
        auto& table = game.block_loot[id];
        table.sequence = program->sequence();
        table.sequence_hash = program->sequence_hash();
        table.program = program;
        if (!--loot.refused.at(reason)) loot.refused.erase(reason);
        return true;
    });
    // Keep the block compiler's validation for command lookups and reloads.
    constexpr std::string_view prefix = "minecraft:blocks/";
    std::erase_if(game.reward_tables, [&](const auto& row) {
        if (!row.first.starts_with(prefix)) return false;
        const auto id = registry::find_block(release, "minecraft:" + row.first.substr(prefix.size()));
        return !id || !game.block_loot.contains(*id);
    });
}

// The fluid registry in id order (minecraft.wiki "Fluid", data values).
constexpr std::array<std::string_view, 5> fluids{"minecraft:empty", "minecraft:flowing_water", "minecraft:water",
                                                 "minecraft:flowing_lava", "minecraft:lava"};

// Static protocol IDs from reports/registries.json, generated with --reports
// from the verified operator jars. Cat variants use synchronized IDs on 772.
constexpr std::string_view game_events[]{
    "minecraft:block_activate", "minecraft:block_attach", "minecraft:block_change", "minecraft:block_close",
    "minecraft:block_deactivate", "minecraft:block_destroy", "minecraft:block_detach", "minecraft:block_open",
    "minecraft:block_place", "minecraft:container_close", "minecraft:container_open", "minecraft:drink",
    "minecraft:eat", "minecraft:elytra_glide", "minecraft:entity_damage", "minecraft:entity_die",
    "minecraft:entity_dismount", "minecraft:entity_interact", "minecraft:entity_mount", "minecraft:entity_place",
    "minecraft:entity_action", "minecraft:equip", "minecraft:explode", "minecraft:flap", "minecraft:fluid_pickup",
    "minecraft:fluid_place", "minecraft:hit_ground", "minecraft:instrument_play", "minecraft:item_interact_finish",
    "minecraft:item_interact_start", "minecraft:jukebox_play", "minecraft:jukebox_stop_play",
    "minecraft:lightning_strike", "minecraft:note_block_play", "minecraft:prime_fuse", "minecraft:projectile_land",
    "minecraft:projectile_shoot", "minecraft:sculk_sensor_tendrils_clicking", "minecraft:shear", "minecraft:shriek",
    "minecraft:splash", "minecraft:step", "minecraft:swim", "minecraft:teleport", "minecraft:unequip",
    "minecraft:resonate_1", "minecraft:resonate_2", "minecraft:resonate_3", "minecraft:resonate_4",
    "minecraft:resonate_5", "minecraft:resonate_6", "minecraft:resonate_7", "minecraft:resonate_8",
    "minecraft:resonate_9", "minecraft:resonate_10", "minecraft:resonate_11", "minecraft:resonate_12",
    "minecraft:resonate_13", "minecraft:resonate_14", "minecraft:resonate_15",
};
constexpr std::string_view cats_769[]{
    "minecraft:tabby", "minecraft:black", "minecraft:red", "minecraft:siamese", "minecraft:british_shorthair",
    "minecraft:calico", "minecraft:persian", "minecraft:ragdoll", "minecraft:white", "minecraft:jellie",
    "minecraft:all_black",
};
constexpr std::string_view points_769[]{
    "minecraft:armorer", "minecraft:butcher", "minecraft:cartographer", "minecraft:cleric", "minecraft:farmer",
    "minecraft:fisherman", "minecraft:fletcher", "minecraft:leatherworker", "minecraft:librarian", "minecraft:mason",
    "minecraft:shepherd", "minecraft:toolsmith", "minecraft:weaponsmith", "minecraft:home", "minecraft:meeting",
    "minecraft:beehive", "minecraft:bee_nest", "minecraft:nether_portal", "minecraft:lodestone",
    "minecraft:lightning_rod",
};
constexpr auto points_772 = [] {
    std::array<std::string_view, std::size(points_769) + 1> out{};
    const auto end = std::ranges::copy(points_769, out.begin()).out;
    *end = "minecraft:test_instance";
    std::iter_swap(end - 1, end); // before lightning_rod
    return out;
}();

std::span<const std::string_view> tag_entries(std::string_view registry, std::int32_t protocol,
                                             const std::vector<RegistryEntries>& registries) {
    if (registry == "fluid") return fluids;
    if (registry == "game_event") return game_events;
    if (registry == "cat_variant" && protocol == 769) return cats_769;
    if (registry == "point_of_interest_type") {
        if (protocol == 769) return points_769;
        return points_772;
    }
    for (const auto& r : registries)
        if (r.registry.substr(r.registry.find(':') + 1) == registry) return r.entries;
    return {};
}

bool lists_tags(std::string_view registry, std::int32_t protocol, const std::vector<RegistryEntries>& registries) {
    return registry == "block" || registry == "item" || registry == "entity_type" || !tag_entries(registry, protocol, registries).empty();
}

std::optional<std::int32_t> number(std::string_view registry, std::string_view entry, const protocol::ContentTables& tables,
                                   const std::vector<RegistryEntries>& registries) {
    if (registry == "block") return tables.block_id(entry);
    if (registry == "item") return tables.item_id(entry);
    if (registry == "entity_type") return tables.entity_type(entry);
    const auto names = tag_entries(registry, tables.protocol(), registries);
    const auto it = std::ranges::find(names, entry);
    if (it == names.end()) return std::nullopt;
    return static_cast<std::int32_t>(it - names.begin());
}

// Additional 772 registries in configuration order. The core client can
// supply only the original definitions. SHA-256 values identify the five
// JSON resources in the verified 1.21.8 operator jar after pack resolution.
struct CoreEntry {
    std::string_view name;
    std::string_view sha256;
};
struct CoreRegistry {
    std::string_view registry;
    std::vector<CoreEntry> entries;
};
const CoreRegistry additional_772[]{
    {"minecraft:test_environment", {
        {"minecraft:default", "58d30b5d9e27ec5049131f755fa204fd01de7187dc21de950e090b88afa5d9bd"},
    }},
    {"minecraft:test_instance", {
        {"minecraft:always_pass", "3935558aab8b6f68f3fa1557e0ca3a769548daedcf6228e4baef1c9dc57b3732"},
    }},
    {"minecraft:dialog", {
        {"minecraft:custom_options", "ca7a406bb2e2dc7c6a84355c5adaaba965c7d5d47a9d1efda0398bca17ba4d22"},
        {"minecraft:quick_actions", "95391a729b739ffc9adc719b44e7908066b7683a08a4b3833fecc890a99ff314"},
        {"minecraft:server_links", "e2fd89b0980bb0735806d5be6d344839f05098a5a53f6a2aa3195baaeea95964"},
    }},
};

// Damage types of packs. Each wounds as the game's own type whose tags
// match best (minecraft.wiki "Damage type" and "Damage type tag").
// The sizes of the paintings and what the painting item may hang.
void read_pack_paintings(const contracts::VersionBundle& bundle, data::DataPacks& packs, std::vector<RegistryEntries>& registries,
                         gameplay::GameData& game) {
    const auto registry = std::ranges::find(registries, "minecraft:painting_variant", &RegistryEntries::registry);
    const auto* defined = packs.resources("painting_variant");
    const auto* placeable = packs.ordered_tag("painting_variant", "minecraft:placeable");
    if (registry == registries.end() || !defined) return;
    for (const auto name : registry->entries) {
        std::uint8_t size{};
        if (const auto found = defined->find(std::string(name)); found != defined->end() && packs.external("painting_variant", name)) {
            const auto json = auth::Json::parse(found->second);
            const auto side = [&](const char* key) {
                const auto* value = json ? json->find(key) : nullptr;
                return value && value->kind() == auth::Json::Kind::number ? std::clamp(static_cast<int>(value->as_number()), 1, 16) : 1;
            };
            size = static_cast<std::uint8_t>((side("width") - 1) | (side("height") - 1) << 4);
            const auto own = contracts::painting_index(name, 772);
            if (own && !size && contracts::paintings[*own].width * contracts::paintings[*own].height > 1)
                packs.note(std::format("painting_variant {} keeps its size, for a smaller one is not supported", name));
        }
        registry->sizes.push_back(size);
    }
    if (!placeable) return;
    const auto ctx = component_context(bundle, registries);
    std::vector<contracts::Hung> choices;
    for (const auto& name : *placeable)
        if (const auto id = ctx.id_of("painting_variant", name); id && *id < UINT8_MAX) choices.push_back(ctx.painting(name));
    const auto own = [&](const contracts::Hung& h) {
        return !h.size && h.variant < std::size(contracts::paintings) && contracts::paintings[h.variant].placeable;
    };
    const auto count = std::ranges::count_if(contracts::paintings, &contracts::Canvas::placeable) - (bundle.protocol == 769);
    if (!std::ranges::all_of(choices, own) || std::ssize(choices) != count) game.placeable_paintings = std::move(choices);
}

void read_pack_damage(const data::DataPacks& packs, const std::vector<RegistryEntries>& registries, gameplay::GameData& game) {
    using gameplay::Harm;
    using Scaling = gameplay::GameData::PackDamage::Scaling;
    const auto registry = std::ranges::find(registries, "minecraft:damage_type", &RegistryEntries::registry);
    const auto* defined = packs.resources("damage_type");
    if (registry == registries.end() || !defined) return;
    for (const auto& [name, text] : *defined) {
        // A replaced type of the game's own keeps its rules.
        if (!packs.external("damage_type", name) || gameplay::player::harm_of(name)) continue;
        const auto json = auth::Json::parse(text);
        const auto* message = json ? json->string("message_id") : nullptr;
        const auto number = registry_index(registries, "minecraft:damage_type", name);
        if (!message || !number || *number >= 65535) continue;
        const auto tagged = [&](std::string_view tag) {
            const auto* members = packs.tag("damage_type", "minecraft:" + std::string(tag));
            return members && std::ranges::contains(*members, name);
        };
        gameplay::GameData::PackDamage type{name, "death.attack." + *message};
        const bool bare = tagged("bypasses_armor");
        type.like = tagged("bypasses_invulnerability") ? Harm::kill :
            tagged("is_fire") ? bare ? Harm::on_fire : Harm::in_fire :
            tagged("is_drowning") ? Harm::drown :
            tagged("is_freezing") ? Harm::freeze :
            tagged("is_fall") ? Harm::stalagmite :
            bare ? tagged("bypasses_resistance") || tagged("bypasses_effects") ? Harm::starve : Harm::generic : Harm::sting;
        const auto* scaling = json->string("scaling");
        type.scaling = !scaling || *scaling == "never" ? Scaling::never :
            *scaling == "always" ? Scaling::always : Scaling::living;
        type.pushes = !tagged("no_knockback");
        type.number = static_cast<std::uint16_t>(*number);
        game.pack_damage.emplace(name, std::move(type));
    }
}

// Names of entries that packs add live as long as the process. A command
// context or a saved table can outlive the stack that named them.
std::string_view intern(const std::string& name) {
    static std::mutex guard;
    static std::set<std::string, std::less<>> names;
    const std::scoped_lock lock(guard);
    return *names.insert(name).first;
}

// Entries of external packs follow the game's own, whose numbers saved
// items and chunks rely on. Among themselves they go by path and then by
// name space, as the official servers order a registry.
std::expected<void, std::string> append_pack_entries(data::DataPacks& packs, const std::vector<std::string>& numbered,
                                                     std::int32_t protocol, std::vector<RegistryEntries>& registries) {
    for (const auto& line : numbered) {
        const auto space = line.find(' ');
        const auto kind = line.substr(0, space), name = space == line.npos ? std::string() : line.substr(space + 1);
        const auto registry = std::ranges::find(registries, kind, [](const auto& r) { return r.registry.substr(r.registry.find(':') + 1); });
        if (registry == registries.end() || !std::ranges::contains(data::pack_registries(protocol), std::string_view(kind)) ||
            !contracts::valid_storage_id(name))
            return std::unexpected("unreadable entry order: " + line.substr(0, 200));
        if (std::ranges::contains(registry->entries, name)) continue;
        const auto* defined = packs.resources(kind);
        if (!defined) return std::unexpected(std::format("no definitions for {}", registry->registry));
        if (!defined->contains(name)) {
            packs.note(std::format("{} {} has no definition any more", kind, name));
            registry->lost.push_back(intern(name));
            packs.stand_in(kind, name, kind == "enchantment"
                ? std::format(R"({{"description":"{}","supported_items":[],"weight":1,"max_level":255,"min_cost":{{"base":1,"per_level_above_first":0}},"max_cost":{{"base":1,"per_level_above_first":0}},"anvil_cost":0,"slots":[]}})", name)
                : defined->at(std::string(registry->entries.front())));
        }
        registry->entries.push_back(intern(name));
    }
    for (const auto kind : data::pack_registries(protocol)) {
        const auto registry = std::ranges::find(registries, kind, [](const auto& r) { return r.registry.substr(r.registry.find(':') + 1); });
        const auto* defined = packs.resources(kind);
        if (registry == registries.end() || !defined) continue;
        std::vector<std::pair<std::string_view, std::string_view>> added; // path, name
        for (const auto& [name, json] : *defined) {
            if (!packs.external(kind, name)) continue;
            // An entry no client could read keeps an official server from starting.
            if (const auto read = project_pack_entry(protocol, registry->registry, name, json); !read) return std::unexpected(read.error());
            if (!std::ranges::contains(registry->entries, name)) added.emplace_back(std::string_view(name).substr(name.find(':') + 1), name);
        }
        if (added.size() > 4096) return std::unexpected(std::format("{}: too many entries", registry->registry));
        std::ranges::sort(added);
        for (const auto& [path, name] : added) registry->entries.push_back(intern(std::string(name)));
    }
    return {};
}

std::expected<void, std::string> append_core_registries(const data::DataPacks& packs, std::vector<RegistryEntries>& registries,
                                                       dialog::Pack& dialogs) {
    for (const auto& core : additional_772) {
        const auto* defined = packs.resources(core.registry.substr(core.registry.find(':') + 1));
        if (!defined || defined->empty()) continue;
        RegistryEntries sent{core.registry, {}};
        if (core.registry == "minecraft:dialog") {
            if (defined->size() > 4096) return std::unexpected("dialog registry entry budget exceeded");
            dialogs.names.reserve(defined->size());
            for (const auto& [name, json] : *defined) {
                if (!contracts::valid_storage_id(name)) return std::unexpected("invalid dialog id: " + name);
                const auto entry = std::ranges::find(core.entries, name, &CoreEntry::name);
                const bool original = entry != core.entries.end() &&
                    storage::sha256_hex(std::as_bytes(std::span(json))) == entry->sha256;
                dialogs.names.push_back(name);
                dialogs.core.push_back(original);
                dialogs.extended |= !original;
            }
            for (const auto& name : dialogs.names) sent.entries.push_back(name);
            registries.push_back(std::move(sent));
            continue;
        }
        for (const auto& [name, json] : *defined) {
            const auto entry = std::ranges::find(core.entries, name, &CoreEntry::name);
            if (packs.external(core.registry.substr(core.registry.find(':') + 1), name)) {
                sent.entries.push_back(intern(name));
                continue;
            }
            if (entry == core.entries.end())
                return std::unexpected(std::format("{}: new entry {} cannot be synchronized by name", core.registry, name));
            if (storage::sha256_hex(std::as_bytes(std::span(json))) != entry->sha256)
                return std::unexpected(std::format("{}: modified entry {} requires a full definition", core.registry, name));
            sent.entries.push_back(entry->name);
        }
        registries.push_back(std::move(sent));
    }
    return {};
}

// Tool and harvest tier of the blocks without rules of their own, from the
// mineable and needs-tool block tags. A block that needs a tool of another
// kind (a sword, shears) keeps that from the public data; otherwise the
// tier is the higher of the tags' and the public data's.
std::unordered_map<std::uint32_t, gameplay::BlockTool> block_tools(const data::DataPacks& packs, std::string_view release) {
    namespace registry = gameplay::registry;
    std::unordered_map<std::uint32_t, gameplay::BlockTool> out;
    const auto tagged = [&](std::string_view tag) {
        std::set<std::string> names;
        if (const auto* t = packs.tag("block", tag)) names.insert(t->begin(), t->end());
        return names;
    };
    const std::array<std::pair<registry::Tool, std::set<std::string>>, 4> mineable{{
        {registry::Tool::pickaxe, tagged("minecraft:mineable/pickaxe")},
        {registry::Tool::axe, tagged("minecraft:mineable/axe")},
        {registry::Tool::shovel, tagged("minecraft:mineable/shovel")},
        {registry::Tool::hoe, tagged("minecraft:mineable/hoe")},
    }};
    const std::array<std::pair<std::uint8_t, std::set<std::string>>, 3> needs{{
        {4, tagged("minecraft:needs_diamond_tool")}, {3, tagged("minecraft:needs_iron_tool")}, {2, tagged("minecraft:needs_stone_tool")},
    }};
    for (std::uint32_t b = 0; b < registry::block_count(); ++b) {
        if (gameplay::modeled_block(b)) continue;
        const auto name = "minecraft:" + std::string(registry::game_name(b));
        if (registry::find_block(release, name) != b) continue;
        const auto info = registry::block(b);
        gameplay::BlockTool t;
        for (const auto& [tool, names] : mineable)
            if (names.contains(name)) {
                t.tool = tool;
                break;
            }
        for (const auto& [tier, names] : needs)
            if (names.contains(name)) {
                t.tier = tier;
                break;
            }
        t.tier = info.tier == registry::other_tool_tier ? info.tier : std::max(t.tier, info.tier);
        out.emplace(b, t);
    }
    return out;
}
} // namespace

const std::string& ServerData::fingerprint() const {
    static const std::string none{"none"};
    return packs ? packs->fingerprint() : none;
}

namespace {
// The first number of an enchantment outside the range of its format
// (minecraft.wiki "Enchantment definition"), or null.
const char* enchantment_fault(const auth::Json& json) {
    struct Range { const char* name; double low, high; };
    for (const auto& [name, low, high] : {Range{"max_level", 1, 255}, {"weight", 1, 1024}, {"anvil_cost", 0, INT32_MAX}}) {
        const auto* value = json.find(name);
        if (value && (value->kind() != auth::Json::Kind::number || !(value->as_number() >= low && value->as_number() <= high))) return name;
    }
    return nullptr;
}
// Part of a cost by level. No offer comes near the bound, and the sum for the
// highest level fits an integer.
std::int32_t level_cost(const auth::Json& value) {
    constexpr double bound = 1 << 22;
    const auto cost = value.as_number();
    return std::isnan(cost) ? 0 : static_cast<std::int32_t>(std::clamp(cost, -bound, bound));
}

// A level-based value of an enchantment's data (minecraft.wiki
// "Enchantment definition"): a number, or a compound by its type.
std::optional<gameplay::enchantments::LevelValue> level_value(const auth::Json& json) {
    using gameplay::enchantments::LevelValue;
    using Kind = LevelValue::Kind;
    LevelValue v;
    if (json.kind() == auth::Json::Kind::number) {
        v.a = static_cast<float>(json.as_number());
        return v;
    }
    const auto* type = json.find("type");
    if (!type || type->kind() != auth::Json::Kind::string) return std::nullopt;
    const auto number = [&](const char* key) -> std::optional<float> {
        const auto* f = json.find(key);
        if (!f || f->kind() != auth::Json::Kind::number) return std::nullopt;
        return static_cast<float>(f->as_number());
    };
    const auto nested = [&](const char* key) -> bool {
        const auto* f = json.find(key);
        auto part = f ? level_value(*f) : std::nullopt;
        if (!part) return false;
        v.parts.push_back(std::move(*part));
        return true;
    };
    const auto t = type->as_string();
    if (t == "minecraft:constant" || t == "constant") {
        const auto value = number("value");
        if (!value) return std::nullopt;
        v.a = *value;
    } else if (t == "minecraft:linear" || t == "linear") {
        const auto base = number("base"), per = number("per_level_above_first");
        if (!base || !per) return std::nullopt;
        v.kind = Kind::linear;
        v.a = *base;
        v.b = *per;
    } else if (t == "minecraft:levels_squared" || t == "levels_squared") {
        const auto added = number("added");
        if (!added) return std::nullopt;
        v.kind = Kind::levels_squared;
        v.a = *added;
    } else if (t == "minecraft:fraction" || t == "fraction") {
        v.kind = Kind::fraction;
        if (!nested("numerator") || !nested("denominator")) return std::nullopt;
    } else if (t == "minecraft:clamped" || t == "clamped") {
        const auto min = number("min"), max = number("max");
        v.kind = Kind::clamped;
        if (!min || !max || !(*min <= *max) || !nested("value")) return std::nullopt;
        v.a = *min;
        v.b = *max;
    } else if (t == "minecraft:lookup" || t == "lookup") {
        v.kind = Kind::lookup;
        const auto* values = json.find("values");
        if (!values || values->kind() != auth::Json::Kind::array || !nested("fallback")) return std::nullopt;
        for (const auto& e : values->items()) {
            if (e.kind() != auth::Json::Kind::number) return std::nullopt;
            v.values.push_back(static_cast<float>(e.as_number()));
        }
    } else if (t == "minecraft:exponent" || t == "exponent") {
        v.kind = Kind::exponent;
        if (!nested("base") || !nested("power")) return std::nullopt;
    } else {
        return std::nullopt;
    }
    return v;
}

// A damage effect's requirement (its `requirements`), of the forms
// DamageRequirement knows; nullopt for another form, a predicate on more
// than the damage type's tags and (where `direct_known`, for attacks)
// whether it is direct, an entity predicate on more than the type of
// `this`, the attacker or the direct attacker, a tag the packs do not
// define, or a random chance where Circuit draws none (`chance_known`: for
// post-attack effects) or of a chance other than a number, a constant or
// the enchantment's level-based value (enchantment_level).
std::optional<gameplay::enchantments::DamageRequirement> damage_requirement(const auth::Json& json, const data::DataPacks& packs,
                                                                            bool direct_known, bool chance_known) {
    using gameplay::enchantments::DamageRequirement;
    using Kind = DamageRequirement::Kind;
    const auto* condition = json.find("condition");
    if (!condition || condition->kind() != auth::Json::Kind::string) return std::nullopt;
    auto c = condition->as_string();
    if (c.starts_with("minecraft:")) c.erase(0, 10);
    DamageRequirement r;
    const auto term = [&](const auth::Json& t) {
        auto part = damage_requirement(t, packs, direct_known, chance_known);
        if (part) r.terms.push_back(std::move(*part));
        return part.has_value();
    };
    const auto named = [](std::string id) { return id.find(':') == std::string::npos ? "minecraft:" + id : id; };
    if (c == "damage_source_properties") {
        const auto* predicate = json.find("predicate");
        if (!predicate || predicate->kind() != auth::Json::Kind::object) return std::nullopt;
        for (const auto& [key, value] : predicate->members()) {
            if (key == "is_direct" && direct_known && value.kind() == auth::Json::Kind::boolean) {
                r.direct = value.as_bool();
                continue;
            }
            if (key != "tags" || value.kind() != auth::Json::Kind::array) return std::nullopt;
            for (const auto& t : value.items()) {
                const auto* id = t.find("id");
                const auto* expected = t.find("expected");
                if (!id || id->kind() != auth::Json::Kind::string || !expected || expected->kind() != auth::Json::Kind::boolean)
                    return std::nullopt;
                const auto* types = packs.tag("damage_type", id->as_string());
                if (!types) return std::nullopt;
                r.tags.push_back({*types, expected->as_bool()});
            }
        }
    } else if (c == "entity_properties") {
        r.kind = Kind::entity;
        const auto* entity = json.find("entity");
        const auto* predicate = json.find("predicate");
        if (!entity || entity->kind() != auth::Json::Kind::string || !predicate || predicate->kind() != auth::Json::Kind::object
            || predicate->members().size() != 1)
            return std::nullopt;
        using Subject = DamageRequirement::Subject;
        if (entity->as_string() == "this") r.subject = Subject::self;
        else if (entity->as_string() == "attacker") r.subject = Subject::attacker;
        else if (entity->as_string() == "direct_attacker") r.subject = Subject::direct_attacker;
        else return std::nullopt;
        const auto* type = predicate->find("type");
        if (!type) return std::nullopt;
        if (type->kind() == auth::Json::Kind::string && type->as_string().starts_with("#")) {
            const auto* types = packs.tag("entity_type", type->as_string().substr(1));
            if (!types) return std::nullopt;
            r.entities = *types;
        } else if (type->kind() == auth::Json::Kind::string) {
            r.entities.push_back(named(type->as_string()));
        } else if (type->kind() == auth::Json::Kind::array) {
            for (const auto& e : type->items()) {
                if (e.kind() != auth::Json::Kind::string || e.as_string().starts_with("#")) return std::nullopt;
                r.entities.push_back(named(e.as_string()));
            }
        } else {
            return std::nullopt;
        }
        std::ranges::sort(r.entities);
    } else if (c == "random_chance") {
        r.kind = Kind::chance;
        const auto* chance = json.find("chance");
        if (!chance_known || !chance) return std::nullopt;
        if (chance->kind() == auth::Json::Kind::number) {
            r.chance.a = static_cast<float>(chance->as_number());
        } else {
            const auto* type = chance->find("type");
            if (!type || type->kind() != auth::Json::Kind::string) return std::nullopt;
            auto t = type->as_string();
            if (t.starts_with("minecraft:")) t.erase(0, 10);
            const auto* value = t == "enchantment_level" ? chance->find("amount") : t == "constant" ? chance->find("value") : nullptr;
            auto read = value && (t == "enchantment_level" || value->kind() == auth::Json::Kind::number) ? level_value(*value) : std::nullopt;
            if (!read) return std::nullopt;
            r.chance = std::move(*read);
        }
    } else if (c == "all_of" || c == "any_of") {
        r.kind = c == "all_of" ? Kind::all_of : Kind::any_of;
        const auto* terms = json.find("terms");
        if (!terms || terms->kind() != auth::Json::Kind::array) return std::nullopt;
        for (const auto& t : terms->items())
            if (!term(t)) return std::nullopt;
    } else if (c == "inverted") {
        r.kind = Kind::inverted;
        const auto* t = json.find("term");
        if (!t || !term(*t)) return std::nullopt;
    } else {
        return std::nullopt;
    }
    return r;
}

// An item effect's requirement (its `requirements`), of the forms
// ItemRequirement knows: match_tool with an item predicate on its items
// alone (an item, a list of items or an item tag the packs define),
// all_of, any_of and inverted; nullopt for any other.
std::optional<gameplay::enchantments::ItemRequirement> item_requirement(const auth::Json& json, const data::DataPacks& packs) {
    using gameplay::enchantments::ItemRequirement;
    using Kind = ItemRequirement::Kind;
    const auto* condition = json.find("condition");
    if (!condition || condition->kind() != auth::Json::Kind::string) return std::nullopt;
    auto c = condition->as_string();
    if (c.starts_with("minecraft:")) c.erase(0, 10);
    ItemRequirement r;
    const auto term = [&](const auth::Json& t) {
        auto part = item_requirement(t, packs);
        if (part) r.terms.push_back(std::move(*part));
        return part.has_value();
    };
    const auto named = [](std::string id) { return id.find(':') == std::string::npos ? "minecraft:" + id : id; };
    if (c == "match_tool") {
        const auto* predicate = json.find("predicate");
        const auto* items = predicate && predicate->kind() == auth::Json::Kind::object && predicate->members().size() == 1 ? predicate->find("items")
                                                                                                                          : nullptr;
        if (!items) return std::nullopt;
        if (items->kind() == auth::Json::Kind::string && items->as_string().starts_with("#")) {
            const auto* tagged = packs.tag("item", items->as_string().substr(1));
            if (!tagged) return std::nullopt;
            r.items = *tagged;
        } else if (items->kind() == auth::Json::Kind::string) {
            r.items.push_back(named(items->as_string()));
        } else if (items->kind() == auth::Json::Kind::array) {
            for (const auto& i : items->items()) {
                if (i.kind() != auth::Json::Kind::string || i.as_string().starts_with("#")) return std::nullopt;
                r.items.push_back(named(i.as_string()));
            }
        } else {
            return std::nullopt;
        }
        std::ranges::sort(r.items);
    } else if (c == "all_of" || c == "any_of") {
        r.kind = c == "all_of" ? Kind::all_of : Kind::any_of;
        const auto* terms = json.find("terms");
        if (!terms || terms->kind() != auth::Json::Kind::array) return std::nullopt;
        for (const auto& t : terms->items())
            if (!term(t)) return std::nullopt;
    } else if (c == "inverted") {
        r.kind = Kind::inverted;
        const auto* t = json.find("term");
        if (!t || !term(*t)) return std::nullopt;
    } else {
        return std::nullopt;
    }
    return r;
}

// A value effect (minecraft.wiki "Enchantment definition"): add and set
// with a level-based `value`, multiply with a `factor`, remove_binomial with
// a `chance`, all_of with a list of `effects`; nullopt for another type or
// a missing or unreadable value.
std::optional<gameplay::enchantments::ValueOperation> value_operation(const auth::Json& json) {
    using gameplay::enchantments::ValueOperation;
    using Kind = ValueOperation::Kind;
    const auto* type = json.find("type");
    if (!type || type->kind() != auth::Json::Kind::string) return std::nullopt;
    auto t = type->as_string();
    if (t.starts_with("minecraft:")) t.erase(0, 10);
    ValueOperation op;
    if (t == "all_of") {
        op.kind = Kind::all_of;
        const auto* parts = json.find("effects");
        if (!parts || parts->kind() != auth::Json::Kind::array) return std::nullopt;
        for (const auto& p : parts->items()) {
            auto part = value_operation(p);
            if (!part) return std::nullopt;
            op.parts.push_back(std::move(*part));
        }
        return op;
    }
    const char* field = nullptr;
    if (t == "add") op.kind = Kind::add, field = "value";
    else if (t == "set") op.kind = Kind::set, field = "value";
    else if (t == "multiply") op.kind = Kind::multiply, field = "factor";
    else if (t == "remove_binomial") op.kind = Kind::remove_binomial, field = "chance";
    else return std::nullopt;
    const auto* v = json.find(field);
    auto value = v ? level_value(*v) : std::nullopt;
    if (!value) return std::nullopt;
    op.value = std::move(*value);
    return op;
}

// An enchantment's slots, attribute modifiers (its minecraft:attributes
// effects), damage protection, damage immunity, the damage and knockback it
// adds to attacks, and its post-attack effects of the entity effects ignite,
// damage_entity of the damage type thorns and change_item_damage (alone or
// in all_of; the attacker or the damaging entity, which a melee attack's
// attacker is, or the victim enchanted and affected): refused when it names
// a slot group, attribute, value form or requirement Circuit does not know,
// or such an effect it cannot read. Other post-attack effects (other entity
// effects, or damage of other types, alone or among others) are not acted
// on by the player damage handler. Melee effects include changes to
// armor effectiveness and falling smash attacks. Its item_damage
// effects of every form with requirements on the item are read. Its repair_with_xp effects
// (mending) of every value effect form, with requirements on the item, are
// read; another type or an unreadable requirement refuses the packs. Its
// prevent_armor_change and prevent_equipment_drop effects (the curses) are
// read as an object; another kind refuses the packs.
// `without` names components to leave out. With `notes`, for a pack's own
// enchantments, other effects run as commands or are noted there.
using Components = std::set<std::string, std::less<>>;
std::expected<gameplay::enchantments::Effects, std::string> enchantment_effects(std::string_view name, const auth::Json& json,
                                                                               const data::DataPacks& packs,
                                                                               const Components& without = {},
                                                                               std::vector<std::string>* notes = nullptr) {
    namespace en = gameplay::enchantments;
    namespace at = gameplay::attributes;
    en::Effects out;
    if (const auto* slots = json.find("slots")) {
        if (slots->kind() != auth::Json::Kind::array) return std::unexpected(std::format("enchantment {}: slots are not a list", name));
        for (const auto& group : slots->items()) {
            const auto bits = group.kind() == auth::Json::Kind::string ? en::slot_group(group.as_string()) : std::nullopt;
            if (!bits) return std::unexpected(std::format("enchantment {}: an unknown slot group", name));
            out.slots = static_cast<std::uint8_t>(out.slots | *bits);
        }
    }
    struct Listed {
        const auth::Json* all;
        const Components& without;
        explicit operator bool() const { return all; }
        const Listed* operator->() const { return this; }
        const auth::Json* find(std::string_view component) const { return without.contains(component) ? nullptr : all->find(component); }
    };
    const Listed effects{json.find("effects"), without};
    // An effect's requirement, if it has one (refused when unreadable);
    // whether the damage is direct is known for attacks alone.
    const auto requirement = [&](const auth::Json& e, bool attack,
                                 bool post_attack = false) -> std::expected<std::optional<en::DamageRequirement>, std::string> {
        const auto* r = e.find("requirements");
        if (!r) return std::nullopt;
        auto read = damage_requirement(*r, packs, attack, post_attack);
        if (!read) return std::unexpected(std::format("enchantment {}: a damage requirement Circuit cannot read", name));
        return std::optional<en::DamageRequirement>(std::move(*read));
    };
    // Value effects. The official packs only add.
    const auto values = [&](const char* component, const char* what, bool attack,
                            std::vector<en::ValueEffect>& into) -> std::expected<void, std::string> {
        const auto* list = effects ? effects->find(component) : nullptr;
        if (!list) return {};
        if (list->kind() != auth::Json::Kind::array) return std::unexpected(std::format("enchantment {}: {} is not a list", name, what));
        for (const auto& e : list->items()) {
            const auto* effect = e.find("effect");
            auto operation = effect ? value_operation(*effect) : std::nullopt;
            // A chance for each point has no meaning yet where the points are known later.
            if (!operation || operation->draws())
                return std::unexpected(std::format("enchantment {}: a {} effect Circuit cannot read", name, what));
            auto r = requirement(e, attack);
            if (!r) return std::unexpected(r.error());
            into.push_back({std::move(*operation), std::move(*r)});
        }
        return {};
    };
    if (auto v = values("minecraft:damage_protection", "damage protection", false, out.protection); !v) return std::unexpected(v.error());
    if (auto v = values("minecraft:damage", "damage", true, out.damage); !v) return std::unexpected(v.error());
    if (auto v = values("minecraft:knockback", "knockback", true, out.knockback); !v) return std::unexpected(v.error());
    if (auto v = values("minecraft:smash_damage_per_fallen_block", "smash damage", true, out.smash_per_block); !v)
        return std::unexpected(v.error());
    if (auto v = values("minecraft:armor_effectiveness", "armor effectiveness", true, out.armor_effectiveness); !v)
        return std::unexpected(v.error());
    if (const auto* list = effects ? effects->find("minecraft:damage_immunity") : nullptr) {
        if (list->kind() != auth::Json::Kind::array) return std::unexpected(std::format("enchantment {}: damage immunity is not a list", name));
        for (const auto& e : list->items()) {
            auto r = requirement(e, false);
            if (!r) return std::unexpected(r.error());
            out.immunity.push_back(std::move(*r));
        }
    }
    // A pack may redefine the enchantment without any attack effect.
    if ((name == "minecraft:wind_burst" || name == "wind_burst") && effects && effects->find("minecraft:post_attack")) {
        const auto read = [&]() -> std::optional<en::WindBurst> {
            using J = auth::Json;
            const auto get = [](const J* j, std::string_view key) { return j ? j->find(key) : nullptr; };
            const auto named = [&](const J* j, std::string_view key, std::string_view value) {
                const auto* field = get(j, key);
                return field && field->kind() == J::Kind::string && field->as_string() == value;
            };
            const auto* list = effects->find("minecraft:post_attack");
            if (!list || list->kind() != J::Kind::array || list->items().size() != 1) return {};
            const auto* event = &list->items().front();
            const auto* effect = get(event, "effect");
            const auto* check = get(event, "requirements");
            const auto* test = get(check, "predicate");
            const auto* flight = get(get(test, "flags"), "is_flying");
            const auto* fall = get(get(get(test, "movement"), "fall_distance"), "min");
            const auto* radius = get(effect, "radius");
            const auto* multiplier = get(effect, "knockback_multiplier");
            if (!named(event, "affected", "attacker") || !named(event, "enchanted", "attacker") ||
                !named(effect, "type", "minecraft:explode") || !named(effect, "block_interaction", "trigger") ||
                !named(effect, "immune_blocks", "#minecraft:blocks_wind_charge_explosions") ||
                !named(effect, "sound", "minecraft:entity.wind_charge.wind_burst") ||
                !named(get(effect, "large_particle"), "type", "minecraft:gust_emitter_large") ||
                !named(get(effect, "small_particle"), "type", "minecraft:gust_emitter_small") ||
                !named(check, "condition", "minecraft:entity_properties") || !named(check, "entity", "direct_attacker") ||
                !flight || flight->kind() != J::Kind::boolean || flight->as_bool() ||
                !fall || fall->kind() != J::Kind::number || !(fall->as_number() >= 0 && fall->as_number() <= 2048) ||
                !radius || radius->kind() != J::Kind::number || !(radius->as_number() > 0 && radius->as_number() <= 32) ||
                !multiplier) return {};
            auto value = level_value(*multiplier);
            if (!value) return {};
            return en::WindBurst{std::move(*value), static_cast<float>(radius->as_number()),
                                 static_cast<float>(fall->as_number())};
        };
        out.burst = read();
        if (!out.burst) return std::unexpected("unsupported Wind Burst attack condition");
    }
    if (const auto* list = effects ? effects->find("minecraft:post_attack") : nullptr) {
        if (list->kind() != auth::Json::Kind::array) return std::unexpected(std::format("enchantment {}: post-attack effects are not a list", name));
        const auto unreadable = [&] { return std::unexpected(std::format("enchantment {}: a post-attack effect Circuit cannot read", name)); };
        const auto named = [](const auth::Json* j) {
            std::string s = j && j->kind() == auth::Json::Kind::string ? j->as_string() : std::string{};
            if (s.starts_with("minecraft:")) s.erase(0, 10);
            return s;
        };
        // An entity effect into `into` (all_of's in order): false when
        // Circuit does not act on it; nullopt when it cannot read it.
        std::function<std::optional<bool>(const auth::Json&, std::vector<en::EntityEffect>&)> entity_effect =
            [&](const auth::Json& effect, std::vector<en::EntityEffect>& into) -> std::optional<bool> {
            const auto* type = effect.find("type");
            if (!type || type->kind() != auth::Json::Kind::string) return std::nullopt;
            const auto t = named(type);
            if (t == "all_of") {
                const auto* parts = effect.find("effects");
                if (!parts || parts->kind() != auth::Json::Kind::array) return std::nullopt;
                bool acted = true;
                for (const auto& part : parts->items()) {
                    const auto read = entity_effect(part, into);
                    if (!read) return std::nullopt;
                    acted = acted && *read;
                }
                return acted;
            }
            en::EntityEffect step;
            if (t == "ignite") {
                const auto* duration = effect.find("duration");
                auto seconds = duration ? level_value(*duration) : std::nullopt;
                if (!seconds) return std::nullopt;
                step.kind = en::EntityEffect::Kind::ignite;
                step.a = std::move(*seconds);
            } else if (t == "damage_entity") {
                const auto* least = effect.find("min_damage");
                const auto* most = effect.find("max_damage");
                const auto* damage_type = effect.find("damage_type");
                auto low = least ? level_value(*least) : std::nullopt;
                auto high = most ? level_value(*most) : std::nullopt;
                if (!low || !high || !damage_type || damage_type->kind() != auth::Json::Kind::string) return std::nullopt;
                step.kind = en::EntityEffect::Kind::damage;
                step.a = std::move(*low);
                step.b = std::move(*high);
                step.damage_type = "minecraft:" + named(damage_type);
                if (step.damage_type != "minecraft:thorns") return false; // the damage types Circuit deals this way
            } else if (t == "change_item_damage") {
                const auto* amount = effect.find("amount");
                auto value = amount ? level_value(*amount) : std::nullopt;
                if (!value) return std::nullopt;
                step.kind = en::EntityEffect::Kind::wear;
                step.a = std::move(*value);
            } else {
                return false; // not acted on yet
            }
            into.push_back(std::move(step));
            return true;
        };
        const auto party = [&](const auth::Json* j) -> std::optional<en::Party> {
            const auto p = j && j->kind() == auth::Json::Kind::string ? j->as_string() : std::string{};
            if (p == "attacker" || p == "damaging_entity") return en::Party::attacker;
            if (p == "victim") return en::Party::victim;
            return std::nullopt;
        };
        for (const auto& e : list->items()) {
            const auto* effect = e.find("effect");
            if (!effect || effect->kind() != auth::Json::Kind::object) return unreadable();
            en::PostAttackEffect effect_read;
            const auto enchanted = party(e.find("enchanted")), affected = party(e.find("affected"));
            if (!enchanted || !affected) return unreadable();
            effect_read.enchanted = *enchanted;
            effect_read.affected = *affected;
            const auto read = entity_effect(*effect, effect_read.effects);
            if (!read) return unreadable();
            if (!*read) {
                // As commands, unless a part of it has no such form.
                if (!notes) continue;
                auto r = requirement(e, true, true);
                if (!r) {
                    notes->push_back(r.error() + "; its effect after an attack does nothing");
                    continue;
                }
                std::vector<en::EntityEffect> direct;
                const auto each = [&](auto& self, const auth::Json& part) -> void {
                    const auto* parts = part.find("effects");
                    if (named(part.find("type")) == "all_of" && parts) {
                        for (const auto& one : parts->items()) self(self, one);
                        return;
                    }
                    if (entity_effect(part, direct) == true) return;
                    if (auto script = enchantment_script(part, nullptr, level_value)) out.attack_scripts.push_back({*enchanted, *affected, std::move(*script), *r});
                    else notes->push_back(std::format("enchantment {}: {} after an attack does nothing", name, script.error()));
                };
                each(each, *effect);
                if (!direct.empty()) out.post_attack.push_back({*enchanted, *affected, std::move(direct), std::move(*r)});
                continue;
            }
            auto r = requirement(e, true, true);
            if (!r) return std::unexpected(r.error());
            effect_read.requirement = std::move(*r);
            out.post_attack.push_back(std::move(effect_read));
        }
    }
    if (const auto* list = effects && notes ? effects->find("minecraft:tick") : nullptr) {
        if (list->kind() != auth::Json::Kind::array) return std::unexpected(std::format("enchantment {}: tick effects are not a list", name));
        for (const auto& e : list->items()) {
            const auto* effect = e.find("effect");
            if (!effect) return std::unexpected(std::format("enchantment {}: a tick effect Circuit cannot read", name));
            auto script = enchantment_script(*effect, e.find("requirements"), level_value);
            if (script) out.tick.push_back(std::move(*script));
            else notes->push_back(std::format("enchantment {}: {} in each tick does nothing", name, script.error()));
        }
    }
    if (const auto* list = effects ? effects->find("minecraft:item_damage") : nullptr) {
        if (list->kind() != auth::Json::Kind::array) return std::unexpected(std::format("enchantment {}: item damage effects are not a list", name));
        for (const auto& e : list->items()) {
            const auto* effect = e.find("effect");
            auto operation = effect ? value_operation(*effect) : std::nullopt;
            if (!operation) return std::unexpected(std::format("enchantment {}: an item damage effect Circuit cannot read", name));
            en::ItemDamageEffect read;
            if (operation->kind == en::ValueOperation::Kind::remove_binomial) read.chance = std::move(operation->value);
            else read.change = std::move(*operation);
            if (const auto* r = e.find("requirements")) {
                auto requirement = item_requirement(*r, packs);
                if (!requirement) return std::unexpected(std::format("enchantment {}: an item requirement Circuit cannot read", name));
                read.requirement = std::move(*requirement);
            }
            out.item_damage.push_back(std::move(read));
        }
    }
    if (const auto* list = effects ? effects->find("minecraft:repair_with_xp") : nullptr) {
        if (list->kind() != auth::Json::Kind::array) return std::unexpected(std::format("enchantment {}: repair effects are not a list", name));
        for (const auto& e : list->items()) {
            const auto* effect = e.find("effect");
            auto operation = effect ? value_operation(*effect) : std::nullopt;
            if (!operation) return std::unexpected(std::format("enchantment {}: a repair effect Circuit cannot read", name));
            en::RepairEffect read{std::move(*operation), std::nullopt};
            if (const auto* r = e.find("requirements")) {
                auto requirement = item_requirement(*r, packs);
                if (!requirement) return std::unexpected(std::format("enchantment {}: an item requirement Circuit cannot read", name));
                read.requirement = std::move(*requirement);
            }
            out.repair_with_xp.push_back(std::move(read));
        }
    }
    if (const auto* list = effects ? effects->find("minecraft:mob_experience") : nullptr) {
        if (list->kind() != auth::Json::Kind::array) return std::unexpected(std::format("enchantment {}: mob experience is not a list", name));
        for (const auto& e : list->items()) {
            const auto* effect = e.find("effect");
            auto operation = effect ? value_operation(*effect) : std::nullopt;
            if (!operation) return std::unexpected(std::format("enchantment {}: a mob experience effect Circuit cannot read", name));
            auto r = requirement(e, false, true);
            if (!r) return std::unexpected(r.error());
            out.mob_experience.push_back({std::move(*operation), std::move(*r)});
        }
    }
    // The curses' valueless effects: an object, its members unread (as the
    // official servers read {"note": 1}; client/ench_curses_pack).
    for (const auto& [component, flag] : {std::pair{"minecraft:prevent_armor_change", &en::Effects::prevent_armor_change},
                                          std::pair{"minecraft:prevent_equipment_drop", &en::Effects::prevent_equipment_drop}}) {
        const auto* e = effects ? effects->find(component) : nullptr;
        if (!e) continue;
        if (e->kind() != auth::Json::Kind::object)
            return std::unexpected(std::format("enchantment {}: a {} effect Circuit cannot read", name, component));
        out.*flag = true;
    }
    if (const auto* locations = effects ? effects->find("minecraft:location_changed") : nullptr;
        locations && (name == "minecraft:frost_walker" || name == "frost_walker")) {
        // Only the two target packs' supported disk, predicate and
        // grounding rule. Other programs must not silently freeze water.
        const auto disk = [&]() -> std::optional<en::LevelValue> {
            if (locations->kind() != auth::Json::Kind::array || locations->items().size() != 1) return {};
            const auto& row = locations->items().front();
            const auto* action = row.find("effect");
            const auto* test = row.find("requirements");
            if (!action || !test) return {};
            const auto named = [](const auth::Json* v, std::string_view key, std::string_view expected) {
                const auto* field = v ? v->find(key) : nullptr;
                return field && field->kind() == auth::Json::Kind::string && field->as_string() == expected;
            };
            const auto shift = [](const auth::Json* values, double y) {
                if (!values || values->kind() != auth::Json::Kind::array || values->items().size() != 3) return false;
                const auto& s = values->items();
                return std::ranges::all_of(s, [](const auto& f) { return f.kind() == auth::Json::Kind::number; }) &&
                       s[0].as_number() == 0 && s[1].as_number() == y && s[2].as_number() == 0;
            };
            const auto* height = action->find("height");
            const auto* form = action->find("block_state");
            if (!named(action, "type", "minecraft:replace_disk") || !shift(action->find("offset"), -1) ||
                !height || height->kind() != auth::Json::Kind::number || height->as_number() != 1 ||
                !named(form, "type", "minecraft:simple_state_provider") ||
                !named(form->find("state"), "Name", "minecraft:frosted_ice") ||
                !named(action, "trigger_game_event", "minecraft:block_place")) return {};
            const auto* match = action->find("predicate");
            const auto* conditions = match ? match->find("predicates") : nullptr;
            if (!named(match, "type", "minecraft:all_of") || !conditions || conditions->items().size() != 4) return {};
            const auto& parts = conditions->items();
            if (!named(&parts[0], "type", "minecraft:matching_block_tag") ||
                !named(&parts[0], "tag", "minecraft:air") || !shift(parts[0].find("offset"), 1) ||
                !named(&parts[1], "type", "minecraft:matching_blocks") || !named(&parts[1], "blocks", "minecraft:water") ||
                !named(&parts[2], "type", "minecraft:matching_fluids") || !named(&parts[2], "fluids", "minecraft:water") ||
                !named(&parts[3], "type", "minecraft:unobstructed")) return {};
            const auto* terms = test->find("terms");
            if (!named(test, "condition", "minecraft:all_of") || !terms || terms->items().size() != 2) return {};
            const auto& first = terms->items()[0];
            const auto& second = terms->items()[1];
            const auto* rule = first.find("predicate");
            const auto* flags = rule ? rule->find("flags") : nullptr;
            const auto* ground = flags ? flags->find("is_on_ground") : nullptr;
            const auto* inverted = second.find("term");
            const auto* riding = inverted ? inverted->find("predicate") : nullptr;
            if (!named(&first, "condition", "minecraft:entity_properties") || !named(&first, "entity", "this") ||
                !ground || !ground->as_bool() || !named(&second, "condition", "minecraft:inverted") ||
                !named(inverted, "condition", "minecraft:entity_properties") || !named(inverted, "entity", "this") ||
                !riding || !riding->find("vehicle")) return {};
            const auto* radius = action->find("radius");
            return radius ? level_value(*radius) : std::nullopt;
        };
        out.ice_radius = disk();
        if (!out.ice_radius) return std::unexpected("unsupported Frost Walker location rule");
    }
    if (const auto* locations = effects ? effects->find("minecraft:location_changed") : nullptr;
        locations && (name == "minecraft:soul_speed" || name == "soul_speed")) {
        // Read the conditional modifiers separately. Treating them as
        // permanent would leave the speed boost active on ordinary ground.
        const auto program = [&]() -> std::optional<en::SoulSpeed> {
            using J = auth::Json;
            const auto entry = [](const J* array, std::size_t i) -> const J* {
                return array && array->kind() == J::Kind::array && array->items().size() > i ? &array->items()[i] : nullptr;
            };
            const auto get = [](const J* j, std::string_view key) { return j ? j->find(key) : nullptr; };
            const auto named = [&](const J* j, std::string_view key, std::string_view value) {
                const auto* field = get(j, key);
                return field && field->kind() == J::Kind::string && field->as_string() == value;
            };
            en::SoulSpeed result;
            const auto* mods = get(entry(locations, 0), "effect");
            const auto* fields = get(mods, "effects");
            if (!named(mods, "type", "minecraft:all_of") || !fields || fields->items().size() != 2) return {};
            for (const auto& field : fields->items()) {
                const auto* amount = field.find("amount");
                if (!named(&field, "type", "minecraft:attribute") || !named(&field, "operation", "add_value") ||
                    !named(&field, "id", "minecraft:enchantment.soul_speed") || !amount) return {};
                auto value = level_value(*amount);
                if (!value) return {};
                en::AttributeEffect* target{};
                if (named(&field, "attribute", "minecraft:movement_speed")) {
                    target = &result.speed;
                    target->attribute = at::Attribute::movement_speed;
                } else if (named(&field, "attribute", "minecraft:movement_efficiency")) {
                    target = &result.efficiency;
                    target->attribute = at::Attribute::movement_efficiency;
                } else return {};
                auto& key = target->ids[static_cast<std::size_t>(gameplay::equipment::Slot::feet)];
                if (!key.empty()) return {};
                key = "enchantment.soul_speed/feet";
                target->amount = std::move(*value);
                target->operation = at::Operation::add_value;
            }
            const auto* cost = entry(locations, 1);
            if (!named(get(cost, "effect"), "type", "minecraft:change_item_damage")) return {};
            const auto* wear = entry(get(get(cost, "requirements"), "terms"), 0);
            const auto* chance = get(get(wear, "chance"), "amount");
            const auto* per_tick = effects->find("minecraft:tick");
            const auto* particles = entry(per_tick, 0);
            const auto* interval = get(get(get(particles, "requirements"), "predicate"), "periodic_tick");
            const auto* sound = entry(per_tick, 1);
            const auto* sound_chance = get(entry(get(get(sound, "requirements"), "terms"), 0), "chance");
            if (!named(get(sound, "effect"), "sound", "minecraft:particle.soul_escape") ||
                !named(get(get(particles, "effect"), "particle"), "type", "minecraft:soul") ||
                !interval || interval->kind() != J::Kind::number || !chance || chance->kind() != J::Kind::number ||
                !sound_chance || sound_chance->kind() != J::Kind::number) return {};
            const auto ticks = interval->as_number();
            if (!(ticks >= 1 && ticks <= 255) || static_cast<int>(ticks) != ticks) return {};
            result.interval = static_cast<std::uint8_t>(ticks);
            result.damage_chance = static_cast<float>(chance->as_number());
            result.sound_chance = static_cast<float>(sound_chance->as_number());
            if (!(result.damage_chance >= 0 && result.damage_chance <= 1 &&
                  result.sound_chance >= 0 && result.sound_chance <= 1)) return {};
            if (const auto* tag = packs.tag("block", "minecraft:soul_speed_blocks"))
                result.surfaces.assign(tag->begin(), tag->end());
            return result;
        };
        out.soul = program();
        if (!out.soul) return std::unexpected("unsupported Soul Speed location rule");
    }
    const auto* list = effects ? effects->find("minecraft:attributes") : nullptr;
    if (!list) return out;
    if (list->kind() != auth::Json::Kind::array) return std::unexpected(std::format("enchantment {}: attributes are not a list", name));
    for (const auto& e : list->items()) {
        const auto* attribute = e.find("attribute");
        const auto* id = e.find("id");
        const auto* amount = e.find("amount");
        const auto* operation = e.find("operation");
        const auto a = attribute && attribute->kind() == auth::Json::Kind::string ? at::by_name(attribute->as_string()) : std::nullopt;
        if (!a) return std::unexpected(std::format("enchantment {}: an attribute Circuit does not model", name));
        auto value = amount ? level_value(*amount) : std::nullopt;
        if (!value || !id || id->kind() != auth::Json::Kind::string || !operation || operation->kind() != auth::Json::Kind::string)
            return std::unexpected(std::format("enchantment {}: an attribute effect Circuit cannot read", name));
        en::AttributeEffect effect;
        effect.attribute = *a;
        effect.amount = std::move(*value);
        const auto op = operation->as_string();
        if (op == "add_value") effect.operation = at::Operation::add_value;
        else if (op == "add_multiplied_base") effect.operation = at::Operation::add_multiplied_base;
        else if (op == "add_multiplied_total") effect.operation = at::Operation::add_multiplied_total;
        else return std::unexpected(std::format("enchantment {}: an unknown attribute operation", name));
        auto base = id->as_string();
        if (base.starts_with("minecraft:")) base.erase(0, 10);
        for (std::size_t s = 0; s < gameplay::equipment::slot_count; ++s)
            effect.ids[s] = base + "/" + std::string(gameplay::equipment::slot_name(static_cast<gameplay::equipment::Slot>(s)));
        out.attributes.push_back(std::move(effect));
    }
    return out;
}

// The enchantment of a pack keeps the components that Circuit can read.
gameplay::enchantments::Effects pack_effects(std::string_view name, const auth::Json& json, data::DataPacks& packs) {
    Components without;
    std::vector<std::string> notes;
    const auto done = [&](gameplay::enchantments::Effects made) {
        for (auto& note : notes) packs.note(std::move(note));
        return made;
    };
    if (auto all = enchantment_effects(name, json, packs, {}, &notes); all) return done(std::move(*all));
    notes.clear();
    const auto* effects = json.find("effects");
    if (effects && effects->kind() == auth::Json::Kind::object)
        for (const auto& [component, value] : effects->members()) {
            Components others;
            for (const auto& [other, unused] : effects->members())
                if (other != component) others.insert(other);
            if (const auto alone = enchantment_effects(name, json, packs, others); !alone) {
                packs.note(std::format("{}; {} has no effect", alone.error(), component));
                without.insert(component);
            }
        }
    auto rest = enchantment_effects(name, json, packs, without, &notes);
    if (rest) return done(std::move(*rest));
    packs.note(rest.error() + "; it has no effects");
    return {};
}

std::expected<ServerData, std::string> compile_data(const contracts::VersionBundle& bundle, const data::PackOptions& options,
                                                   std::string_view experiment) {
    ServerData out;
    const auto* base = synced_registries(bundle.schema.registries);
    const auto* tables = protocol::ContentTables::for_protocol(bundle.protocol);
    if (!base || !tables) return std::unexpected(std::format("no registries for {}", bundle.id));
    out.registries = *base;
    if (!options.vanilla_jar.empty() || !options.packs.empty() || !options.biome_reports.empty() || !experiment.empty()) {
        // Tags may list entries of these registries; others are not loaded.
        auto listed = out.registries;
        listed.push_back(enchantment_registry());
        if (bundle.protocol == 772) {
            for (const auto& core : additional_772) {
                RegistryEntries r{core.registry, {}};
                for (const auto& entry : core.entries) r.entries.push_back(entry.name);
                listed.push_back(std::move(r));
            }
        }
        const data::RegistryLookup lookup = [&](std::string_view registry, std::string_view entry) -> std::optional<bool> {
            if (lists_tags(registry, bundle.protocol, listed))
                return entry.empty() || number(registry, entry, *tables, listed).has_value();
            return std::nullopt;
        };
        auto packs = data::DataPacks::load(bundle, options, lookup, experiment);
        if (!packs) return std::unexpected(packs.error());
        const auto loader_notes = packs->notes().size();
        // Enchantments are synchronized by name: the packs must define the
        // same ones the client's vanilla pack has.
        if (const auto* defined = packs->resources("enchantment"); defined && !defined->empty()) {
            std::set<std::string_view> names, expected(enchantment_registry().entries.begin(), enchantment_registry().entries.end());
            for (const auto& [id, json] : *defined) names.insert(id);
            if (!std::ranges::includes(names, expected)) return std::unexpected("data packs that remove enchantments are not supported yet");
            const auto songs = std::ranges::find(out.registries, "minecraft:jukebox_song", &RegistryEntries::registry);
            out.registries.insert(songs, enchantment_registry());
        }
        auto dialogs = std::make_shared<dialog::Pack>();
        if (bundle.protocol == 772) {
            if (auto ok = append_core_registries(*packs, out.registries, *dialogs); !ok) return std::unexpected(ok.error());
        }
        if (auto ok = append_pack_entries(*packs, options.numbered, bundle.protocol, out.registries); !ok) return std::unexpected(ok.error());
        for (const auto& [registry, tags] : packs->tags()) {
            if (registry == "function" || !lists_tags(registry, bundle.protocol, out.registries)) continue;
            NumberedTags numbered{"minecraft:" + registry, {}};
            for (const auto& [name, entries] : tags) {
                // Order the keys deterministically but preserve the first
                // occurrence of each member across nested tag references.
                const auto* ordered = packs->ordered_tag(registry, name);
                if (!ordered) return std::unexpected(std::format("unresolved {} tag {}", registry, name));
                std::vector<std::int32_t> ids;
                ids.reserve(entries.size());
                for (const auto& e : *ordered) {
                    const auto id = number(registry, e, *tables, out.registries);
                    if (!id) return std::unexpected(std::format("{} tag {} references missing entry {}", registry, name, e));
                    ids.push_back(*id);
                }
                numbered.tags.emplace_back(name, std::move(ids));
            }
            out.tags.push_back(std::move(numbered));
        }
        if (!dialogs->names.empty()) {
            if (auto result = dialogs->compile(*packs, {out.registries, out.tags}); !result)
                return std::unexpected(result.error());
            out.dialogs = std::move(dialogs);
        }
        if (packs->has_vanilla() && (!options.packs.empty() || !options.numbered.empty())) {
            auto sent = project_pack_registries(bundle.protocol, *packs, out.registries,
                out.dialogs ? std::span<const std::byte>(out.dialogs->packet) : std::span<const std::byte>{},
                out.dialogs ? std::span<const std::byte>(out.dialogs->shared) : std::span<const std::byte>{});
            if (sent) out.pack_registries = std::make_shared<const PackRegistries>(std::move(*sent));
            else {
                // Without definitions only the game's own entries can be sent.
                const auto added = [&](const auto& r) {
                    return std::ranges::any_of(r.entries, [&](auto name) { return packs->external(r.registry.substr(r.registry.find(':') + 1), name); });
                };
                if (std::ranges::any_of(out.registries, added)) return std::unexpected(sent.error());
                packs->note(sent.error());
            }
        }
        // The names of paintings know their sizes, so these come first.
        auto game = std::make_shared<gameplay::GameData>();
        game->fingerprint = packs->fingerprint();
        read_pack_paintings(bundle, *packs, out.registries, *game);
        auto predicates = component_context(bundle, out.registries);
        // A command context can outlive a reload. Keep the names, including
        // empty tags, without borrowing a pointer into the old pack stack.
        auto names = std::make_shared<std::set<std::string, std::less<>>>();
        if (const auto tags = packs->tags().find("block"); tags != packs->tags().end())
            for (const auto& entry : tags->second) names->insert(entry.first);
        predicates.has_block_tag = [keys = std::move(names)](std::string_view key) { return keys->contains(key); };
        out.functions = Functions::compile(bundle, *packs, &predicates);
        game->trade_rebalance = data::selects_experiment(experiment, "trade_rebalance");
        game->redstone_experiments = data::selects_experiment(experiment, "redstone_experiments");
        game->minecart_improvements = data::selects_experiment(experiment, "minecart_improvements");
        // Use the same validated and flattened block tags as the client.
        // Never derive permissions from the fallback configuration packet.
        game->block_tag_protocol = bundle.protocol;
        if (const auto group = packs->tags().find("block"); group != packs->tags().end()) {
            for (const auto& [name, entries] : group->second) {
                auto& blocks = game->block_tags[name];
                blocks.reserve(entries.size());
                for (const auto& entry : entries) {
                    const auto block = gameplay::registry::find_block(bundle.schema.content_release, entry);
                    if (!block) return std::unexpected(std::format("block tag {} has no mapping for {}", name, entry));
                    blocks.push_back(*block);
                }
                std::ranges::sort(blocks);
                blocks.erase(std::unique(blocks.begin(), blocks.end()), blocks.end());
            }
        }
        if (const auto group = packs->tags().find("entity_type"); group != packs->tags().end()) {
            for (const auto& [name, entries] : group->second) {
                if (std::ranges::binary_search(entries, "minecraft:player")) game->player_type_tags.insert(name);
                auto& ids = game->equipment_entity_tags[name];
                for (const auto& entry : entries) {
                    if (const auto id = tables->entity_type(entry)) ids.push_back(*id);
                }
                std::ranges::sort(ids);
            }
        }
        game->block_tools = block_tools(*packs, bundle.schema.content_release);
        out.loot = compile_block_loot(*packs, bundle, out.registries);
        game->block_loot = std::move(out.loot.tables);
        out.loot.tables.clear();
        out.recipes = compile_recipes(*packs, bundle, out.registries);
        for (const auto& [id, reason] : out.recipes.refused)
            if (packs->external_files("recipe").contains(id)) packs->skip_resource("recipe", id, reason);
        out.recipe_book = std::make_shared<const RecipeBook>(compile_recipe_book(*packs, bundle, out.registries, &out.recipes));
        game->crafting = std::move(out.recipes.crafting);
        game->late_crafting = out.recipes.late_crafting;
        out.recipes.crafting.clear();
        game->cooking = std::move(out.recipes.cooking);
        game->special = std::move(out.recipes.special);
        out.recipes.cooking.clear();
        game->stonecutting = std::move(out.recipes.stonecutting);
        out.recipes.stonecutting.clear();
        game->smithing = std::move(out.recipes.smithing);
        out.recipes.smithing.clear();
        game->smithing_template = out.recipes.smithing_template;
        game->smithing_base = out.recipes.smithing_base;
        game->smithing_addition = out.recipes.smithing_addition;
        game->trim_materials = out.recipes.trim_materials;
        game->trim_patterns = out.recipes.trim_patterns;
        if (const auto* codec = protocol::ComponentCodec::for_protocol(bundle.schema.component_schema)) {
            game->enchantment_level = [codec](const contracts::ItemStack& stack, std::uint32_t enchantment) {
                return codec->enchantment_level(stack.components, enchantment);
            };
            game->enchanted = [codec, ctx = component_context(bundle, out.registries)](
                                  const std::vector<std::pair<std::string, std::int32_t>>& levels) -> std::optional<contracts::ComponentPatch> {
                std::vector<std::pair<std::uint32_t, std::int32_t>> ids;
                for (const auto& [name, level] : levels) {
                    const auto id = ctx.id_of("enchantment", name);
                    if (!id) return std::nullopt;
                    ids.emplace_back(*id, level);
                }
                auto patch = codec->enchanted(ids, ctx);
                return patch ? std::optional(std::move(*patch)) : std::nullopt;
            };
        }
        if (const auto* codec = protocol::ComponentCodec::for_protocol(bundle.schema.component_schema)) {
            // From 1.21.5 the addition's own component names the material
            // (menus/workshops: gold that provides iron).
            if (const auto type = codec->type_id("provides_trim_material"))
                game->trim_material = [codec, type = *type, ctx = component_context(bundle, out.registries)](
                                          const contracts::ComponentPatch& patch) -> std::optional<std::string> {
                    if (std::ranges::contains(patch.removed(), type)) return "";
                    for (const auto& part : patch.added()) {
                        if (part.type != type) continue;
                        const auto saved = codec->to_save(part.type, part.value, ctx);
                        const auto name = saved ? saved->text() : std::string();
                        return name.empty() || name.contains(':') ? name : "minecraft:" + name;
                    }
                    return std::nullopt;
                };
            game->trimmed = [codec, ctx = component_context(bundle, out.registries)](const contracts::ComponentPatch& base, std::string_view material,
                                                                                     std::string_view pattern) -> std::optional<contracts::ComponentPatch> {
                const auto m = ctx.id_of("trim_material", material);
                const auto p = ctx.id_of("trim_pattern", pattern);
                if (!m || !p) return std::nullopt;
                auto patch = codec->with_trim(base, *m, *p, ctx);
                return patch ? std::optional(std::move(*patch)) : std::nullopt;
            };
        }
        if (const auto* codec = protocol::ComponentCodec::for_protocol(bundle.schema.component_schema)) {
            game->enchantments_of = [codec](const contracts::ComponentPatch& patch, bool stored) { return codec->enchantments_of(patch, stored); };
            // Older rule sets keep what an item gives by itself.
            if (bundle.rules && bundle.rules->id == contracts::portal_rules) {
                game->attributes_of = [codec](const contracts::ComponentPatch& patch) -> std::optional<std::vector<gameplay::attributes::ItemModifier>> {
                    namespace at = gameplay::attributes;
                    auto records = codec->attributes_of(patch);
                    if (!records) return std::nullopt;
                    std::vector<at::ItemModifier> mods;
                    for (auto& record : *records)
                        if (const auto attribute = at::by_name(record.attribute))
                            mods.push_back({*attribute, record.group,
                                            {std::move(record.id), record.amount, static_cast<at::Operation>(record.operation)}});
                    return mods;
                };
            }
            game->with_enchantments = [codec, ctx = component_context(bundle, out.registries)](
                                          const contracts::ComponentPatch& base, bool stored,
                                          const std::vector<std::pair<std::uint32_t, std::int32_t>>& levels, bool keep_empty,
                                          std::int32_t repair_cost) -> std::optional<contracts::ComponentPatch> {
                auto patch = codec->with_enchantments(base, stored, levels, keep_empty, repair_cost, ctx);
                return patch ? std::optional(std::move(*patch)) : std::nullopt;
            };
        }
        game->keeps_empty_book_enchantments = bundle.protocol == 769;
        if (const auto* free = packs->ordered_tag("banner_pattern", "minecraft:no_item_required")) game->loom_patterns = *free;
        for (std::uint16_t item = 1; const auto* info = gameplay::items::info(item); ++item) {
            const std::string_view name = info->name;
            if (!name.ends_with("_banner_pattern")) continue;
            const auto tag = std::format("minecraft:pattern_item/{}", name.substr(10, name.size() - 10 - 15));
            if (const auto* patterns = packs->ordered_tag("banner_pattern", tag)) game->pattern_item_patterns.emplace(item, *patterns);
        }
        if (const auto* codec = protocol::ComponentCodec::for_protocol(bundle.schema.component_schema)) {
            if (const auto type = codec->type_id("damage_resistant")) {
                // Hold the resolved membership across ticks. Reload builds
                // another GameData with the replacement pack's tags.
                std::map<std::string, std::vector<std::string>, std::less<>> tags;
                if (const auto known = packs->tags().find("damage_type"); known != packs->tags().end())
                    tags.insert(known->second.begin(), known->second.end());
                game->item_resists = [codec, type = *type, tags = std::move(tags)](
                                         const contracts::ItemStack& stack, std::string_view damage) {
                    const auto& patch = stack.components;
                    if (stack.empty() || (!patch.empty() && patch.protocol() != codec->protocol()) ||
                        std::ranges::contains(patch.removed(), type)) return false;
                    auto group = tags.find(gameplay::items::native_resistance(stack.item));
                    for (const auto& part : patch.added()) {
                        if (part.type != type) continue;
                        protocol::Reader reader(part.value);
                        const auto name = reader.identifier();
                        if (!name || reader.remaining() || !name->contains(':') || name->starts_with(':')) return false;
                        group = tags.find(*name);
                        break;
                    }
                    return group != tags.end() && std::ranges::contains(group->second, damage);
                };
            }
            game->captain_banner = banners::captain(bundle, *packs, *codec, component_context(bundle, out.registries));
            game->with_banner_layer = [codec, ctx = component_context(bundle, out.registries)](
                                          const contracts::ComponentPatch& base, std::string_view pattern,
                                          std::uint32_t color) -> std::optional<contracts::ComponentPatch> {
                const auto id = ctx.id_of("banner_pattern", pattern);
                if (!id) return std::nullopt;
                auto patch = codec->with_banner_layer(base, *id, color, ctx);
                return patch ? std::optional(std::move(*patch)) : std::nullopt;
            };
        }
        if (const auto* codec = protocol::ComponentCodec::for_protocol(bundle.schema.component_schema)) {
            bind_instruments(*game, *packs, *codec, predicates);
            bind_jukebox_songs(*game, *packs, *codec, predicates);
            const auto bees = codec->type_id("bees");
            const auto honey = codec->type_id("block_state");
            game->hive_components = [codec, bees, honey](const contracts::apiary::Hive& hive, int level)
                -> std::optional<contracts::ComponentPatch> {
                using protocol::nbt::Tag;
                using Patch = contracts::ComponentPatch;
                if (!bees || !honey || *bees <= *honey || !hive.valid() || level < 0 || level > 5) return {};
                std::vector<Patch::Added> fields;
                if (level || codec->protocol() == 769) {
                    auto state = Tag::compound();
                    state.set("honey_level", Tag::string(std::to_string(level)));
                    auto encoded = codec->from_save(*honey, state, {});
                    if (!encoded) return {};
                    fields.push_back({*honey, std::move(*encoded)});
                }
                if (!hive.bees.empty()) {
                    const auto data = hive_tag(hive, codec->protocol());
                    auto residents = codec->from_save(*bees, *data.find("bees"), {});
                    if (!residents) return {};
                    fields.push_back({*bees, std::move(*residents)});
                }
                if (fields.empty()) return Patch{};
                return Patch::make(codec->protocol(), std::move(fields), {}, {});
            };
            game->hive_occupants = [codec, bees](const contracts::ComponentPatch& patch)
                -> std::optional<contracts::apiary::Record> {
                if (!bees || (!patch.empty() && patch.protocol() != codec->protocol())) return {};
                auto tag = protocol::nbt::Tag::compound();
                for (const auto& field : patch.added()) {
                    if (field.type != *bees) continue;
                    if (tag.find("bees") || std::ranges::find(patch.removed(), *bees) != patch.removed().end()) return {};
                    auto residents = codec->to_save(*bees, field.value, {});
                    if (!residents || codec->from_save(*bees, *residents, {}) != field.value) return {};
                    tag.set("bees", std::move(*residents));
                }
                auto parsed = read_hive(tag, codec->protocol());
                if (!parsed) return {};
                return std::move(parsed->hive);
            };
            game->block_state_of = [codec, type = codec->type_id("block_state")](
                const contracts::ComponentPatch& patch) -> std::optional<gameplay::GameData::BlockProperties> {
                if (!type || (!patch.empty() && patch.protocol() != codec->protocol())) return {};
                gameplay::GameData::BlockProperties properties;
                bool seen = false;
                for (const auto& field : patch.added()) {
                    if (field.type != *type) continue;
                    if (seen || std::ranges::find(patch.removed(), *type) != patch.removed().end()) return {};
                    seen = true;
                    const auto tag = codec->to_save(*type, field.value, {});
                    if (!tag || codec->from_save(*type, *tag, {}) != field.value) return {};
                    properties.reserve(tag->keys().size());
                    for (std::size_t i = 0; i < tag->keys().size(); ++i)
                        properties.emplace_back(tag->keys()[i], tag->items()[i].text());
                }
                return properties;
            };
            if (!load_skeleton_arrows(*codec, *game))
                return std::unexpected("unsupported skeleton ammunition");
            game->arrow_effects_of = [codec](const contracts::ItemStack& stack) {
                return arrow_effects(*codec, stack);
            };
            game->splash_effects_of = [codec](const contracts::ItemStack& stack) {
                return thrown_effects(*codec, stack, false);
            };
            game->lingering_effects_of = [codec](const contracts::ItemStack& stack) {
                return thrown_effects(*codec, stack, true);
            };
            game->consumption_of = [codec, ctx = component_context(bundle, out.registries)](const contracts::ItemStack& stack) {
                return item_consumption::resolve(*codec, ctx, stack);
            };
            game->death_protection_of = [codec, ctx = component_context(bundle, out.registries)](const contracts::ItemStack& stack) {
                return item_consumption::protection(*codec, ctx, stack);
            };
            game->item_effects_of = [codec](const contracts::ItemStack& stack) {
                return consumed_effects(*codec, stack);
            };
            game->water_bottle = [codec](const contracts::ComponentPatch& patch) {
                const auto contents = codec->potion_contents_of(patch);
                return contents && contents->potion && contents->potion == gameplay::potions::id("minecraft:water")
                    && contents->effects.empty();
            };
            game->washed_banner = [codec, ctx = component_context(bundle, out.registries)](const contracts::ComponentPatch& patch) {
                return codec->washed_banner(patch, ctx);
            };
            game->potion_of = [codec](const contracts::ComponentPatch& patch) -> std::optional<std::string_view> {
                const auto id = codec->potion_of(patch);
                const auto names = gameplay::potions::names();
                if (!id || *id >= names.size()) return std::nullopt;
                return names[*id];
            };
            game->with_potion = [codec, ctx = component_context(bundle, out.registries)](
                                    const contracts::ComponentPatch& base, std::string_view potion) -> std::optional<contracts::ComponentPatch> {
                const auto id = gameplay::potions::id(potion);
                if (!id) return std::nullopt;
                auto patch = codec->with_potion(base, *id, ctx);
                return patch ? std::optional(std::move(*patch)) : std::nullopt;
            };
        }
        if (const auto* fuel = packs->tag("item", "minecraft:brewing_fuel")) {
            for (const auto& name : *fuel)
                if (const auto item = gameplay::items::by_name(name)) game->brewing_fuel.push_back(*item);
            std::ranges::sort(game->brewing_fuel);
        }
        // Enchantments that set a broken block's experience (Silk Touch),
        // and every enchantment's minimum cost (grindstones).
        if (const auto* defined = packs->resources("enchantment")) {
            const auto ctx = component_context(bundle, out.registries);
            for (const auto& [name, text] : *defined) {
                const auto json = auth::Json::parse(text);
                if (json)
                    if (const auto* field = enchantment_fault(*json))
                        return std::unexpected(std::format("enchantment {}: {} out of range", name, field));
                if (const auto* cost = json ? json->find("min_cost") : nullptr) {
                    const auto* base = cost->find("base");
                    const auto* per = cost->find("per_level_above_first");
                    if (const auto id = ctx.id_of("enchantment", name); id && base && per)
                        game->enchantment_min_cost[*id] = {level_cost(*base), level_cost(*per)};
                }
                const auto* effects = json ? json->find("effects") : nullptr;
                const auto* list = effects ? effects->find("minecraft:block_experience") : nullptr;
                if (!list || list->kind() != auth::Json::Kind::array) continue;
                for (const auto& entry : list->items()) {
                    const auto* effect = entry.find("effect");
                    const auto* type = effect ? effect->find("type") : nullptr;
                    const auto* value = effect ? effect->find("value") : nullptr;
                    if (!type || type->as_string() != "minecraft:set" || !value || value->kind() != auth::Json::Kind::number) continue;
                    if (const auto id = ctx.id_of("enchantment", name))
                        game->block_experience_set.emplace_back(*id, static_cast<float>(value->as_number()));
                }
            }
        }
        // Anvils: each enchantment's cost, highest level, items and exclusions;
        // each item's repair materials (the material's item tag).
        const auto items_of = [&](const auth::Json* spec) {
            std::vector<std::uint16_t> ids;
            const auto add = [&](const std::string& name) {
                if (name.starts_with("#")) {
                    if (const auto* tag = packs->tag("item", name.substr(1)))
                        for (const auto& member : *tag)
                            if (const auto id = gameplay::items::by_name(member)) ids.push_back(*id);
                } else if (const auto id = gameplay::items::by_name(name)) {
                    ids.push_back(*id);
                }
            };
            if (spec && spec->kind() == auth::Json::Kind::string) add(spec->as_string());
            if (spec && spec->kind() == auth::Json::Kind::array)
                for (const auto& e : spec->items())
                    if (e.kind() == auth::Json::Kind::string) add(e.as_string());
            std::ranges::sort(ids);
            ids.erase(std::ranges::unique(ids).begin(), ids.end());
            return ids;
        };
        if (const auto* defined = packs->resources("enchantment")) {
            const auto ctx = component_context(bundle, out.registries);
            for (const auto& [name, text] : *defined) {
                const auto json = auth::Json::parse(text);
                const auto id = ctx.id_of("enchantment", name);
                if (!json || !id) continue;
                if (name == "minecraft:bane_of_arthropods") game->bane_of_arthropods = *id;
                if (name == "minecraft:looting") game->looting = *id;
                if (name == "minecraft:infinity") game->bow.infinity = *id;
                if (name == "minecraft:flame") game->bow.flame = *id;
                if (name == "minecraft:power") game->bow.power = *id;
                if (name == "minecraft:punch") game->bow.punch = *id;
                if (name == "minecraft:quick_charge") game->crossbow.quick_charge = *id;
                if (name == "minecraft:multishot") game->crossbow.multishot = *id;
                if (name == "minecraft:piercing") game->crossbow.piercing = *id;
                if (name == "minecraft:loyalty") game->trident.loyalty = *id;
                if (name == "minecraft:riptide") game->trident.riptide = *id;
                if (name == "minecraft:impaling") game->trident.impaling = *id;
                if (name == "minecraft:channeling") game->trident.channeling = *id;
                if (name == "minecraft:luck_of_the_sea") game->fishing.luck = *id;
                if (name == "minecraft:lure") game->fishing.lure = *id;
                gameplay::GameData::EnchantmentRules rules;
                if (const auto* cost = json->find("anvil_cost")) rules.anvil_cost = static_cast<std::int32_t>(cost->as_number());
                if (const auto* level = json->find("max_level")) rules.max_level = static_cast<std::int32_t>(level->as_number());
                rules.supported = items_of(json->find("supported_items"));
                if (const auto* set = json->find("exclusive_set")) {
                    std::vector<std::string> names;
                    if (set->kind() == auth::Json::Kind::string && set->as_string().starts_with("#")) {
                        if (const auto* tag = packs->tag("enchantment", set->as_string().substr(1))) names = *tag;
                    } else if (set->kind() == auth::Json::Kind::string) {
                        names.push_back(set->as_string());
                    } else if (set->kind() == auth::Json::Kind::array) {
                        for (const auto& e : set->items()) names.push_back(e.as_string());
                    }
                    for (const auto& other : names)
                        if (const auto o = ctx.id_of("enchantment", other)) rules.exclusive.push_back(*o);
                    std::ranges::sort(rules.exclusive);
                }
                game->enchantment_rules.emplace(*id, std::move(rules));
                // What it does to players: its slots and attribute modifiers
                // (refused when the data asks for what Circuit cannot do).
                auto effects = packs->external("enchantment", name)
                    ? std::expected<gameplay::enchantments::Effects, std::string>(pack_effects(name, *json, *packs))
                    : enchantment_effects(name, *json, *packs);
                if (!effects) return std::unexpected(effects.error());
                if (!effects->tick.empty() || !effects->attack_scripts.empty()) game->enchantment_commands = true;
                if (!effects->empty()) game->enchantment_effects.emplace(*id, std::move(*effects));
            }
        }
        for (const auto* tag : {"minecraft:bypasses_effects", "minecraft:bypasses_enchantments"})
            if (const auto* bypassing = packs->tag("damage_type", tag))
                game->damage_bypassing_enchantments.insert(game->damage_bypassing_enchantments.end(), bypassing->begin(), bypassing->end());
        std::ranges::sort(game->damage_bypassing_enchantments);
        if (const auto* tag = packs->tag("damage_type", "minecraft:bypasses_wolf_armor")) {
            auto& bypass = game->damage_bypassing_wolf_armor.emplace(tag->begin(), tag->end());
            std::ranges::sort(bypass);
        }
        if (const auto* tag = packs->tag("damage_type", "minecraft:bypasses_armor")) {
            auto& armor = game->damage_bypassing_armor.emplace(tag->begin(), tag->end());
            std::ranges::sort(armor);
        }
        if (const auto* tag = packs->tag("damage_type", "minecraft:bypasses_shield")) {
            auto& shields = game->damage_bypassing_shields.emplace(tag->begin(), tag->end());
            std::ranges::sort(shields);
        }
        read_pack_damage(*packs, out.registries, *game);
        for (const auto* name : {"minecraft:bypasses_resistance", "minecraft:bypasses_effects"}) {
            if (const auto* tag = packs->tag("damage_type", name)) {
                auto& list = game->damage_bypassing_resistance;
                list.insert(list.end(), tag->begin(), tag->end());
            }
        }
        std::ranges::sort(game->damage_bypassing_resistance);
        // Enchanting tables: the enchantments they offer, in the tag's order,
        // and the blocks that power them and let the power through.
        const auto levels = [&](std::string_view tag, std::vector<gameplay::GameData::TableEnchantment>& choices) {
            const auto* offered = packs->ordered_tag("enchantment", tag);
            if (!offered) return;
            if (const auto* defined = packs->resources("enchantment")) {
                const auto ctx = component_context(bundle, out.registries);
                const auto pair_of = [](const auth::Json* cost) {
                    const auto* base = cost ? cost->find("base") : nullptr;
                    const auto* per = cost ? cost->find("per_level_above_first") : nullptr;
                    return std::pair<std::int32_t, std::int32_t>{base ? level_cost(*base) : 0, per ? level_cost(*per) : 0};
                };
                for (const auto& name : *offered) {
                    const auto it = defined->find(name);
                    const auto id = ctx.id_of("enchantment", name);
                    if (it == defined->end() || !id) continue;
                    const auto json = auth::Json::parse(it->second);
                    if (!json) continue;
                    gameplay::GameData::TableEnchantment e;
                    e.id = *id;
                    if (const auto* weight = json->find("weight")) e.weight = static_cast<std::int32_t>(weight->as_number());
                    if (const auto* level = json->find("max_level")) e.max_level = static_cast<std::int32_t>(level->as_number());
                    e.min_cost = pair_of(json->find("min_cost"));
                    e.max_cost = pair_of(json->find("max_cost"));
                    const auto* primary = json->find("primary_items");
                    e.primary = items_of(primary ? primary : json->find("supported_items"));
                    choices.push_back(std::move(e));
                }
            }
        };
        levels("minecraft:in_enchanting_table", game->table_enchantments);
        levels("minecraft:on_traded_equipment", game->trades.equipment);
        {
            const auto ctx = component_context(bundle, out.registries);
            const auto* twice = packs->tag("enchantment", "minecraft:double_trade_price");
            auto books = [&](std::string_view key, auto& pool, int fixed = 0) {
                const auto* names = packs->ordered_tag("enchantment", key);
                if (!names) return;
                for (const auto& name : *names) {
                    const auto id = ctx.id_of("enchantment", name);
                    if (!id) continue;
                    const auto it = game->enchantment_rules.find(*id);
                    if (it == game->enchantment_rules.end()) continue;
                    const auto max = it->second.max_level;
                    if (max < 1 || max > 255 || fixed > max) continue;
                    pool.push_back({*id, fixed ? fixed : max, twice && std::ranges::binary_search(*twice, name)});
                }
            };
            books("minecraft:tradeable", game->trades.books);
            if (game->trade_rebalance) {
                // One master level per VillagerType, independent of book price.
                constexpr int master[]{3, 3, 2, 3, 1, 1, 2};
                static_assert(std::size(master) == std::size(contracts::villager_types));
                for (std::size_t i = 0; i < std::size(master); ++i) {
                    const auto prefix = "minecraft:trades/" + std::string(contracts::villager_types[i]);
                    books(prefix + "_common", game->trades.common[i]);
                    books(prefix + "_special", game->trades.special[i], master[i]);
                }
                if (const auto* entries = packs->resources("enchantment_provider")) {
                    for (const auto& [name, text] : *entries) {
                        if (!name.starts_with("minecraft:trades/")) continue;
                        const auto json = auth::Json::parse(text);
                        if (!json) continue;
                        const auto* kind = json->string("type");
                        const auto* effect = json->string("enchantment");
                        const auto* level = json->find("level");
                        if (!kind || *kind != "minecraft:single" || !effect || !level ||
                            level->kind() != auth::Json::Kind::number) continue;
                        const auto id = ctx.id_of("enchantment", *effect);
                        const auto value = level->as_number();
                        if (!id || !(value >= 1 && value <= 255) || int(value) != value) continue;
                        const auto rule = game->enchantment_rules.find(*id);
                        if (rule != game->enchantment_rules.end() && value <= rule->second.max_level)
                            game->trades.armor.emplace(name, std::pair{*id, int(value)});
                    }
                }
            }
        }
        levels("minecraft:on_random_loot", game->fishing.enchantments);
        if (const auto* codec = protocol::ComponentCodec::for_protocol(bundle.schema.component_schema)) {
            const auto checked = rewards::check_files(*packs, *game, *tables, *codec, predicates, bundle.schema.content_release);
            if (!checked) return std::unexpected(checked.error());
            // The block reader accepts some malformed tables as empty. A
            // newly exposed standing table can also need the reward compiler,
            // which chooses its programs from the block reader's refusals.
            const auto* files = packs->resources("loot_table");
            if (std::ranges::any_of(packs->external_files("loot_table"), [&](const auto& row) {
                    return row.first.starts_with("minecraft:blocks/") && !files->contains(row.first);
                })) {
                auto rebound = compile_block_loot(*packs, bundle, out.registries);
                // Keep the original diagnostics only where no table took over.
                for (const auto& [id, reason] : out.loot.refusals_by_block) {
                    if (rebound.tables.contains(id) || rebound.refusals_by_block.contains(id)) continue;
                    ++rebound.blocks;
                    ++rebound.refused[reason];
                    rebound.refusals_by_block.emplace(id, reason);
                }
                game->block_loot = std::move(rebound.tables);
                rebound.tables.clear();
                out.loot = std::move(rebound);
            }
        }
        game->fishing.pools = fishing_loot(*packs, *tables, *game);
        if (bundle.rules && bundle.rules->id == contracts::portal_rules) {
            game->bonus_chest = bonus_loot(*packs, *tables);
            // A named trial profile uses the same fields as the inline
            // NBT form. An unavailable profile cannot fall back to a
            // different set of mob or reward probabilities.
            if (const auto* profiles = packs->resources("trial_spawner")) {
                for (const auto& [name, text] : *profiles) {
                    if (text.size() > 128 * 1024 || !auth::Json::parse(text)) continue;
                    const auto body = storage_literal(text, bundle.protocol == 772);
                    if (body) if (auto cfg = read_trial_config(*body))
                        game->trial_profiles.emplace(name, std::move(*cfg));
                }
            }
            if (const auto* codec = protocol::ComponentCodec::for_protocol(bundle.schema.component_schema)) {
                compile_reward_tables(*game, *packs, *tables, *codec, component_context(bundle, out.registries));
                bind_block_rewards(*game, out.loot, *packs, bundle.schema.content_release,
                                   bundle.rules && bundle.rules->id == contracts::portal_rules);
            }
        }
        const auto blocks_of = [&](std::string_view tag) {
            std::vector<std::uint32_t> blocks;
            if (const auto* members = packs->tag("block", tag))
                for (const auto& member : *members)
                    if (const auto b = gameplay::registry::find_block(bundle.schema.content_release, member)) blocks.push_back(*b);
            std::ranges::sort(blocks);
            return blocks;
        };
        // Armor dye: the items it takes.
        if (const auto* dyeable = packs->tag("item", "minecraft:dyeable"))
            for (const auto& member : *dyeable)
                if (const auto id = gameplay::items::by_name(member)) game->dyeable.push_back(*id);
        std::ranges::sort(game->dyeable);
        // Decorated pots: the items they take.
        if (const auto* ingredients = packs->tag("item", "minecraft:decorated_pot_ingredients"))
            for (const auto& member : *ingredients)
                if (const auto id = gameplay::items::by_name(member)) game->pot_ingredients.push_back(*id);
        std::ranges::sort(game->pot_ingredients);
        if (const auto* tools = packs->tag("item", "minecraft:breaks_decorated_pots"))
            for (const auto& member : *tools)
                if (const auto id = gameplay::items::by_name(member)) game->pot_breakers.push_back(*id);
        std::ranges::sort(game->pot_breakers);
        // Lecterns: the books they take, and a book's pages.
        if (const auto* books = packs->tag("item", "minecraft:lectern_books"))
            for (const auto& member : *books)
                if (const auto id = gameplay::items::by_name(member)) game->lectern_books.push_back(*id);
        std::ranges::sort(game->lectern_books);
        if (const auto* books = packs->tag("item", "minecraft:bookshelf_books"))
            for (const auto& member : *books)
                if (const auto id = gameplay::items::by_name(member)) game->bookshelf_books.push_back(*id);
        std::ranges::sort(game->bookshelf_books);
        // Beacons: their pyramid blocks and payments.
        game->beacon_base_blocks = blocks_of("minecraft:beacon_base_blocks");
        if (const auto* payments = packs->tag("item", "minecraft:beacon_payment_items"))
            for (const auto& member : *payments)
                if (const auto id = gameplay::items::by_name(member)) game->beacon_payment_items.push_back(*id);
        std::ranges::sort(game->beacon_payment_items);
        if (const auto* codec = protocol::ComponentCodec::for_protocol(bundle.schema.component_schema))
        {
            game->book_pages = [codec](const contracts::ItemStack& book) { return codec->book_pages_of(book.components); };
            game->writable_book = [codec, ctx = component_context(bundle, out.registries)](std::int32_t pages) -> std::optional<contracts::ComponentPatch> {
                auto patch = codec->writable_book(pages, ctx);
                return patch ? std::optional(std::move(*patch)) : std::nullopt;
            };
            // Shulker box items' contents: their stacks' protocol item ids
            // are the version's.
            const auto item_of = [tables](std::int32_t wire) -> std::optional<std::uint16_t> {
                const auto name = tables->item_name(wire);
                return name ? gameplay::items::by_name(*name) : std::nullopt;
            };
            const auto wire_of = [tables](std::uint16_t item) -> std::optional<std::int32_t> {
                const auto* info = gameplay::items::info(item);
                return info ? tables->item_id(info->name) : std::nullopt;
            };
            game->placed_container = [codec, ctx = component_context(bundle, out.registries)](
                                         const contracts::ComponentPatch& rest) {
                return placed_container(*codec, ctx, rest);
            };
            using List = protocol::ComponentCodec::StackList;
            const auto read_stacks = [codec, item_of, ctx = component_context(bundle, out.registries)](
                                         List list, const contracts::ComponentPatch& patch)
                                             -> std::optional<std::vector<contracts::ItemStack>> {
                auto stacks = codec->container_of(patch, ctx, item_of,
                    [](contracts::ItemStack& stack, std::int32_t protocol, std::optional<std::int32_t> damage) noexcept {
                        if (!gameplay::items::assign_damage(stack, protocol, damage)) return false;
                        // An explicit zero on an already durable item would be
                        // indistinguishable from its absent wire delta.
                        return damage != 0 || !gameplay::items::info(stack.item)->max_damage;
                    }, list);
                if (!stacks) return {};
                for (const auto& stack : *stacks) {
                    // Saved charges keep counts up to 99 even on otherwise
                    // unstackable items. The dense codec checks this range.
                    if (stack.empty()) continue;
                    if (list != List::charged_projectiles && stack.count > gameplay::items::max_stack(stack)) return {};
                    if (stack.damage > gameplay::items::max_damage(stack)) return {};
                }
                return std::move(*stacks);
            };
            const auto write_stacks = [codec, wire_of, ctx = component_context(bundle, out.registries)](
                                          List list, const contracts::ComponentPatch& base,
                                          std::span<const contracts::ItemStack> stacks) -> std::optional<contracts::ComponentPatch> {
                auto patch = codec->with_container(base, stacks, ctx, wire_of,
                    [](const contracts::ItemStack& stack) noexcept -> std::optional<protocol::WirePatch> {
                        auto parts = gameplay::items::split_damage(stack);
                        if (!parts) return {};
                        return protocol::WirePatch{parts->damage, std::move(parts->rest)};
                    }, list);
                return patch ? std::optional(std::move(*patch)) : std::nullopt;
            };
            game->container_of = std::bind_front(read_stacks, List::container);
            game->with_container = std::bind_front(write_stacks, List::container);
            game->with_container_loot = [codec, ctx = component_context(bundle, out.registries)](
                const contracts::ComponentPatch& base, std::string_view table, std::int64_t seed)
                -> std::optional<contracts::ComponentPatch> {
                using protocol::nbt::Tag;
                const auto type = codec->type_id("container_loot");
                if (!type) return {};
                auto saved = Tag::compound();
                saved.set("loot_table", Tag::string(std::string(table)));
                if (seed) saved.set("seed", Tag::long_(seed));
                auto value = codec->from_save(*type, saved, ctx);
                if (!value) return {};
                auto part = contracts::ComponentPatch::make(codec->protocol(), {{*type, std::move(*value)}}, {}, {});
                auto patch = codec->with_component_from(base, part, "container_loot");
                return patch ? std::optional(std::move(*patch)) : std::nullopt;
            };
            game->container_loot_of = [codec, ctx = component_context(bundle, out.registries)](
                const contracts::ComponentPatch& patch) -> std::optional<gameplay::GameData::SealedItem> {
                const auto type = codec->type_id("container_loot");
                const auto added = patch.added();
                const auto part = type ? std::ranges::find(added, *type, &contracts::ComponentPatch::Added::type) : added.end();
                if (part == added.end()) return {};
                const auto saved = codec->to_save(*type, part->value, ctx);
                const auto* table = saved ? saved->find("loot_table") : nullptr;
                if (!table) return {};
                const auto* seed = saved->find("seed");
                std::vector<contracts::ComponentPatch::Added> rest;
                std::ranges::remove_copy(added, std::back_inserter(rest), *type, &contracts::ComponentPatch::Added::type);
                const auto removed = patch.removed();
                return gameplay::GameData::SealedItem{table->text(), seed ? seed->integer() : 0,
                    contracts::ComponentPatch::make(codec->protocol(), std::move(rest), {removed.begin(), removed.end()}, patch.typed())};
            };
            game->bundle_of = std::bind_front(read_stacks, List::bundle);
            game->with_bundle = std::bind_front(write_stacks, List::bundle);
            game->charged_projectiles_of = std::bind_front(read_stacks, List::charged_projectiles);
            game->with_charged_projectiles = std::bind_front(write_stacks, List::charged_projectiles);
            game->trident.glint_override = codec->type_id("enchantment_glint_override");
            if (const auto type = codec->type_id("intangible_projectile")) {
                const auto marker = contracts::ComponentPatch::make(codec->protocol(), {{*type, {std::byte{10}, std::byte{0}}}}, {}, {});
                game->intangible_projectile_of = [marker](const contracts::ComponentPatch& patch) {
                    return patch.protocol() == marker.protocol() && std::ranges::contains(patch.added(), marker.added().front());
                };
                game->with_intangible_projectile = [codec, marker, ctx = component_context(bundle, out.registries)](
                                                      const contracts::ItemStack& stack) -> std::optional<contracts::ItemStack> {
                    const auto& base = stack.components;
                    if (stack.empty() || stack.count > contracts::max_stack_size ||
                        (!base.empty() && base.protocol() != codec->protocol())) return {};
                    const auto parts = gameplay::items::split_damage(stack);
                    if (!parts) return {};
                    const auto checked = codec->check(parts->rest, ctx);
                    if (!checked || *checked != parts->rest) return {};
                    for (const auto& part : base.added())
                        if (part.type == marker.added().front().type && part.value != marker.added().front().value) return {};
                    auto patch = codec->with_component_from(base, marker, "intangible_projectile");
                    if (!patch) return {};
                    return contracts::ItemStack{stack.item, stack.count, stack.damage, std::move(*patch)};
                };
            }
            game->place_pot = [codec, ctx = component_context(bundle, out.registries)](
                    const contracts::ComponentPatch& patch, std::array<std::uint16_t, 4>& sides)
                    -> std::optional<contracts::ComponentPatch> {
                const auto type = codec->type_id("pot_decorations");
                if (!type || (!patch.empty() && patch.protocol() != codec->protocol())) return {};
                sides.fill(gameplay::items::brick);
                std::vector<contracts::ComponentPatch::Added> rest;
                for (const auto& part : patch.added()) {
                    // State properties have already been applied to the placed block.
                    if (codec->type_name(part.type) == "block_state") continue;
                    if (part.type != *type) {
                        rest.push_back(part);
                        continue;
                    }
                    const auto tag = codec->to_save(part.type, part.value, ctx);
                    if (!tag || tag->items().size() != sides.size()) return {};
                    for (std::size_t i = 0; i < sides.size(); ++i) {
                        const auto item = gameplay::items::by_name(tag->items()[i].text());
                        if (!item) return {};
                        sides[i] = *item;
                    }
                }
                std::vector<std::uint16_t> removed;
                for (auto id : patch.removed()) if (id != *type) removed.push_back(id);
                return contracts::ComponentPatch::make(codec->protocol(), std::move(rest),
                                                       std::move(removed), patch.typed());
            };
            // Decorated pots' decorations: the version's item ids too.
            game->pot_decorations = [codec, wire_of, ctx = component_context(bundle, out.registries)](
                                        std::span<const std::uint16_t, 4> items) -> std::optional<contracts::ComponentPatch> {
                auto patch = codec->pot_decorations(items, ctx, wire_of);
                return patch ? std::optional(std::move(*patch)) : std::nullopt;
            };
        }
        game->power_providers = blocks_of("minecraft:enchantment_power_provider");
        game->power_transmitters = blocks_of("minecraft:enchantment_power_transmitter");
        for (std::uint16_t item = 1; const auto* info = gameplay::items::info(item); ++item) {
            std::string_view n = info->name;
            n.remove_prefix(10);
            const auto tool = n.ends_with("_sword") || n.ends_with("_shovel") || n.ends_with("_pickaxe") || n.ends_with("_axe") || n.ends_with("_hoe");
            const auto armor = n.ends_with("_helmet") || n.ends_with("_chestplate") || n.ends_with("_leggings") || n.ends_with("_boots");
            std::string tag;
            for (const auto& [material, tools, armors] : std::initializer_list<std::tuple<std::string_view, std::string_view, std::string_view>>{
                     {"wooden_", "wooden_tool_materials", ""}, {"stone_", "stone_tool_materials", ""},
                     {"iron_", "iron_tool_materials", "repairs_iron_armor"}, {"golden_", "gold_tool_materials", "repairs_gold_armor"},
                     {"diamond_", "diamond_tool_materials", "repairs_diamond_armor"},
                     {"netherite_", "netherite_tool_materials", "repairs_netherite_armor"}, {"leather_", "", "repairs_leather_armor"},
                     {"chainmail_", "", "repairs_chain_armor"}})
                if (n.starts_with(material)) tag = std::string(tool ? tools : armor ? armors : "");
            if (n == "turtle_helmet") tag = "repairs_turtle_helmet";
            if (n == "wolf_armor") tag = "repairs_wolf_armor";
            if (n == "shield") tag = "wooden_tool_materials";
            std::vector<std::uint16_t> materials;
            if (!tag.empty()) {
                if (const auto* members = packs->tag("item", "minecraft:" + tag))
                    for (const auto& member : *members)
                        if (const auto id = gameplay::items::by_name(member)) materials.push_back(*id);
            } else if (n == "elytra") {
                materials.push_back(gameplay::items::phantom_membrane);
            } else if (n == "mace") {
                materials.push_back(gameplay::items::breeze_rod);
            }
            std::ranges::sort(materials);
            if (!materials.empty()) game->repair_materials.emplace(item, std::move(materials));
        }
        if (const auto* codec = protocol::ComponentCodec::for_protocol(bundle.schema.component_schema)) {
            game->repair_cost_of = [codec](const contracts::ComponentPatch& patch) { return codec->repair_cost_of(patch); };
            game->int_component = [codec](const contracts::ComponentPatch& patch, std::string_view component) { return codec->varint_of(patch, component); };
            // Survey tags are resolved from the selected pack stack,
            // including changes made by an operator to site membership.
            for (const auto name : {"plains_village", "desert_village", "savanna_village", "snowy_village",
                                    "taiga_village", "jungle_explorer", "swamp_explorer", "woodland_explorer",
                                    "ocean_explorer", "trial_chambers", "treasure"}) {
                const auto tag = "minecraft:on_" + std::string(name) + "_maps";
                if (const auto* targets = packs->tag("worldgen/structure", tag))
                    game->map_targets.emplace(name, *targets);
            }
            if (const auto* water = packs->tag("worldgen/biome", "minecraft:water_on_map_outlines"))
                game->water_on_maps.insert(water->begin(), water->end());
            game->explorer_map = [codec, ctx = component_context(bundle, out.registries)](
                std::int32_t id, std::int32_t color, std::string_view label, contracts::BlockPos site,
                std::string_view type) { return codec->explorer_map(id, color, label, site, type, ctx); };
            game->with_int_component = [codec, ctx = component_context(bundle, out.registries)](
                                           const contracts::ComponentPatch& base, std::string_view component,
                                           std::optional<std::int32_t> value) -> std::optional<contracts::ComponentPatch> {
                auto patch = codec->with_varint(base, component, value, ctx);
                return patch ? std::optional(std::move(*patch)) : std::nullopt;
            };
            game->custom_name_of = [codec](const contracts::ComponentPatch& patch) { return codec->custom_name_of(patch); };
            install_fish_buckets(*game, *codec, component_context(bundle, out.registries));
            game->egg_data_of = [codec, ctx = component_context(bundle, out.registries)](
                                    const contracts::ComponentPatch& patch) { return egg_data(*codec, ctx, patch); };
            game->banner_layers = [codec](const contracts::ComponentPatch& patch) { return codec->banner_layers(patch); };
            game->place_banner = [codec, ctx = component_context(bundle, out.registries)](const contracts::ComponentPatch& patch) {
                return banners::place(patch, *codec, ctx);
            };
            game->collect_banner = [codec, ctx = component_context(bundle, out.registries)](const contracts::Blob& saved) {
                return banners::collect(saved, *codec, ctx);
            };
            game->banner_label = [codec, ctx = component_context(bundle, out.registries)](
                                     const contracts::Blob& saved) -> contracts::Blob {
                protocol::Reader input(saved.bytes());
                const auto block = protocol::nbt::read_network(input);
                if (!block || input.remaining()) return {};
                const auto* name = block->find("CustomName");
                if (!name) return {};
                auto bytes = codec->from_save(*codec->type_id("custom_name"), *name, ctx);
                if (!bytes || bytes->size() > gameplay::map_name_limit) return {};
                return contracts::Blob(std::move(*bytes));
            };
            game->dyed_color_of = [codec](const contracts::ComponentPatch& patch) { return codec->dyed_color_of(patch); };
            game->with_dyed_color = [codec, ctx = component_context(bundle, out.registries)](
                                        const contracts::ComponentPatch& base, std::int32_t rgb) -> std::optional<contracts::ComponentPatch> {
                auto patch = codec->with_dyed_color(base, rgb, ctx);
                return patch ? std::optional(std::move(*patch)) : std::nullopt;
            };
            game->with_component_from = [codec](const contracts::ComponentPatch& base, const contracts::ComponentPatch& from,
                                                std::string_view name) -> std::optional<contracts::ComponentPatch> {
                auto patch = codec->with_component_from(base, from, name);
                return patch ? std::optional(std::move(*patch)) : std::nullopt;
            };
            game->firework_star = [codec, ctx = component_context(bundle, out.registries)](
                                      std::int32_t shape, std::span<const std::int32_t> colors, bool trail,
                                      bool twinkle) -> std::optional<contracts::ComponentPatch> {
                auto patch = codec->firework_star(shape, colors, trail, twinkle, ctx);
                return patch ? std::optional(std::move(*patch)) : std::nullopt;
            };
            game->with_fade_colors = [codec, ctx = component_context(bundle, out.registries)](
                                         const contracts::ComponentPatch& base, std::span<const std::int32_t> fades) -> std::optional<contracts::ComponentPatch> {
                auto patch = codec->with_fade_colors(base, fades, ctx);
                return patch ? std::optional(std::move(*patch)) : std::nullopt;
            };
            game->fireworks_of = [codec, type = codec->type_id("fireworks")](
                                     const contracts::ComponentPatch& patch) -> std::optional<gameplay::GameData::Fireworks> {
                using Fireworks = gameplay::GameData::Fireworks;
                if (!type || (!patch.empty() && patch.protocol() != codec->protocol())) return {};
                if (std::ranges::contains(patch.removed(), *type)) return Fireworks{0};
                for (const auto& part : patch.added()) {
                    if (part.type != *type) continue;
                    // Validate the full list before exposing either counter.
                    const auto value = codec->to_save(*type, part.value, {});
                    if (!value) return {};
                    Fireworks result{0};
                    if (const auto* flight = value->find("flight_duration"))
                        result.flight = static_cast<std::uint8_t>(flight->integer());
                    if (const auto* stars = value->find("explosions"))
                        result.explosions = static_cast<std::uint16_t>(stars->items().size());
                    return result;
                }
                return Fireworks{};
            };
            game->firework_rocket = [codec, ctx = component_context(bundle, out.registries)](
                                        std::int32_t flight, std::span<const contracts::ComponentPatch> stars) -> std::optional<contracts::ComponentPatch> {
                auto patch = codec->firework_rocket(flight, stars, ctx);
                return patch ? std::optional(std::move(*patch)) : std::nullopt;
            };
            game->with_book_pages = [codec, ctx = component_context(bundle, out.registries)](
                                        const contracts::ComponentPatch& base, std::span<const std::string> pages) -> std::optional<contracts::ComponentPatch> {
                auto patch = codec->with_book_pages(base, pages, ctx);
                return patch ? std::optional(std::move(*patch)) : std::nullopt;
            };
            game->book_generation = [codec](const contracts::ComponentPatch& patch) { return codec->book_generation(patch); };
            game->with_book_generation = [codec, ctx = component_context(bundle, out.registries)](
                                             const contracts::ComponentPatch& base, std::int32_t generation) -> std::optional<contracts::ComponentPatch> {
                auto patch = codec->with_book_generation(base, generation, ctx);
                return patch ? std::optional(std::move(*patch)) : std::nullopt;
            };
            game->signed_book = [codec, ctx = component_context(bundle, out.registries)](
                                    const contracts::ComponentPatch& base, std::span<const std::string> pages, std::string_view title,
                                    std::string_view author) -> std::optional<contracts::ComponentPatch> {
                auto patch = codec->signed_book(base, pages, title, author, ctx);
                return patch ? std::optional(std::move(*patch)) : std::nullopt;
            };
            game->with_custom_name = [codec, ctx = component_context(bundle, out.registries)](
                                         const contracts::ComponentPatch& base, const std::optional<std::string>& name) -> std::optional<contracts::ComponentPatch> {
                auto patch = codec->with_custom_name(base, name, ctx);
                return patch ? std::optional(std::move(*patch)) : std::nullopt;
            };
        }
        // Names as a player sees them, in English: what an anvil compares a
        // typed name with. A custom name's text; else a potion's name (its
        // potion without long_ or strong_); else the item's, from the jar's
        // language file (or its id in title case without one).
        {
            const auto& language = packs->language();
            std::unordered_map<std::uint16_t, std::string> names;
            for (std::uint16_t item = 1; const auto* info = gameplay::items::info(item); ++item) {
                const auto id = info->name.substr(10);
                std::string name;
                for (const auto* prefix : {"item.minecraft.", "block.minecraft."})
                    if (const auto it = language.find(prefix + std::string(id)); name.empty() && it != language.end()) name = it->second;
                if (name.empty()) {
                    bool start = true;
                    for (const char ch : id) {
                        name += ch == '_' ? ' ' : start ? static_cast<char>(std::toupper(static_cast<unsigned char>(ch))) : ch;
                        start = ch == '_';
                    }
                }
                names.emplace(item, std::move(name));
            }
            std::unordered_map<std::string, std::string> potion_names;
            for (const auto& [key, text] : language)
                if (key.find(".effect.") != std::string::npos && key.starts_with("item.minecraft.")) potion_names.emplace(key, text);
            game->display_name = [codec = protocol::ComponentCodec::for_protocol(bundle.schema.component_schema), names = std::move(names),
                                  potion_names = std::move(potion_names)](const contracts::ItemStack& stack) -> std::string {
                if (codec)
                    if (auto custom = codec->custom_name_of(stack.components)) return std::move(*custom);
                const auto item = gameplay::items::info(stack.item);
                if (codec && item
                    && (stack.item == gameplay::items::potion || stack.item == gameplay::items::splash_potion
                        || stack.item == gameplay::items::lingering_potion || stack.item == gameplay::items::tipped_arrow)) {
                    const auto potion = potion_suffix(*codec, stack.components);
                    const auto key = std::format("item.minecraft.{}.effect.{}", item->name.substr(10), potion);
                    if (const auto it = potion_names.find(key); it != potion_names.end()) return it->second;
                    return key;
                }
                const auto it = names.find(stack.item);
                return it == names.end() ? std::string{} : it->second;
            };
        }
        if (const auto* curses = packs->tag("enchantment", "minecraft:curse")) {
            const auto ctx = component_context(bundle, out.registries);
            for (const auto& name : *curses)
                if (const auto id = ctx.id_of("enchantment", name)) game->curses.push_back(*id);
            std::ranges::sort(game->curses);
        }
        if (const auto* keeps = packs->tag("enchantment", "minecraft:prevents_decorated_pot_shattering")) {
            const auto ctx = component_context(bundle, out.registries);
            for (const auto& name : *keeps)
                if (const auto id = ctx.id_of("enchantment", name)) game->keeps_pot.push_back(*id);
        }
        if (const auto* smelts = packs->tag("enchantment", "minecraft:smelts_loot")) {
            const auto ctx = component_context(bundle, out.registries);
            for (const auto& name : *smelts)
                if (const auto id = ctx.id_of("enchantment", name)) game->smelts_loot.push_back(*id);
        }
        if (const auto* keeps = packs->tag("enchantment", "minecraft:prevents_infested_spawns")) {
            const auto ctx = component_context(bundle, out.registries);
            for (const auto& name : *keeps)
                if (const auto id = ctx.id_of("enchantment", name)) game->keeps_infested.push_back(*id);
        }
        {
            const auto ctx = component_context(bundle, out.registries);
            game->silk_touch = ctx.id_of("enchantment", "minecraft:silk_touch");
            if (const auto* keeps = packs->tag("enchantment", "minecraft:prevents_bee_spawns_when_mining"))
                for (const auto& name : *keeps)
                    if (const auto id = ctx.id_of("enchantment", name)) game->keeps_bees.push_back(*id);
        }
        if (const auto* keeps = packs->tag("enchantment", "minecraft:prevents_ice_melting")) {
            const auto ctx = component_context(bundle, out.registries);
            for (const auto& name : *keeps)
                if (const auto id = ctx.id_of("enchantment", name)) game->keeps_ice.push_back(*id);
        }
        game->flowers = biome_flowers(bundle, *packs);
        for (auto i = loader_notes; i < packs->notes().size(); ++i) std::cerr << packs->notes()[i] + "\n";
        predicates.part_test = [game, tables, codec = protocol::ComponentCodec::for_protocol(bundle.schema.component_schema),
                                context = predicates](std::string_view component, std::string_view value, const data::DataPacks& stack)
            -> std::function<bool(const contracts::ItemStack&)> {
            const auto json = auth::Json::parse(value);
            if (!json || !codec) return {};
            // The test reads the game data, which an old command may outlive.
            auto test = compile_component_test(component, *json, true, *game, stack, *tables, *codec, context);
            if (!test) return {};
            return [game, test = std::move(test)](const contracts::ItemStack& item) { return test(item); };
        };
        out.game = std::move(game);
        out.packs = std::move(*packs);
        out.components = std::move(predicates);
    } else {
        // Without data packs: the hand-made tags the registries need.
        for (const auto& r : synced_tags(bundle.schema.registries)) {
            NumberedTags numbered{std::string(r.registry), {}};
            const auto registry = r.registry.substr(r.registry.find(':') + 1);
            for (const auto& [name, entries] : r.tags) {
                std::vector<std::int32_t> ids;
                for (const auto e : entries) ids.push_back(number(registry, e, *tables, out.registries).value());
                numbered.tags.emplace_back(std::string(name), std::move(ids));
            }
            out.tags.push_back(std::move(numbered));
        }
        out.components = component_context(bundle, out.registries);
    }
    return out;
}
} // namespace

std::expected<ServerData, std::string> load_server_data(const contracts::VersionBundle& bundle, const data::PackOptions& options) {
    auto loaded = compile_data(bundle, options, {});
    // A user pack, even one named vanilla, cannot opt into this layout.
    if (!loaded || options.vanilla_jar.empty() || !options.packs.empty()) return loaded;
    if (!loaded->packs) return std::unexpected("missing operator pack");
    auto packets = project_registries(bundle.protocol, *loaded->packs, loaded->registries);
    // A world that knew the entries of a pack keeps their numbers without it.
    if (!packets && loaded->pack_registries) return loaded;
    if (!packets) return std::unexpected(packets.error());
    loaded->complete_.emplace(loaded->packs->packs().front().sha256, loaded->registries, std::move(*packets), std::nullopt);
    return loaded;
}

std::expected<ServerData, std::string> load_experimental_server_data(
    const contracts::VersionBundle& bundle, const data::PackOptions& options, std::string_view experiment) {
    if (experiment.empty() || !data::valid_experiments(experiment))
        return std::unexpected("expected supported built-in experiments, each at most once");
    if (options.vanilla_jar.empty())
        return std::unexpected("a server experiment requires the official jar");
    const auto known = contracts::BundleRegistry::find(bundle.id);
    if (!known || (*known)->protocol != bundle.protocol || (*known)->game_version != bundle.game_version ||
        (*known)->schema.registries != bundle.schema.registries || (*known)->schema.content_release != bundle.schema.content_release ||
        (*known)->schema.component_schema != bundle.schema.component_schema)
        return std::unexpected("unsupported experimental configuration version");
    auto loaded = compile_data(bundle, options, experiment);
    if (!loaded) return loaded;
    if (!loaded->packs) return std::unexpected("missing operator pack");
    // With external packs the definitions stand in `pack_registries`.
    auto packets = loaded->pack_registries ? std::expected<std::vector<protocol::Bytes>, std::string>{}
        : project_registries(bundle.protocol, *loaded->packs, loaded->registries, experiment);
    if (!packets) return std::unexpected(packets.error());
    const auto& stack = loaded->packs->packs();
    ServerData::Experiment selected{bundle.protocol, std::string(experiment), {}, loaded->tags};
    for (const auto& pack : stack | std::views::drop(1)) selected.sha256.push_back(pack.sha256);
    loaded->complete_.emplace(stack.front().sha256, loaded->registries, std::move(*packets), std::move(selected));
    return loaded;
}

std::string_view ServerData::experiment() const noexcept {
    if (!complete_ || !complete_->experiment) return {};
    return complete_->experiment->name;
}

std::optional<std::int32_t> ServerData::experiment_protocol() const noexcept {
    if (!complete_ || !complete_->experiment) return std::nullopt;
    return complete_->experiment->protocol;
}

std::span<const protocol::Bytes> ServerData::registry_packets() const {
    if (dialogs && (!packs || !dialogs->matches(packs->fingerprint(), {registries, tags})))
        throw std::invalid_argument("configured data does not match the prepared dialog registry");
    const auto name = experiment();
    if (packs && packs->builtin_experiment() != name)
        throw std::invalid_argument("experimental data requires a matching prepared configuration");
    // The listener advertises the prepared selection, but play reads
    // these switches from the game data, which an embedded host can replace.
    if (game && (game->minecart_improvements != data::selects_experiment(name, "minecart_improvements") ||
                 game->redstone_experiments != data::selects_experiment(name, "redstone_experiments") ||
                 game->trade_rebalance != data::selects_experiment(name, "trade_rebalance")))
        throw std::invalid_argument("gameplay flags do not match the prepared experiment");
    const auto own = [&]() -> std::span<const protocol::Bytes> {
        if (!pack_registries) return {};
        if (pack_registries->fingerprint != fingerprint())
            throw std::invalid_argument("configured data does not match the prepared pack registries");
        if (tags.empty() || !std::ranges::equal(registries, pack_registries->ids, [](const auto& a, const auto& b) {
                return a.registry == b.registry && a.entries == b.entries;
            })) throw std::invalid_argument("configured data does not match the numbers of its pack registries");
        return pack_registries->full;
    };
    if (!complete_) return own();
    // Embedded callers can replace the named tables before constructing a
    // listener. Never pair cached definitions with different numeric IDs.
    const auto same = [](const auto& a, const auto& b) { return a.registry == b.registry && a.entries == b.entries; };
    const auto& selected = complete_->experiment;
    if (!packs || packs->packs().size() != (selected ? selected->sha256.size() : 0U) + 1 || packs->packs().front().sha256 != complete_->jar_sha256 ||
        tags.empty() || !std::ranges::equal(registries, complete_->ids, same))
        throw std::invalid_argument("configured data does not match the prepared registry definitions");
    if (selected) {
        const auto same_tags = [](const auto& a, const auto& b) { return a.registry == b.registry && a.tags == b.tags; };
        if (!std::ranges::equal(packs->packs() | std::views::drop(1), selected->sha256, {}, &data::PackInfo::sha256) || !game || game->fingerprint != fingerprint() ||
            !std::ranges::equal(tags, selected->tags, same_tags))
            throw std::invalid_argument("configured data does not match the prepared experiment");
    }
    return pack_registries ? own() : complete_->packets;
}

std::string describe(const ServerData& data) {
    std::string out;
    if (!data.packs) return "no data packs: the public tables only\n";
    for (const auto& p : data.packs->packs()) out += std::format("pack {}: {} files from {} (SHA-256 {})\n", p.name, p.files, p.origin, p.sha256);
    out += std::format("fingerprint {}\n", data.fingerprint());
    for (const auto& [registry, tags] : data.packs->tags()) out += std::format("tags {}: {}\n", registry, tags.size());
    const bool tags = data.packs->tags().contains("function");
    if (tags || data.packs->resources("function")) {
        out += std::format("functions available: {}\n", data.functions.size());
        if (tags) out += std::format("function tags available: {}\n", data.functions.tag_count());
        for (const auto& note : data.functions.notes()) out += std::format("note: {}\n", note);
    }
    for (const auto* kind : {"enchantment", "loot_table", "recipe"})
        if (const auto* r = data.packs->resources(kind)) out += std::format("resources {}: {}\n", kind, r->size());
    out += std::format("registries sent: {}; tag registries sent: {}\n", data.registries.size(), data.tags.size());
    // Where the tags disagree with the public registry data about tools.
    constexpr std::string_view tool_names[]{"none", "pickaxe", "axe", "shovel", "hoe"};
    std::size_t tools = 0, tiers = 0;
    std::vector<std::string> differences;
    for (const auto& [block, t] : data.game->block_tools) {
        const auto info = gameplay::registry::block(block);
        if (info.tool == t.tool && info.tier == t.tier) continue;
        tools += info.tool != t.tool;
        tiers += info.tier != t.tier;
        differences.push_back(std::format("{} ({} {} -> {} {})", info.name, tool_names[static_cast<int>(info.tool)], info.tier,
                                          tool_names[static_cast<int>(t.tool)], t.tier));
    }
    std::ranges::sort(differences);
    out += std::format("blocks without rules: {}; tool differs from the public data for {}, tier for {}\n",
                       data.game->block_tools.size(), tools, tiers);
    for (const auto& d : differences) out += "  " + d + "\n";
    // Loot tables and recipes the rules use, and why not the others.
    out += std::format("block loot tables including aliases: {}; used: {}\n", data.loot.blocks, data.game->block_loot.size());
    for (const auto& [reason, n] : data.loot.refused) out += std::format("  not used ({}): {}\n", reason, n);
    std::size_t valid = 0;
    for (const auto& [type, n] : data.recipes.valid) valid += n;
    out += std::format("recipes: {} valid; crafting recipes the rules match: {}\n", valid, data.game->crafting.size());
    for (const auto& [type, n] : data.recipes.valid) out += std::format("  {}: {}\n", type, n);
    for (const auto& [reason, n] : data.recipes.not_crafted) out += std::format("  not crafted ({}): {}\n", reason, n);
    for (const auto& [reason, n] : data.recipes.invalid) out += std::format("  invalid ({}): {}\n", reason, n);
    for (const auto& n : data.packs->notes()) out += "note: " + n + "\n";
    return out;
}

std::expected<std::shared_ptr<const gameplay::GameData>, std::string> load_game_data(const contracts::VersionBundle& bundle,
                                                                                      const data::PackOptions& options) {
    auto loaded = load_server_data(bundle, options);
    if (!loaded) return std::unexpected(loaded.error());
    return loaded->game;
}

std::expected<std::string, std::string> data_report(const contracts::VersionBundle& bundle, const data::PackOptions& options,
                                                    std::string_view experiment) {
    auto data = compile_data(bundle, options, experiment);
    if (!data) return std::unexpected(data.error());
    if (experiment.empty()) return describe(*data);
    std::string out;
    for (const auto name : data::split_experiments(experiment))
        out += std::format("experimental feature minecraft:{} (data inspection only)\n", name);
    return out + describe(*data);
}

std::span<const std::string_view> point_of_interest_names(std::int32_t protocol) noexcept {
    if (protocol == 769) return points_769;
    return points_772;
}

} // namespace circuit::server
