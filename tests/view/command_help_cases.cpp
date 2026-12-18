// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/view/command_help.hpp"
#include "../../src/view/sessions.hpp"
#include "../support/check.hpp"
#include <circuit/storage/checkpoint.hpp>
#include <algorithm>

namespace circuit::test {
namespace {
CIRCUIT_TEST("the live operator menu retains root ordering and the two public command flags") {
    using namespace contracts;
    // Original packet bytes with only the declared subtrees retained.
    // Each version has two rulesets, each with and without difficulty.
    constexpr std::string_view hashes[2][4] = {
        {
            "4ee93311b8a5074faee7f20e22a57db931c668ac9abaec96fdf10f7c9b6b7b09",
            "d018c2d5d9da1848f2935bebc6dc1fd42af3c5d57dcbc0856a072531758592c9",
            "b19cdb8757e9f692d499197bff24d56a9d5e03d57f398f6e435386efa6fa1eee",
            "f3bc1e06bda4fb15dff024fc80b13762568cfc9eb7cdd5401e706b9b8f4b73b6"
        },
        {
            "f343b3673c792d875c723aa17f376f4883daf915f3e9da390c9ff2478cbe8d9f",
            "bbfae8e5c5decd22340d52f9d6438b3353475265b9279e7e93bbef2bfc3604fe",
            "e8f62f9b89046a74ffdb1e025f04cc1cb264330b0aafdb752cd2973e85a4520f",
            "f72ba8c2f50a6523e0d19442a763100dd35cafe3829bbf5c3543499693427930"
        }
    };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {identity_rules, player_rules, portal_rules}) {
            const auto& bundle = **BundleRegistry::select_for_replay(game, rules);
            for (auto difficulty : {std::optional<std::uint8_t>{}, std::optional<std::uint8_t>{1}}) {
                for (const bool players : {false, true}) {
                    const auto menu = view::operator_menu(bundle, difficulty, players);
                    if (!players || rules == identity_rules) {
                        const auto old = view::local_command_tree(bundle, difficulty, true, players, true,
                                                                  view::HudCommands::with_queries, players);
                        require(!menu.help && menu.packet == old, "no directory on legacy declarations");
                        continue;
                    }
                    const auto variant = (rules == portal_rules ? 2 : 0) + difficulty.has_value();
                    require(menu.help && storage::sha256_hex(menu.packet) == hashes[bundle.protocol == 772][variant],
                            "menu includes the greedy text parser and the independent uuids literal");
                    const auto lines = command_usage(*menu.help, "").value();
                    const auto has = [&](std::string_view root) {
                        return std::ranges::any_of(lines, [&](const auto& line) { return line.starts_with(root); });
                    };
                    require(has("/list [uuids]") && has("/help [<command>]") && has("/xp -> experience") &&
                            has("/tp -> teleport") && has("/difficulty ") == difficulty.has_value() &&
                            has("/scoreboard ") == (rules == portal_rules) && has("/bossbar ") == (rules == portal_rules) &&
                            !has("/execute") && !has("/summon"), "render only this projection");
                    require(command_usage(*menu.help, "difficulty").has_value() == difficulty.has_value() &&
                            command_usage(*menu.help, "scoreboard").has_value() == (rules == portal_rules),
                            "a narrower menu cannot query excluded roots");
                }
            }
        }
    }
}

CIRCUIT_TEST("help uses executable parents, argument labels and redirects without executing commands") {
    const auto& bundle = **contracts::BundleRegistry::select_for_replay("java-1.21.8", contracts::portal_rules);
    const auto help = view::operator_menu(bundle, 2, true).help;
    using Lines = std::vector<std::string>;
    require(command_usage(*help, "list").value() == Lines{"/list [uuids]"} &&
            command_usage(*help, "list uuids")->empty() && command_usage(*help, "tp")->empty(),
            "recognized leaves have no child usage");
    require(command_usage(*help, "weather").value() == Lines{"/weather clear [<duration>]", "/weather rain [<duration>]",
                                                              "/weather thunder [<duration>]"} &&
            command_usage(*help, "gamemode creative").value() == Lines{"/gamemode creative [<target>]"} &&
            command_usage(*help, "time").value() == Lines{"/time set (day|noon|night|midnight|<time>)", "/time add <time>",
                                                           "/time query (daytime|gametime|day)"}, "literal and mode paths");
    require(!command_usage(*help, "/list") && !command_usage(*help, "listx"), "no slash stripping or prefix matching");
}
} // namespace
} // namespace circuit::test
