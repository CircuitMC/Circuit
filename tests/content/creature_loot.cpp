// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/server_data.hpp"
#include "../../src/gameplay/zombie_loot.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/reward_loot.hpp>
#include <fstream>
#include <map>

namespace circuit::test {
namespace {
using namespace gameplay;

gameplay::detail::CreatureDrops species_drops(const GameData& game, const Entity& body, RandomSequence start,
                                               bool credited, int level) {
    using namespace gameplay::detail;
    if (body.undead_family()) {
        contracts::ItemStack tipped;
        if (body.kind == EntityKind::stray) tipped = game.stray_drop;
        if (body.kind == EntityKind::bogged) tipped = game.bogged_drop;
        return zombie_drops(body, start, credited, tipped, level);
    }
    if (body.kind == EntityKind::creeper) return creeper_drops(body, start, credited, false, level);
    if (body.spider_family()) return spider_drops(body, start, credited, level);
    return ground_drops(body, start, credited, level);
}

// The death probe resets each table with the salt alone. A zero-item
// kill can still advance the stream, so compare the following draw too.
void recorded_hostile_drops(const GameData& game, std::string_view version) {
    using enum EntityKind;
    std::ifstream file(std::format("{}/tests/fixtures/probes/loot/creature_deaths-{}.jsonl", CIRCUIT_SOURCE_DIR, version));
    std::string line;
    require(bool(std::getline(file, line)), "creature death recording");
    std::map<std::string, auth::Json> rows;
    while (std::getline(file, line)) {
        auto row = auth::Json::parse(line);
        require(row && row->string("case") && row->find("value"), line);
        rows.emplace(*row->string("case"), *row->find("value"));
    }
    const auto check = [&](EntityKind kind, std::string_view how) {
        const auto name = std::format("{} {}", entity_kind_name(kind).substr(10), how);
        require(rows.contains(name) && rows.at(name).items().size() == 8, name);
        Entity body(kind);
        body.seeded = true;
        body.own_random = LevelRandom(47).state();
        if (how.starts_with("{Size:1}")) body.mob().slime.size = 2;
        if (how.starts_with("{IsBaby:1b}")) body.zombie().baby = true;
        if (how == "burning") {
            auto& a = body.undead_family() ? body.undead().activity : body.hostile_mob().activity;
            a.arrow_fire = 200;
        }
        const bool credited = how != "without a player";
        const int level = how.ends_with("with looting") ? 3 : 0;
        int salt = 0;
        for (const auto& seen : rows.at(name).items()) {
            const auto where = std::format("{} {} salt {}", version, name, salt);
            const auto start = RandomSequence::create(0, {}, {salt++, false, false});
            auto drops = species_drops(game, body, start, credited, level);
            require(seen.find("stacks") && seen.find("next"), where);
            const auto& stacks = seen.find("stacks")->items();
            require(drops.count == stacks.size(), where);
            for (unsigned i = 0; i < drops.count; ++i) {
                const auto& stack = drops.stacks[i];
                require(stacks[i].string("id") && items::by_name(*stacks[i].string("id")) == stack.item &&
                        stacks[i].find("count") && stacks[i].find("count")->as_number() == stack.count, where);
                if (const auto* patch = stacks[i].find("components")) {
                    const auto* contents = patch->find("minecraft:potion_contents");
                    require(contents && contents->string("potion") &&
                            game.potion_of(stack.components) == *contents->string("potion"), where);
                } else require(stack.components.empty(), where);
            }
            require(1 + drops.sequence.next_int(1'000'000'000) == seen.find("next")->as_number(), where);
        }
    };
    for (auto kind : {zombie, husk, drowned, zombie_villager, zombified_piglin, skeleton, stray, bogged, wither_skeleton,
                      spider, cave_spider, creeper, enderman, slime, magma_cube, silverfish, witch, guardian, elder_guardian,
                      phantom, blaze, piglin, piglin_brute, hoglin, zoglin, warden, vex, evoker})
        for (auto how : {"by hand", "with looting", "without a player"}) check(kind, how);
    for (auto kind : {slime, magma_cube}) check(kind, "{Size:1} with looting");
    for (auto kind : {hoglin, zombie}) check(kind, "burning");
    check(zombie, "{IsBaby:1b} with looting");
}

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
        const auto death = species_drops(game, body, start, credited, level);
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
        recorded_hostile_drops(game, std::string_view(version).substr(5));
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
