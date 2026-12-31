// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/server_data.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/reward_loot.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <fstream>
#include <map>
#include <set>

namespace {
using namespace circuit;
using namespace gameplay;
using test::require;
using Features = std::set<std::string>;

// Count a feature once per resource, even if it occurs on every entry.
// Nested references have their own rows. Inline tables belong to the caller.
void features(const auth::Json& value, Features& out, bool entry = false) {
    for (const auto& child : value.items()) features(child, out, entry);
    for (const auto& [key, v] : value.members()) {
        const auto& name = v.as_string();
        if (key == "function" || key == "condition" || key == "formula") out.insert(key + " " + name);
        if (key == "type") {
            if (entry) out.insert("entry " + name);
            else if (name == "minecraft:uniform" || name == "minecraft:binomial" || name == "minecraft:constant" ||
                     name == "minecraft:enchantment_level" || name == "minecraft:score" || name == "minecraft:storage")
                out.insert("number " + name);
        }
        if (key == "weight") out.insert("weighted");
        features(v, out, key == "entries" || key == "children");
    }
}

struct Result {
    std::string status, reason;
};

Result block_status(const server::ServerData& data, std::string_view release, const std::string& name) {
    const auto id = registry::find_block(release, "minecraft:" + name);
    if (!id) return {"refused", "no block in this release"};
    const auto& game = *data.game;
    const auto it = game.block_loot.find(*id);
    if (it == game.block_loot.end()) {
        if (const auto why = data.loot.refusals_by_block.find(*id); why != data.loot.refusals_by_block.end()) {
            if (name.ends_with("_banner") || name == "decorated_pot" || name == "beehive" || name == "bee_nest")
                return {"partial", "special break rule, compiler rejected " + why->second};
            return {"refused", why->second};
        }
        require(modeled_block(*id), "unaccounted block " + name);
        return {"partial", "modeled block uses its own drop rule"};
    }
    const auto& table = it->second;
    loot::BreakContext ctx;
    ctx.data = &game;
    ctx.properties = registry::properties(registry::block(*id).default_state);
    ctx.location = [](const loot::Condition&) { return false; };
    ctx.by_entity = true;
    auto stream = RandomSequence::create(57, table.sequence_hash, {});
    LevelRandom level(57);
    if (!table.sequence.empty()) ctx.random = &stream;
    else ctx.level_random = &level;
    for (auto tool : {contracts::ItemStack{}, contracts::ItemStack{items::shears, 1}}) {
        ctx.tool = tool;
        for (float radius : {0.f, 4.f}) {
            ctx.explosion_radius = radius;
            if (!loot::drops(table, ctx)) return {"partial", "unresolved block roll"};
        }
    }
    if (name.ends_with("_banner")) return {"partial", "table used, named pattern transfer needs a recording"};
    if (name == "enchanting_table" || name == "player_head")
        return {"partial", "plain table used, block entity component transfer needs a recording"};
    return {"complete", table.program ? "block reward program" : "block table"};
}

Result reward_status(const GameData& game, const std::string& name, const Features& used) {
    const auto it = game.reward_tables.find(name);
    if (it == game.reward_tables.end()) return {"refused", "reward compiler rejected the definition or a reference"};
    const auto& table = *it->second;
    const bool mob = name.starts_with("minecraft:entities/");
    const bool fishing = name.starts_with("minecraft:gameplay/fishing");
    const bool shear = name.starts_with("minecraft:shearing/");
    const auto path = name.substr(name.find('/') + 1);
    const auto subject = "minecraft:" + path.substr(0, path.find('/'));
    RewardContext ctx;
    ctx.position = contracts::BlockPos{};
    ctx.biome = "minecraft:plains";
    ctx.day_time = 0;
    ctx.raining = ctx.thundering = false;
    if (mob || shear) ctx.subject = {.type = subject, .color = "white", .size = 1};
    if (fishing) ctx.subject.type = "minecraft:fishing_bobber";
    for (int seed = 0; seed < 16; ++seed) {
        RewardRandom random{LevelRandom(seed)};
        if (seed % 2 && !table.sequence().empty()) random.named = RandomSequence::create(seed, table.sequence_hash(), {});
        ctx.subject.open_water = seed & 2;
        ctx.subject.burning = seed & 4;
        ctx.killed_by_player = mob && (seed & 8);
        ctx.looting = ctx.killed_by_player ? seed % 4 : 0;
        ctx.attacker.type = ctx.killed_by_player ? "minecraft:player" : "";
        ctx.direct = ctx.attacker;
        ctx.damage = ctx.killed_by_player ? "minecraft:player_attack" : "minecraft:generic";
        if (!table.roll(game, random, ctx)) return {"partial", "unresolved reward roll at seed " + std::to_string(seed)};
    }
    if (used.contains("function minecraft:exploration_map"))
        return {"partial", "treasure map requires a world search supplied by the caller"};
    if (fishing) {
        if (game.fishing.pools.empty()) return {"partial", "reward roll only, fishing compiler refused the graph"};
        return {"complete", "reward and fishing tables"};
    }
    if (mob) {
        // The sheep's color tables run inside the same roll as the parent.
        for (unsigned i = 1; i < entity_kind_count; ++i) {
            const auto kind = static_cast<EntityKind>(i);
            if (entity_kind_name(kind) != subject || kind == EntityKind::armor_stand) continue;
            const Entity body(kind);
            if (animal_species(kind) || body.undead_family() || body.fish_family() || body.has_ground_body())
                return {"complete", "creature death table"};
        }
        return {"partial", "death outside the creature table path"};
    }
    if (shear && (subject == "minecraft:sheep" || subject == "minecraft:bogged" ||
                  subject == "minecraft:snow_golem" || subject == "minecraft:mooshroom"))
        return {"complete", "shearing table"};
    if (shear) return {"partial", "shearing event not verified here"};
    if (name == "minecraft:gameplay/piglin_bartering" || name == "minecraft:gameplay/sniffer_digging" ||
        name == "minecraft:gameplay/chicken_lay") return {"complete", "creature reward table"};
    if (name.starts_with("minecraft:gameplay/") || name.starts_with("minecraft:spawners/"))
        return {"partial", "reward table available, event not verified here"};
    return {"complete", "reward table"};
}

CIRCUIT_TEST("official loot inventory covers every resource in both releases") {
    std::ofstream report;
    if (const auto* path = std::getenv("CIRCUIT_LOOT_REPORT"); path && *path) {
        report.open(path);
        require(report.good(), "open CIRCUIT_LOOT_REPORT");
        report << "release\ttable\tstatus\treason\tfeatures\n";
    }
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(version, contracts::portal_rules);
        const auto* jar = test::official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = server::load_server_data(bundle, {jar, {}});
        require(data && data->packs && data->game, data ? "official loot data" : data.error());
        const auto* files = data->packs->resources("loot_table");
        require(files && !files->empty(), "official loot resources");
        const auto release = bundle.schema.content_release;
        std::map<std::string, int> counts, reasons, frequency;
        for (const auto& [id, text] : *files) {
            const auto json = auth::Json::parse(text);
            require(json.has_value(), id);
            Features used;
            features(*json, used);
            constexpr std::string_view blocks = "minecraft:blocks/";
            const auto result = id.starts_with(blocks) ? block_status(*data, release, id.substr(blocks.size()))
                                                       : reward_status(*data->game, id, used);
            ++counts[result.status];
            if (result.status != "complete") ++reasons[result.reason];
            for (const auto& feature : used) ++frequency[feature];
            if (!report.is_open()) continue;
            report << release << '\t' << id << '\t' << result.status << '\t' << result.reason << '\t';
            for (auto it = used.begin(); it != used.end(); ++it) {
                if (it != used.begin()) report << ", ";
                report << *it;
            }
            report << '\n';
        }
        require(counts["complete"] > 0 && frequency["entry minecraft:item"] > 0 &&
                frequency["condition minecraft:killed_by_player"] > 0 && frequency["weighted"] > 0, "inventory coverage");
        if (report.is_open()) {
            std::cout << std::format("{} loot tables for {} ({} complete, {} partial, {} refused)\n",
                files->size(), release, counts["complete"], counts["partial"], counts["refused"]);
            const auto ranked = [](const auto& totals) {
                std::vector<std::pair<int, std::string>> rows;
                for (const auto& [name, n] : totals) rows.emplace_back(n, name);
                std::ranges::sort(rows, std::greater{});
                for (const auto& [n, name] : rows) std::cout << std::format("  {:4}  {}\n", n, name);
            };
            ranked(reasons);
            ranked(frequency);
            report.flush();
            require(report.good(), "write CIRCUIT_LOOT_REPORT");
        }
    }
}
} // namespace
