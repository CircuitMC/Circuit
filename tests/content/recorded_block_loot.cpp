// SPDX-License-Identifier: AGPL-3.0-only
// What every block table yields from set states of its sequence, as recorded by loot/block_tables.
#include "../support/check.hpp"
#include "../../src/server/item_argument.hpp"
#include "../../src/server/server_data.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/loot.hpp>
#include <fstream>
#include <ranges>
#include <set>

namespace circuit::test {
namespace {
using namespace gameplay;
using auth::Json;

std::vector<std::string> blocks_differing(std::string_view release, std::size_t& checked) {
    const auto& bundle = **contracts::BundleRegistry::select_for_replay(std::format("java-{}", release), contracts::portal_rules);
    const bool modern = bundle.protocol == 772;
    const auto data = server::load_server_data(bundle, {official_jar(modern ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4"), {}}).value();
    const auto& game = *data.game;
    const auto tool = [&](std::string_view label) -> ItemStack {
        if (label == "hand") return {};
        if (label == "shears") return {items::shears, 1};
        if (label == "sword") return {items::by_name("minecraft:iron_sword").value(), 1};
        std::string item = "diamond_pickaxe", enchantment = "silk_touch";
        int level = 1;
        if (label != "silk touch") {
            const auto space = label.rfind(' ');
            item = "diamond_" + std::string(label.substr(0, space));
            enchantment = "fortune";
            level = label.back() - '0';
        }
        if (!level) return {items::by_name("minecraft:" + item).value(), 1};
        const auto text = modern ? std::format("{}[enchantments={{{}:{}}}]", item, enchantment, level)
                                 : std::format(R"({}[enchantments={{levels:{{"minecraft:{}":{}}}}}])", item, enchantment, level);
        return server::item_argument(text, *protocol::ContentTables::for_protocol(bundle.protocol),
                                     *protocol::ComponentCodec::for_protocol(bundle.schema.component_schema), data.components).value().stack;
    };
    std::ifstream file(std::format("{}/tests/fixtures/probes/loot/block_tables-{}.jsonl", CIRCUIT_SOURCE_DIR, release));
    std::string line;
    require(bool(std::getline(file, line)), "block table recording");
    std::vector<std::string> wrong;
    while (std::getline(file, line)) {
        const auto row = Json::parse(line).value();
        const auto& name = *row.string("case");
        // These do not stand on the floor of the scene. The command failed and
        // the chest still held the stacks of the draw before it.
        if (name == "soul_fire" || name == "twisting_vines_plant" || name == "weeping_vines_plant") continue;
        const auto block = registry::find_block(bundle.schema.content_release, "minecraft:" + name);
        require(block.has_value(), name);
        const auto table = game.block_loot.find(*block);
        if (table == game.block_loot.end()) {
            // Without a table the command failed, and the chest kept the draw
            // before it. Hives and pots drop by rules of their own (kept_data).
            const bool own = name == "beehive" || name == "bee_nest" || name == "decorated_pot";
            require(own || !data.loot.refusals_by_block.contains(*block), name + " lost its table");
            continue;
        }
        std::set<std::string> differing;
        for (const auto& [label, draws] : row.find("value")->members()) {
            // "<tool>", "<property>=<value>" by hand, or both.
            auto properties = registry::properties(registry::block(*block).default_state);
            std::string_view held = label;
            if (const auto equals = held.find('='); equals != held.npos) {
                const auto comma = held.find(", ");
                const auto value = held.substr(equals + 1, comma == held.npos ? comma : comma - equals - 1);
                std::ranges::find(properties, held.substr(0, equals), &std::pair<std::string, std::string>::first)->second = value;
                held = comma == held.npos ? "hand" : held.substr(comma + 2);
            }
            const auto stack = tool(held);
            for (std::size_t salt = 0; salt < draws.items().size(); ++salt) {
                const auto& seen = draws.items()[salt].items();
                auto stream = RandomSequence::create(0, {}, {static_cast<std::int32_t>(salt), false, false});
                const auto start = stream;
                LevelRandom level(1);
                loot::BreakContext context{properties, stack, [&](auto id) { return game.enchantment_level(stack, id); }};
                if (table != game.block_loot.end() && !table->second.sequence.empty()) context.random = &stream;
                else context.level_random = &level;
                context.data = &game;
                std::vector<std::string> made;
                if (table != game.block_loot.end()) {
                    const auto got = loot::drops(table->second, context);
                    if (!got) made.push_back("no answer");
                    else for (const auto& s : *got)
                        if (!s.empty()) made.push_back(std::format("{} {}", items::info(s.item)->name.substr(10), s.count));
                }
                std::vector<std::string> want;
                for (const auto& one : seen[0].items()) want.push_back(one.as_string());
                const bool moved = !(stream == start);
                const bool same = seen[1].kind() == Json::Kind::string
                                      ? !moved
                                      : moved && 1 + stream.next_int(1'000'000'000) == seen[1].as_number();
                ++checked;
                if (made != want || !same) differing.insert(label);
            }
        }
        if (!differing.empty()) {
            auto text = name + (table == game.block_loot.end() ? " (no table):" : ":");
            for (const auto& label : differing) text += " " + label + ";";
            wrong.push_back(std::move(text));
        }
    }
    return wrong;
}

CIRCUIT_TEST("every block table yields the recorded stacks and moves its sequence as recorded") {
    for (const std::string_view release : {"1.21.4", "1.21.8"}) {
        if (!official_jar(release == "1.21.8" ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4")) continue;
        std::size_t checked{};
        const auto wrong = blocks_differing(release, checked);
        std::string text;
        for (const auto& w : wrong) text += "\n  " + w;
        require(wrong.empty(), std::format("{}: {} draws, {} blocks differ:{}", release, checked, wrong.size(), text));
    }
}
} // namespace
} // namespace circuit::test
