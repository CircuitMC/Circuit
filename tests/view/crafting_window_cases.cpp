// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <fstream>
#include <sstream>

namespace circuit::test::avatar {
namespace {
std::string stack_text(const ItemStack& stack) {
    if (stack.empty()) return "-";
    const auto* item = items::info(stack.item);
    require(item && item->name.starts_with("minecraft:"), "a recorded item");
    return std::format("{}*{}", item->name.substr(10), stack.count);
}

void crafting_window(const char* version, const char* variable) {
    const char* jar = official_jar(variable);
    if (!jar) return;
    const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
    const auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
    Host h(version, portal_rules, nullptr, 0, true, data, false, 2, false, engine_under_test());
    h.join();
    h.tick();

    std::ifstream in(std::string(CIRCUIT_SOURCE_DIR) + "/tests/fixtures/crafting/own-window.tsv");
    require(in.good(), "open the own-window recording");
    int line = 0, clicks = 0, closes = 0, checks = 0;
    for (std::string text; std::getline(in, text);) {
        ++line;
        if (text.starts_with('#')) continue;
        const auto where = std::format("{} own-window.tsv:{}", version, line);
        std::istringstream row(text);
        std::string action, args, slots, cursor, label;
        require(bool(std::getline(row, action, '\t')), where);
        if (action == "away") {
            require(text == "away\t", where);
            h.move(8.5);
            h.tick();
            require(h.sessions.find(h.id)->position.x == 8.5, where);
            continue;
        }
        require(bool(std::getline(row, args, '\t')), where);
        if (action == "gamemode") {
            require(row.eof() && (args == "creative" || args == "survival"), where);
            h.command("gamemode " + args);
            h.tick();
            require(h.engine->player(player).value().avatar->game_mode == (args == "creative"), where);
            continue;
        }
        std::istringstream input(args);
        if (action == "creative") {
            int slot, count;
            std::string name;
            require(row.eof() && (input >> slot >> name >> count) && input.eof(), where);
            h.give(slot, items::by_name("minecraft:" + name).value(), count);
            h.tick();
            continue;
        }
        require(bool(std::getline(row, slots, '\t') && std::getline(row, cursor, '\t')), where);
        if (action == "click") {
            int slot, button, mode;
            require((input >> slot >> button >> mode) && input.eof() && std::getline(row, label, '\t') && !label.empty(), where);
            // A stale state requests a full correction, and still applies the click.
            h.input(h.play("container_click").varint(0).varint(0).i16(slot).i8(button).varint(mode).varint(0).u8(0).take());
            h.tick();
            ++clicks;
        } else if (action == "close" && args.empty()) {
            h.input(h.play("container_close").varint(0).take());
            h.tick();
            ++closes;
        } else {
            require(action == "check" && args.empty(), where);
            ++checks;
        }
        require(row.eof(), where);
        const auto inventory = h.engine->player(player).value();
        std::string actual;
        for (std::size_t i = 0; i < inventory.slots.size(); ++i)
            if (!inventory.slots[i].empty())
                actual += std::format("{}{}:{}", actual.empty() ? "" : " ", i, stack_text(inventory.slots[i]));
        if (actual.empty()) actual = "-";
        const auto carried = stack_text(inventory.cursor);
        require(actual == slots && carried == cursor,
                std::format("{} {}: slots [{}], carried {} (recorded [{}], {})", where, label, actual, carried, slots, cursor));
    }
    require(in.eof() && clicks == 44 && checks == 3 && closes == 1, "all 48 recorded windows");
}
} // namespace

CIRCUIT_TEST("own-window crafting matches all 48 recorded windows (1.21.4)") {
    crafting_window("java-1.21.4", "CIRCUIT_VANILLA_JAR_1_21_4");
}
CIRCUIT_TEST("own-window crafting matches all 48 recorded windows (1.21.8)") {
    crafting_window("java-1.21.8", "CIRCUIT_VANILLA_JAR_1_21_8");
}
} // namespace circuit::test::avatar
