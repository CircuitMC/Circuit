// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/command_help.hpp"
#include <circuit/storage/checkpoint.hpp>

namespace circuit::test::avatar {
namespace {
CIRCUIT_TEST("give is declared only in an authorized v15 menu with the observed quantity and player arguments") {
    constexpr std::string_view hashes[2][2] = {
        {"da96fdc1470494ed45b0b9d3a6d2f7a0ca4cd6e9fd6d27ed1a788e5e9f240992",
         "89568ebcffc153514db04b766b8517a1e5a610d02ddb63b89f2b37e50482eb09"},
        {"34624f33d3724502a50cd69be051560e9b271acb39991bc514c38d9f94f658e6",
         "93ba09aa188ed449c5d046a12b9cfeb7118ee87f888efc1f499065064b6b7764"}
    };
    constexpr view::ExtraCommands current{.effects = true, .spawnpoint = true, .recipes = true, .spectate = true,
                                          .attributes = true, .items = true, .clear = true, .default_mode = true, .give = true};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto& legacy = **BundleRegistry::select_for_replay(version, player_rules);
        require(!view::operator_menu(bundle, 2, false, true, current).help, "no directory for a disabled menu");
        for (auto hidden : {view::operator_menu(legacy, 2, true, true, current),
                            view::operator_menu(bundle, 2, true, true, {.items = true})})
            require(hidden.help && !give_command_enabled(*hidden.help) && !command_usage(*hidden.help, "give"), "hidden branch");
        for (std::optional<std::uint8_t> level : {std::optional<std::uint8_t>{}, std::optional<std::uint8_t>{2}}) {
            const auto menu = view::operator_menu(bundle, level, true, true, current);
            require(menu.help && give_command_enabled(*menu.help) && clear_command_enabled(*menu.help) &&
                    command_usage(*menu.help, "give bob bow") && command_usage(*menu.help, "clear"),
                    "declaration and help agree");
            require(storage::sha256_hex(menu.packet) == hashes[bundle.protocol == 772][level.has_value()],
                    "observed operator tree projection");
        }
    }
}
} // namespace
} // namespace circuit::test::avatar
