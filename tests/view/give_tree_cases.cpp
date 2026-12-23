// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/command_help.hpp"
#include <circuit/storage/checkpoint.hpp>

namespace circuit::test::avatar {
namespace {
CIRCUIT_TEST("give is declared only in an authorized v15 menu with the observed quantity and player arguments") {
    constexpr std::string_view hashes[2][2] = {
        {"57ffb8aaf85dae6753a5926f389f25f480432cc9934f77e7120f9fc5e90dccc6",
         "7612759a0f594ae0adc06e01bc3a922fa50e9d24f3e9059779677675726ae292"},
        {"db3540b76d858a8a3e7ca74fe32009f69e3ded83e7e97e80198548ef120aa55b",
         "6dd1388346a67eac304992b741ada2113dea601c993f97dd2fb4f2c785e4ee0a"}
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
