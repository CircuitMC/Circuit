// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/server_data.hpp"
#include "../../src/gameplay/zombie_loot.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/reward_loot.hpp>

namespace circuit::test {
namespace {
using namespace gameplay;

// Replay the salts from tests/sim/animal_record_cases.cpp through the
// official pool definitions as well as the corresponding death rules.
void kills(const GameData& game, EntityKind kind, int level, bool credited) {
    const auto type = entity_kind_name(kind);
    const auto id = "minecraft:entities/" + std::string(type.substr(10));
    const auto& table = *game.reward_tables.at(id);
    Entity body(kind);
    body.seeded = true;
    body.own_random = LevelRandom(47).state();
    RewardContext ctx;
    ctx.subject.type = type;
    ctx.killed_by_player = credited;
    ctx.looting = level;
    ctx.damage = credited ? "minecraft:player_attack" : "minecraft:generic";
    if (credited) ctx.attacker.type = ctx.direct.type = "minecraft:player";
    for (int salt = 0; salt < 128; ++salt) {
        const auto start = RandomSequence::create(0, {}, {salt, false, false});
        const auto death = [&] {
            using namespace gameplay::detail;
            if (body.undead_family()) return zombie_drops(body, start, credited, {}, level);
            if (kind == EntityKind::creeper) return creeper_drops(body, start, credited, false, level);
            if (kind == EntityKind::spider) return spider_drops(body, start, credited, level);
            return ground_drops(body, start, credited, level);
        }();
        RewardRandom draws;
        draws.named = start;
        const auto stacks = table.roll(game, draws, ctx);
        require(stacks && stacks->size() == death.count &&
                std::equal(stacks->begin(), stacks->end(), death.stacks.begin()) && draws.named == death.sequence,
                std::format("{} salt {} credit {} Looting {}", id, salt, credited, level));
    }
}

CIRCUIT_TEST("official creature loot agrees with the named death, barter and shearing sequences") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(version, contracts::portal_rules);
        const auto* jar = official_jar(b.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = server::load_server_data(b, {jar, {}}).value();
        const auto& game = *data.game;
        for (const auto kind : {EntityKind::witch, EntityKind::zombie, EntityKind::spider, EntityKind::creeper,
                                EntityKind::wither_skeleton, EntityKind::drowned, EntityKind::breeze, EntityKind::blaze}) {
            kills(game, kind, 0, false);
            kills(game, kind, 0, true);
            kills(game, kind, 3, true);
        }
        kills(game, EntityKind::skeleton, 255, true);
        // tests/rules/entity_record_cases.cpp, same cursor on either side of the new entry.
        RewardRandom draws;
        draws.named = RandomSequence{0, 4608};
        const auto barter = game.reward_tables.at("minecraft:gameplay/piglin_bartering")->roll(game, draws, {});
        require(barter && barter->size() == 1 &&
                barter->front().item == (b.protocol == 769 ? items::string : items::dried_ghast), "release-specific barter");
        // tests/sim/skeleton_shearing_cases.cpp and tests/sim/cow_turn_cases.cpp.
        draws.named = RandomSequence::create(0, {}, {114, false, false});
        RewardContext ctx;
        ctx.subject.type = "minecraft:bogged";
        const auto mushrooms = game.reward_tables.at("minecraft:shearing/bogged")->roll(game, draws, ctx);
        require(mushrooms && *mushrooms == std::vector<contracts::ItemStack>{{items::red_mushroom, 1}, {items::brown_mushroom, 1}} &&
                draws.named->next_int(1000000) == 941680, "both bogged rolls");
        const auto& sheep = *game.reward_tables.at("minecraft:shearing/sheep");
        draws.named = RandomSequence::create(0, sheep.sequence_hash(), {});
        ctx.subject.type = "minecraft:sheep";
        ctx.subject.color = "white";
        for (int units : {2, 1, 3, 2, 2, 2, 1, 1, 1, 3, 2, 3}) {
            const auto wool = sheep.roll(game, draws, ctx);
            require(wool.has_value(), "sheep shearing table");
            int n = 0;
            for (const auto& item : *wool) {
                require(item.item == items::white_wool, "fleece color");
                n += item.count;
            }
            require(n == units, "sheep shearing yield");
        }
        require(draws.named == RandomSequence{0xf2b07e37190ee10aULL, 0x84d50b30746b8063ULL}, "cursor after twelve cuts");
    }
}
} // namespace
} // namespace circuit::test
