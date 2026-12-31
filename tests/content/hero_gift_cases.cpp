// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "../../src/server/server_data.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/reward_loot.hpp>
#include <format>
#include <fstream>
#include <map>

// What villagers threw to a hero on the official servers (probe
// villages/hero_gifts, seed 0), item by item: the tables draw from sequences
// of the world, so the same gifts come in the same order here.
CIRCUIT_TEST("the gifts to a hero of the village are those of the official servers in order") {
    using namespace circuit;
    using namespace circuit::test;
    for (const auto* version : {"1.21.4", "1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(std::format("java-{}", version), contracts::portal_rules);
        const auto* jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = server::load_server_data(bundle, {jar, {}});
        require(data && data->game, data ? "official data" : data.error());
        std::ifstream recorded(std::format("{}/tests/fixtures/probes/villages/hero_gifts-{}.jsonl", CIRCUIT_SOURCE_DIR, version));
        require(recorded.good(), "the recording is there");
        std::map<std::string, RewardRandom> streams;
        std::string line;
        int gifts = 0;
        std::getline(recorded, line);
        while (std::getline(recorded, line)) {
            const auto row = auth::Json::parse(line);
            require(row.has_value(), line);
            const auto name = row->find("case")->as_string();
            const auto* list = row->find("value")->find("gifts");
            if (!list) continue;
            auto who = name.substr(0, name.find_first_of(", "));
            if (who == "child") who = "baby";
            if (!data->game->reward_tables.contains(std::format("minecraft:gameplay/hero_of_the_village/{}_gift", who))) who = "unemployed";
            const auto& table = *data->game->reward_tables.at(std::format("minecraft:gameplay/hero_of_the_village/{}_gift", who));
            auto& stream = streams[who];
            if (!stream.named) stream.named = RandomSequence::create(0, table.sequence_hash(), {});
            for (const auto& gift : list->items()) {
                const auto made = table.roll(*data->game, stream, {});
                require(made && made->size() == 1, name);
                const auto* item = gift.find("item");
                const auto seen = items::by_name(item->find("id")->as_string());
                require(seen && made->front().item == *seen && made->front().count == item->find("count")->as_number(),
                        std::format("{} {}: gift {} is another one", version, name, gifts));
                ++gifts;
            }
        }
        require(gifts > 50, "all recorded gifts were compared");
    }
}
