// SPDX-License-Identifier: AGPL-3.0-only
#include "bonus_loot.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <cmath>
#include <initializer_list>

namespace circuit::server {
namespace {
using auth::Json;
using Pool = gameplay::GameData::BonusPool;
constexpr std::string_view name = "minecraft:chests/spawn_bonus_chest";

bool only(const Json& obj, std::initializer_list<std::string_view> fields) {
    return obj.kind() == Json::Kind::object && std::ranges::all_of(obj.members(), [&](const auto& pair) {
        return std::ranges::find(fields, pair.first) != fields.end();
    });
}

bool matches(const Json& node, std::string_view key, std::string_view expected) {
    const auto* value = node.string(key);
    return value && *value == expected;
}

bool number(const Json* node, std::int32_t& out, int low, int high) {
    if (!node || node->kind() != Json::Kind::number) return false;
    const auto n = node->as_number();
    if (!(n >= low && n <= high) || std::trunc(n) != n) return false;
    out = static_cast<std::int32_t>(n);
    return true;
}

bool item(const Json& node, const protocol::ContentTables& tables, Pool::Entry& result) {
    if (!only(node, {"type", "name", "weight", "functions"}) || !matches(node, "type", "minecraft:item"))
        return false;
    const auto* key = node.string("name");
    const auto id = key && tables.item_id(*key) ? gameplay::items::by_name(*key) : std::nullopt;
    if (!id || !*id) return false;
    result.item = *id;
    if (const auto* w = node.find("weight"); w && !number(w, result.weight, 1, 65535)) return false;
    const auto* functions = node.find("functions");
    if (!functions) return true;
    if (functions->kind() != Json::Kind::array || functions->items().size() != 1) return false;
    const auto& fn = functions->items().front();
    if (!only(fn, {"add", "count", "function"}) || !matches(fn, "function", "minecraft:set_count")) return false;
    if (const auto* add = fn.find("add"); add && (add->kind() != Json::Kind::boolean || add->as_bool())) return false;
    const auto* count = fn.find("count");
    const auto limit = gameplay::items::max_stack(*id);
    if (count && count->kind() == Json::Kind::number) {
        if (!number(count, result.min_count, 1, limit)) return false;
        result.max_count = result.min_count;
        return true;
    }
    return count && only(*count, {"type", "min", "max"}) && matches(*count, "type", "minecraft:uniform") &&
           number(count->find("min"), result.min_count, 1, limit) &&
           number(count->find("max"), result.max_count, result.min_count, limit);
}
} // namespace

std::vector<Pool> bonus_loot(const data::DataPacks& packs, const protocol::ContentTables& tables) {
    const auto* files = packs.resources("loot_table");
    if (!files) return {};
    const auto found = files->find(std::string(name));
    if (found == files->end() || found->second.size() > 128 * 1024) return {};
    const auto root = Json::parse(found->second);
    if (!root || !only(*root, {"type", "pools", "random_sequence"}) || !matches(*root, "type", "minecraft:chest") ||
        (root->find("random_sequence") && !matches(*root, "random_sequence", name))) return {};
    const auto* pools = root->find("pools");
    if (!pools || pools->kind() != Json::Kind::array || pools->items().size() > 27) return {};
    std::vector<Pool> result;
    int remaining = 27;
    for (const auto& node : pools->items()) {
        auto& pool = result.emplace_back();
        if (!only(node, {"rolls", "entries", "bonus_rolls"}) ||
            !number(node.find("rolls"), pool.rolls, 1, remaining)) return {};
        remaining -= pool.rolls;
        std::int32_t bonus{};
        if (const auto* extra = node.find("bonus_rolls"); extra && !number(extra, bonus, 0, 0)) return {};
        const auto* entries = node.find("entries");
        if (!entries || entries->kind() != Json::Kind::array || entries->items().empty() ||
            entries->items().size() > 256) return {};
        for (const auto& entry : entries->items())
            if (!item(entry, tables, pool.entries.emplace_back())) return {};
    }
    return result;
}

} // namespace circuit::server
