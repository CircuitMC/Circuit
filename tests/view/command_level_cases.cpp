// SPDX-License-Identifier: AGPL-3.0-only
// The declared commands of each permission level against the trees official
// servers send (tests/fixtures/commands/tree-*.txt).
#include "../../src/view/command_node.hpp"
#include "../support/check.hpp"
#include <circuit/contracts/version.hpp>
#include <algorithm>
#include <format>
#include <fstream>
#include <set>
#include <sstream>

namespace {
using namespace circuit;
using circuit::test::require;
using Nodes = std::vector<view::menu_detail::Node>;

// Name, flags, parser, its properties, the suggestion source, the name of a
// redirect's target and then the children in order.
std::string describe(const Nodes& nodes, std::int32_t at) {
    const auto& node = nodes.at(at);
    std::string line = node.name + "|" + std::to_string(node.flags) + "|";
    if (node.recorded) line += std::to_string(node.recorded->id);
    line += "|";
    if (node.recorded)
        for (const auto byte : node.recorded->properties) line += std::format("{:02x}", std::to_integer<int>(byte));
    line += "|";
    if (node.recorded && (node.flags & 0x10)) line += "minecraft:" + std::string(node.recorded->suggestions);
    line += "|" + (node.redirect < 0 ? std::string("-") : nodes.at(node.redirect).name) + "(";
    for (std::size_t i = 0; i < node.children.size(); ++i) line += (i ? "," : "") + describe(nodes, node.children[i]);
    return line + ")";
}

std::string digest(std::string_view text) {
    std::uint64_t h = 0xcbf29ce484222325;
    for (const unsigned char c : text) h = (h ^ c) * 0x100000001b3;
    return std::format("{:016x}", h);
}

CIRCUIT_TEST("pack commands and the item and place branches match the recorded declarations") {
    for (const std::string version : {"1.21.4", "1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::find("java-" + version);
        std::ifstream file(std::string(CIRCUIT_SOURCE_DIR) + "/tests/fixtures/commands/tree-" + version + ".txt");
        std::size_t checked{};
        for (std::string line; std::getline(file, line);) {
            std::istringstream in(line);
            int level{};
            std::string name, hash;
            if (!(in >> level >> name >> hash) ||
                (name != "reload" && name != "datapack" && name != "item" && name != "place")) continue;
            // Only the level-four tree of 1.21.8 includes datapack create.
            if (name == "datapack" && version == "1.21.8" && level == 4) continue;
            const auto nodes = view::recorded_tree(bundle, {.packs = true, .permission = static_cast<std::uint8_t>(level)});
            const auto& roots = nodes.front().children;
            const auto root = std::ranges::find_if(roots, [&](auto i) { return nodes[i].name == name; });
            require(root != roots.end() && digest(describe(nodes, *root)) == hash,
                    std::format("{} level {}: {}", version, level, name));
            ++checked;
        }
        require(checked == (version == "1.21.8" ? 11u : 12u), "all complete branches");
    }
}

CIRCUIT_TEST("loot has the recorded arguments at level two in both operator menus") {
    for (const std::string version : {"1.21.4", "1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_replay("java-" + version, contracts::portal_rules);
        std::ifstream file(std::string(CIRCUIT_SOURCE_DIR) + "/tests/fixtures/commands/tree-" + version + ".txt");
        std::string hash;
        for (std::string line; std::getline(file, line);)
            if (line.starts_with("2 loot ")) hash = line.substr(7);
        require(!hash.empty(), "recorded loot declaration");
        for (const bool full : {false, true}) for (const bool enabled : {false, true}) {
            for (std::uint8_t level = 0; level <= 4; ++level) {
                const auto menu = view::operator_menu(bundle, 2, true, full, {.loot = enabled, .operations = full, .permission = level});
                const auto& nodes = menu.help->nodes;
                const auto& roots = nodes.front().children;
                const auto loot = std::ranges::find_if(roots, [&](auto id) { return nodes[id].name == "loot"; });
                require((loot != roots.end()) == (enabled && level >= 2), "loot permission and data");
                if (loot != roots.end()) require(digest(describe(nodes, *loot)) == hash, "complete loot subtree");
            }
        }
    }
}

CIRCUIT_TEST("every permission level sees the official command declarations") {
    // No missing loot paths, including replace, mine, kill and fish.
    const std::set<std::string, std::less<>> absent{"test"}, partial{};
    for (const auto* version : {"1.21.4", "1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::find(std::string("java-") + version);
        std::ifstream file(std::string(CIRCUIT_SOURCE_DIR) + "/tests/fixtures/commands/tree-" + version + ".txt");
        require(bool(file), "missing fixture");
        std::map<int, std::vector<std::pair<std::string, std::string>>> levels;
        for (std::string line; std::getline(file, line);) {
            if (line.empty() || line[0] == '#') continue;
            std::istringstream in(line);
            int level{};
            std::string name, hash;
            in >> level >> name >> hash;
            if (!absent.contains(name)) levels[level].emplace_back(name, hash);
        }
        require(levels.size() == 4, "levels");
        levels[0] = levels[1];
        for (const auto& [level, expected] : levels) {
            const auto nodes = view::recorded_tree(bundle, {.recipes = true, .loot = true, .packs = true, .permission = static_cast<std::uint8_t>(level)});
            const auto& roots = nodes.front().children;
            std::string got, want;
            for (const auto root : roots) got += nodes.at(root).name + " ";
            for (const auto& [name, hash] : expected) want += name + " ";
            require(got == want, std::format("{} level {}:\n{}\n{}", version, level, want, got));
            for (std::size_t i = 0; i < roots.size(); ++i)
                require(partial.contains(expected[i].first) || digest(describe(nodes, roots[i])) == expected[i].second,
                        std::format("{} level {}: {}", version, level, expected[i].first));
        }
    }
}
} // namespace
