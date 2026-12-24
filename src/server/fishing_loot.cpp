// SPDX-License-Identifier: AGPL-3.0-only
#include "fishing_loot.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <cmath>
#include <initializer_list>

namespace circuit::server {
namespace {
using auth::Json;
using gameplay::GameData;

bool only(const Json& node, std::initializer_list<std::string_view> keys) {
    return node.kind() == Json::Kind::object && std::ranges::all_of(node.members(), [&](const auto& pair) {
        return std::ranges::find(keys, pair.first) != keys.end();
    });
}

bool matches(const Json& node, std::string_view key, std::string_view value) {
    const auto* s = node.string(key);
    return s && *s == value;
}

bool number(const Json* j, double& value, double lo, double hi) {
    if (!j || j->kind() != Json::Kind::number) return false;
    value = j->as_number();
    return value >= lo && value <= hi;
}

bool integer(const Json* j, std::int32_t& value, int lo, int hi) {
    double d{};
    if (!number(j, d, lo, hi) || std::trunc(d) != d) return false;
    value = static_cast<std::int32_t>(d);
    return true;
}

bool entry(const Json& j, GameData::FishingEntry& result) {
    if (const auto* w = j.find("weight"); w && !integer(w, result.weight, 0, 65535)) return false;
    if (const auto* q = j.find("quality"); q && !integer(q, result.quality, -255, 255)) return false;
    const auto* conditions = j.find("conditions");
    if (!conditions) return true;
    if (conditions->kind() != Json::Kind::array) return false;
    for (const auto& c : conditions->items()) {
        const auto* p = c.find("predicate");
        if (!p) return false;
        if (matches(c, "condition", "minecraft:entity_properties")) {
            if (!only(c, {"condition", "predicate", "entity"}) || !matches(c, "entity", "this") ||
                !only(*p, {"type_specific"})) return false;
            const auto* spec = p->find("type_specific");
            if (!spec || !only(*spec, {"type", "in_open_water"}) ||
                !matches(*spec, "type", "minecraft:fishing_hook")) return false;
            const auto* wet = spec->find("in_open_water");
            if (!wet || wet->kind() != Json::Kind::boolean || !wet->as_bool()) return false;
            result.open_water = true;
        } else if (matches(c, "condition", "minecraft:location_check")) {
            if (!only(c, {"condition", "predicate"}) || !only(*p, {"biomes"}) || !result.biomes.empty())
                return false;
            const auto* biomes = p->find("biomes");
            if (!biomes || biomes->items().empty()) return false;
            for (const auto& biome : biomes->items()) {
                const auto& name = biome.as_string();
                if (!name.starts_with("minecraft:")) return false;
                result.biomes.push_back(name);
            }
        } else return false;
    }
    return true;
}

const Json* single_roll(const Json& table, std::string_view name) {
    if (!only(table, {"type", "pools", "random_sequence"}) ||
        !matches(table, "type", "minecraft:fishing") ||
        (table.find("random_sequence") && !matches(table, "random_sequence", name))) return nullptr;
    const auto* pools = table.find("pools");
    if (!pools || pools->items().size() != 1) return nullptr;
    const auto& pool = pools->items().front();
    double d{};
    if (!only(pool, {"bonus_rolls", "rolls", "entries"}) || !number(pool.find("rolls"), d, 1, 1) ||
        (pool.find("bonus_rolls") && !number(pool.find("bonus_rolls"), d, 0, 0))) return nullptr;
    const auto* entries = pool.find("entries");
    return entries && !entries->items().empty() && entries->items().size() <= 256 ? entries : nullptr;
}

bool item(const Json& j, const protocol::ContentTables& tables, const GameData& data, GameData::FishingItem& made) {
    if (!only(j, {"type", "name", "weight", "quality", "functions", "conditions"}) ||
        !matches(j, "type", "minecraft:item") || !entry(j, made)) return false;
    const auto* name = j.string("name");
    const auto id = name && tables.item_id(*name) ? gameplay::items::by_name(*name) : std::nullopt;
    if (!id || !*id) return false;
    made.stack = {*id, 1};
    const auto* functions = j.find("functions");
    if (!functions) return true;
    if (functions->kind() != Json::Kind::array) return false;
    for (const auto& fn : functions->items()) {
        const auto* add = fn.find("add");
        if (add && (add->kind() != Json::Kind::boolean || add->as_bool())) return false;
        if (matches(fn, "function", "minecraft:set_damage")) {
            const auto* fraction = fn.find("damage");
            double lo{}, hi{};
            if (made.damage_fraction || made.enchant_levels || !gameplay::items::max_damage(made.stack) ||
                !only(fn, {"function", "add", "damage"}) || !fraction ||
                !only(*fraction, {"type", "min", "max"}) || !matches(*fraction, "type", "minecraft:uniform") ||
                !number(fraction->find("min"), lo, 0, 1) || !number(fraction->find("max"), hi, lo, 1)) return false;
            made.damage_fraction.emplace(static_cast<float>(lo), static_cast<float>(hi));
        } else if (matches(fn, "function", "minecraft:enchant_with_levels")) {
            if (made.enchant_levels || !only(fn, {"function", "levels", "options"}) ||
                !matches(fn, "options", "#minecraft:on_random_loot") || !data.with_enchantments ||
                !integer(fn.find("levels"), made.enchant_levels, 1, 255) ||
                (*id != gameplay::items::book && *id != gameplay::items::bow && *id != gameplay::items::fishing_rod))
                return false;
        } else if (matches(fn, "function", "minecraft:set_count")) {
            std::int32_t count{};
            if (!only(fn, {"function", "add", "count"}) ||
                !integer(fn.find("count"), count, 1, gameplay::items::max_stack(*id))) return false;
            made.stack.count = static_cast<std::uint8_t>(count);
        } else if (matches(fn, "function", "minecraft:set_potion")) {
            if (*id != gameplay::items::potion || !only(fn, {"function", "id"}) || !data.with_potion ||
                !matches(fn, "id", "minecraft:water")) return false;
            auto water = data.with_potion({}, "minecraft:water");
            if (!water) return false;
            made.stack.components = std::move(*water);
        } else return false;
    }
    return true;
}
} // namespace

std::vector<GameData::FishingPool> fishing_loot(const data::DataPacks& packs,
        const protocol::ContentTables& tables, const GameData& data) {
    const auto* resources = packs.resources("loot_table");
    if (!resources) return {};
    const auto load = [&](const std::string& key) -> std::optional<Json> {
        const auto it = resources->find(key);
        if (it == resources->end()) return {};
        auto parsed = Json::parse(it->second);
        if (!parsed) return {};
        return std::move(*parsed);
    };
    const std::string root = "minecraft:gameplay/fishing";
    const auto table = load(root);
    const auto* pools = table ? single_roll(*table, root) : nullptr;
    if (!pools) return {};
    std::vector<GameData::FishingPool> out;
    std::size_t budget = 4096;
    for (const auto& j : pools->items()) {
        auto& group = out.emplace_back();
        if (!only(j, {"type", "value", "weight", "quality", "conditions"}) ||
            !matches(j, "type", "minecraft:loot_table") || !entry(j, group)) return {};
        const auto* name = j.string("value");
        if (!name) return {};
        const auto child = load(*name);
        const auto* items = child ? single_roll(*child, *name) : nullptr;
        if (!items || items->items().size() > budget) return {};
        budget -= items->items().size();
        for (const auto& candidate : items->items())
            if (!item(candidate, tables, data, group.items.emplace_back())) return {};
    }
    return out;
}

} // namespace circuit::server
