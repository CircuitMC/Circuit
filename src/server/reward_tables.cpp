// SPDX-License-Identifier: AGPL-3.0-only
#include "reward_program.hpp"
#include <circuit/auth.hpp>

namespace circuit::server {
namespace rewards {

std::uint16_t Compiler::item(std::string_view name) const {
    const auto id = gameplay::items::by_name(name);
    require(id && *id && tables.item_id(name));
    return *id;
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
        require(children.kind() == Json::Kind::array);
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
        e.nested = v.kind() == Json::Kind::string ? named(key(v), depth + 1) : table(v, depth + 1);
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
    require(pools->kind() == Json::Kind::array);
    for (const auto& v : pools->items()) {
        consume(depth + 1);
        fields(v, {"rolls", "bonus_rolls", "conditions", "entries", "functions"});
        auto& pool = result->pools.emplace_back();
        pool.tests = conditions(v, depth + 1);
        pool.rolls = number(field(v, "rolls"), depth + 1);
        if (const auto* b = v.find("bonus_rolls")) pool.bonus = number(*b, depth + 1);
        pool.methods = modifiers(v, depth + 1);
        const auto& entries = field(v, "entries");
        require(entries.kind() == Json::Kind::array);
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
} // namespace rewards

void compile_reward_tables(gameplay::GameData& game, const data::DataPacks& packs,
                           const protocol::ContentTables& tables, const protocol::ComponentCodec& codec,
                           const protocol::ComponentContext& context) {
    game.reward_tables.clear();
    static const std::remove_cvref_t<decltype(*packs.resources(""))> empty;
    const auto* found = packs.resources("loot_table");
    const auto& resources = found ? *found : empty;
    rewards::Compiler compiler{packs, tables, codec, context, game};
    for (const auto& [name, text] : resources) {
        // Blocks have their own tool and explosion context. Direct references
        // from other tables still have to resolve before publication.
        if (name.starts_with("minecraft:blocks/")) continue;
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
}

} // namespace circuit::server
