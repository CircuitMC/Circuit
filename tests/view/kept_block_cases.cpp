// SPDX-License-Identifier: AGPL-3.0-only
#include "command_exchange.hpp"
#include "../../src/server/item_argument.hpp"
#include "../../src/view/data_command.hpp"
#include "../../src/view/trial_data.hpp"
#include <circuit/auth/json.hpp>
#include <set>

namespace circuit::test::exchange {
namespace {
// The loot probe records the data command before the player breaks a block.
// Only the hand scene is needed here. The other tools repeat the same setup.
CIRCUIT_TEST("data get block shows the recorded contents before the loot probe breaks the block") {
    std::string failures;
    for (const bool modern : {false, true}) {
        const std::map<std::string, std::string> states{
            {"bed, hand", "red_bed[part=head,facing=north]"},
            {"daylight detector, hand", "daylight_detector[inverted=true]"},
            {"enchanting table, hand", "enchanting_table"},
            {"chiseled bookshelf, hand", R"(chiseled_bookshelf[slot_1_occupied=true]{Items:[{Slot:1b,id:"minecraft:book",count:1}]})"},
            {"sign, hand", R"(oak_sign{front_text:{messages:['"a"','""','""','""']}})"},
            {"beacon, hand", modern ? "beacon{CustomName:Named}" : R"(beacon{CustomName:'"Named"'})"},
            {"lectern with a book, hand", R"(lectern[has_book=true]{Book:{id:"minecraft:book",count:1}})"},
            {"jukebox with a disc, hand", R"(jukebox[has_record=true]{RecordItem:{id:"minecraft:music_disc_cat",count:1}})"},
            {"pot, hand", "decorated_pot"},
            {"pot with sherds and bricks inside, hand", R"(decorated_pot{sherds:["minecraft:angler_pottery_sherd","minecraft:archer_pottery_sherd","minecraft:brick","minecraft:blade_pottery_sherd"],item:{id:"minecraft:brick",count:3}})"},
            {"vault, hand", "vault"}};
        const auto data = content(modern);
        if (!data) continue;
        const std::string version = modern ? "1.21.8" : "1.21.4";
        Server h(("java-" + version).c_str(), data);
        const auto* tables = protocol::ContentTables::for_protocol(h.bundle.protocol);
        std::ifstream file(CIRCUIT_SOURCE_DIR "/tests/fixtures/probes/loot/kept_data-" + version + ".jsonl");
        std::set<std::string> checked;
        for (std::string line; std::getline(file, line);) {
            const auto row = auth::Json::parse(line);
            require(row.has_value(), version + " kept_data");
            const auto* scene = row->string("case");
            if (!scene || !states.contains(*scene)) continue;
            const auto& before = row->find("value")->find("before")->items();
            require(before.size() == 1 && checked.insert(*scene).second, *scene);
            const auto tag = server::storage_literal(before.front().as_string(), modern);
            require(tag.has_value(), *scene);
            const server::DataAnswer answer{.subject = BlockPos{0, -60, 2}, .value = *tag, .path = {}, .field = {}, .scale = {}};
            const auto expected = view::data_get_reply(answer, *h.engine, *tables, {});
            require(expected.has_value(), *scene);
            h.command("setblock 0 -60 2 air");
            const std::string place = "setblock 0 -60 2 " + states.at(*scene);
            if (*scene == "vault, hand") {
                // Advancing the tick already starts the vault's clock.
                gameplay::BlockEntity vault;
                vault.kind = gameplay::BlockType::other;
                vault.trial = gameplay::trial_cell::empty(gameplay::trial_cell::Kind::vault);
                const auto root = view::saved_trial_data(vault, {0, -60, 2}, h.wire);
                require(root && snbt(*root) == snbt(*tag), "vault contents before its first tick");
                continue;
            }
            h.command(place);
            const auto replies = h.command("data get block 0 -60 2");
            std::string actual = replies.size() == 1 ? replies.front() : "expected one answer";
            auto wanted = snbt(*expected);
            settle_line(actual);
            settle_line(wanted);
            if (actual != wanted)
                failures += "\n" + version + " " + *scene + " expected " + wanted + ", got " + actual;
        }
        require(checked.size() == states.size(), version + " kept_data");
    }
    require(failures.empty(), "kept_data" + failures);
}

} // namespace
} // namespace circuit::test::exchange
