// SPDX-License-Identifier: AGPL-3.0-only
#include "reward_program.hpp"
#include <circuit/auth.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <format>
#include <iostream>

namespace circuit::server {
namespace rewards {

std::uint16_t Compiler::item(std::string_view name) const {
    const auto id = gameplay::items::by_name(name);
    if (!tables.item_id(name)) invalid("unknown item " + std::string(name));
    require(id && *id);
    return *id;
}

bool format_field(std::string_view name) {
    static constexpr std::string_view known[]{
        "absolute", "active", "add", "added", "advancements", "ambient", "amount", "amplifier", "append",
        "attribute", "author", "base", "biomes", "block", "blocks", "blocks_set_on_fire", "body", "bonus_rolls",
        "can_see_sky", "chance", "chances", "chest", "children", "color", "colors", "component", "components",
        "condition", "conditions", "contains", "count", "damage", "decoration", "denominator", "destination",
        "dimension", "direct_entity", "distance", "durability", "duration", "effects", "enchanted_chance",
        "enchantment", "enchantments", "entity", "entity_struck", "entries", "equipment", "exclude", "expand",
        "expected", "explosions", "fade_colors", "fall_distance", "fallback", "feet", "filtered", "flags",
        "flight_duration", "floats", "fluid", "fluids", "formula", "function", "functions", "gamemode", "generation",
        "has_raid", "has_trail", "has_twinkle", "head", "horizontal", "horizontal_speed", "id", "in_open_water",
        "include", "input", "is_baby", "is_captain", "is_direct", "is_flying", "is_on_fire", "is_on_ground",
        "is_sneaking", "is_sprinting", "is_swimming", "item", "item_filter", "items", "legs", "level", "levels",
        "light", "limit", "location", "looking_at", "lore", "mainhand", "material", "max", "min", "mode", "modifier",
        "modifiers", "movement", "movement_affected_by", "n", "name", "nbt", "numerator", "offhand", "offset",
        "offsetX", "offsetY", "offsetZ", "only_compatible", "op", "operation", "ops", "options", "p", "pages",
        "parameters", "passenger", "path", "pattern", "patterns", "per_level_above_first", "period", "periodic_tick",
        "pools", "position", "predicate", "predicates", "properties", "quality", "raining", "random_sequence",
        "range", "raw", "recipes", "replace", "resolved", "rolls", "saddle", "scale", "score", "scores",
        "search_radius", "seed", "shape", "sheared", "size", "skip_existing_chunks", "slot", "slots", "smokey",
        "song", "source", "source_entity", "speed", "state", "stats", "stepping_on", "storage", "strings",
        "structures", "tag", "tags", "target", "targeted_entity", "team", "term", "terms", "test", "thundering",
        "title", "toggles", "trail", "twinkle", "type", "type_specific", "unenchanted_chance", "value", "values",
        "variant", "vehicle", "vertical_speed", "visible", "weight", "x", "y", "z", "zoom"};
    return std::ranges::binary_search(known, name);
}

std::vector<std::string> Compiler::ids(std::string_view registry, const Json& spec) const {
    std::vector<std::string> result;
    if (spec.kind() == Json::Kind::array) {
        for (const auto& entry : spec.items()) result.push_back(key(entry));
    } else if (spec.kind() == Json::Kind::string && spec.as_string().starts_with('#')) {
        const auto* members = packs.ordered_tag(registry, key(std::string_view(spec.as_string()).substr(1)));
        require(members != nullptr);
        result = *members;
    } else result.push_back(key(spec));
    require(result.size() <= 4096);
    return result;
}

Entry Compiler::entry(const Json& node, int depth) {
    consume(depth);
    const auto kind = type(node);
    Entry e;
    e.tests = conditions(node, depth + 1);
    if (kind == "sequence" || kind == "group" || kind == "alternatives") {
        fields(node, {"type", "conditions", "children"});
        e.kind = kind == "group" ? Entry::Kind::group :
                 kind == "sequence" ? Entry::Kind::sequence : Entry::Kind::alternatives;
        const auto& children = field(node, "children");
        if (children.kind() != Json::Kind::array) invalid("children is not a list");
        for (const auto& child : children.items()) e.children.push_back(entry(child, depth + 1));
        return e;
    }
    if (const auto* p = node.find("weight")) e.weight = integer(*p, 1, 1'000'000);
    if (const auto* p = node.find("quality")) e.quality = integer(*p, -1'000'000, 1'000'000);
    e.methods = modifiers(node, depth + 1);
    if (kind == "empty") {
        fields(node, {"type", "conditions", "weight", "quality", "functions"});
    } else if (kind == "item") {
        fields(node, {"type", "conditions", "weight", "quality", "functions", "name"});
        e.kind = Entry::Kind::item;
        e.items.push_back(item(key(field(node, "name"))));
    } else if (kind == "tag") {
        fields(node, {"type", "conditions", "weight", "quality", "functions", "name", "expand"});
        const auto* members = packs.ordered_tag("item", key(field(node, "name")));
        require(members && members->size() <= 4096);
        if (flag(node, "expand")) {
            require(e.methods.size() * members->size() <= 32768);
            e.kind = Entry::Kind::group;
            // Each member gets a separate ticket in the weighted draw.
            for (const auto& name : *members) {
                consume(depth + 1);
                auto& child = e.children.emplace_back();
                child.kind = Entry::Kind::item;
                child.weight = e.weight;
                child.quality = e.quality;
                child.items.push_back(item(name));
                child.methods = e.methods;
            }
            e.methods.clear();
        } else {
            e.kind = Entry::Kind::tag;
            for (const auto& name : *members) e.items.push_back(item(name));
        }
    } else if (kind == "loot_table") {
        fields(node, {"type", "conditions", "weight", "quality", "functions", "value"});
        const auto& v = field(node, "value");
        e.kind = Entry::Kind::table;
        if (v.kind() != Json::Kind::string) e.nested = table(v, depth + 1);
        else {
            const auto id = key(v);
            if (checking_file.empty()) e.nested = named(id, depth + 1);
            // A valid block reference must be resolved at binding. Removing
            // its owner here could silently select a standing table instead.
            else if (!checking_file.starts_with("minecraft:blocks/")) {
                if (id == checking_file) invalid("recursive loot table reference");
                const auto* files = packs.resources("loot_table");
                if ((!files || !files->contains(id)) && !packs.external_files("loot_table").contains(id))
                    invalid("missing loot table " + id);
            }
        }
    } else if (kind == "dynamic") {
        // What a block holds. Nothing else gives these stacks.
        fields(node, {"type", "conditions", "weight", "quality", "functions", "name"});
        (void)key(field(node, "name"));
        e.tests.emplace_back([](Draw& d) {
            require(!d.context.block || !d.context.block->entity);
            return true;
        });
    } else throw Unavailable{};
    return e;
}

std::shared_ptr<const Table> Compiler::table(const Json& node, int depth) {
    consume(depth);
    fields(node, {"type", "pools", "functions", "random_sequence"});
    auto result = std::make_shared<Table>();
    if (node.find("type")) (void)type(node);
    if (const auto* stream = node.find("random_sequence")) {
        result->stream = key(*stream);
        const auto digest = auth::md5(result->stream);
        for (std::size_t i = 0; i < digest.size(); ++i)
            result->hash[i / 8] = (result->hash[i / 8] << 8) | digest[i];
    }
    result->methods = modifiers(node, depth + 1);
    const auto* pools = node.find("pools");
    if (!pools) return result;
    if (pools->kind() != Json::Kind::array) invalid("pools is not a list");
    for (const auto& v : pools->items()) {
        consume(depth + 1);
        fields(v, {"rolls", "bonus_rolls", "conditions", "entries", "functions"});
        auto& pool = result->pools.emplace_back();
        pool.tests = conditions(v, depth + 1);
        pool.rolls = number(field(v, "rolls"), depth + 1);
        if (const auto* b = v.find("bonus_rolls")) pool.bonus = number(*b, depth + 1);
        pool.methods = modifiers(v, depth + 1);
        const auto& entries = field(v, "entries");
        if (entries.kind() != Json::Kind::array) invalid("entries is not a list");
        for (const auto& v2 : entries.items()) pool.entries.push_back(entry(v2, depth + 1));
    }
    return result;
}

std::shared_ptr<const Table> Compiler::named(const std::string& name, int depth) {
    consume(depth);
    if (auto it = cache.find(name); it != cache.end()) {
        require(it->second != nullptr);
        return it->second;
    }
    // Install the unavailable sentinel first. References into a definition
    // currently on the stack cannot acquire it, even through an inline table.
    const auto it = cache.emplace(name, nullptr).first;
    const auto* resources = packs.resources("loot_table");
    require(resources != nullptr);
    const auto resource = resources->find(name);
    require(resource != resources->end() && resource->second.size() <= 1u << 20);
    const auto json = Json::parse(resource->second);
    require(json.has_value());
    return it->second = table(*json, depth + 1);
}

// Inspect the winning definitions before any consumer binds a reference.
// In particular, a malformed predicate must behave like an absent one even
// when the table referring to it sorts first.
std::expected<void, std::string> check_files(data::DataPacks& packs, const GameData& game,
    const protocol::ContentTables& tables, const protocol::ComponentCodec& codec,
    const protocol::ComponentContext& context, std::string_view release) {
    Compiler compiler{packs, tables, codec, context, game};
    for (const std::string kind : {"predicate", "item_modifier", "loot_table"}) {
        const auto* files = packs.resources(kind);
        for (const auto& [id, file] : packs.external_files(kind)) {
            const auto node = Json::parse(files->at(id));
            if (!node) {
                packs.skip_resource(kind, id, node.error());
                continue;
            }
            compiler.remaining = 32768;
            compiler.checking_file = kind == "loot_table" ? id : kind;
            std::string feature;
            try {
                if (kind == "loot_table") {
                    if (!node->members().empty() && !node->find("type") && !node->find("pools") &&
                        !node->find("functions") && !node->find("random_sequence")) invalid("no loot table fields");
                    (void)compiler.table(*node, 0);
                } else if (kind == "item_modifier") {
                    (void)compiler.modifier(*node, 0);
                } else if (node->kind() == Json::Kind::array) {
                    for (const auto& test : node->items()) (void)compiler.condition(test, 0);
                } else (void)compiler.condition(*node, 0);
                continue;
            } catch (const Invalid& error) {
                packs.skip_resource(kind, id, error.reason);
                continue;
            } catch (const Unsupported& error) {
                feature = error.feature;
            } catch (const Unavailable&) {
                // The original reload checks also cover unresolved programs.
            } catch (const std::logic_error&) {
                // Keep the compiler's refusal for values outside its bounds.
            }
            // A block table may use a condition only its own compiler understands.
            if (kind == "loot_table" && id.starts_with("minecraft:blocks/")) {
                const auto block = gameplay::registry::find_block(release, "minecraft:" + id.substr(17));
                if (block && game.block_loot.contains(*block)) continue;
            }
            if (!feature.empty()) {
                std::ranges::replace_if(feature, [](unsigned char c) { return c < 32 || c == 127; }, '?');
                return std::unexpected(std::format("Circuit does not support {} in {}.", feature, file));
            }
            std::cerr << std::format("Circuit cannot compile {} {}.\n", kind, file);
        }
    }
    return {};
}
} // namespace rewards

std::shared_ptr<const gameplay::RewardTable> compile_loot_table(
    const auth::Json& node, const gameplay::GameData& game, const data::DataPacks& packs,
    const protocol::ContentTables& tables, const protocol::ComponentCodec& codec, const protocol::ComponentContext& context) {
    rewards::Compiler compiler{packs, tables, codec, context, game};
    compiler.remaining = 32768;
    try {
        return compiler.table(node, 0);
    } catch (const rewards::Unavailable&) {
        return {};
    } catch (const std::logic_error&) {
        return {};
    }
}

void compile_reward_tables(gameplay::GameData& game, const data::DataPacks& packs,
                           const protocol::ContentTables& tables, const protocol::ComponentCodec& codec,
                           const protocol::ComponentContext& context) {
    game.reward_tables.clear();
    static const std::remove_cvref_t<decltype(*packs.resources(""))> empty;
    const auto* found = packs.resources("loot_table");
    const auto& resources = found ? *found : empty;
    rewards::Compiler compiler{packs, tables, codec, context, game};
    for (const auto& [name, text] : resources) {
        // Block resources can be named by a command or nested in a table.
        // The block compiler also uses these programs for component copies.
        compiler.remaining = 32768;
        try {
            auto table = compiler.named(name, 0);
            game.reward_tables.emplace(name, std::move(table));
        } catch (const rewards::Unavailable&) {
            // Never change the probabilities by dropping just one entry.
        } catch (const std::logic_error&) {
            // A value of the pack that no component or number can hold.
        }
    }
    for (auto& name : packs.replaced_mob_tables()) game.replaced_mob_tables.insert(std::move(name));
    game.item_modifiers.clear();
    if (const auto* modifiers = packs.resources("item_modifier"))
        for (const auto& [name, text] : *modifiers) {
            const auto node = auth::Json::parse(text);
            if (!node) continue;
            if (auto program = compile_item_modifier(*node, game, packs, tables, codec, context))
                game.item_modifiers.emplace(name, std::move(program));
        }
    game.predicates.clear();
    if (const auto* predicates = packs.resources("predicate"))
        for (const auto& [name, text] : *predicates) {
            const auto node = auth::Json::parse(text);
            if (!node) continue;
            if (auto program = compile_predicate(*node, game, packs, tables, codec, context))
                game.predicates.emplace(name, std::move(*program));
        }
}

} // namespace circuit::server
