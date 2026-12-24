// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/data_command.hpp"
#include <circuit/gameplay/experience.hpp>
#include <circuit/gameplay/rng.hpp>

namespace circuit::test::avatar {

CIRCUIT_TEST("v15 keeps zero as a real enchanting seed and earlier replay rules retain the initial draw") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& current = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto& previous = **BundleRegistry::select_for_replay(version, player_rules);
        PlayerInventory p;
        p.player = {4, 2};
        p.avatar.emplace();
        const auto& tables = *protocol::ContentTables::for_protocol(current.protocol);
        const server::Wire wire(current.protocol);
        require(gameplay::experience::enchantment_seed(p, previous) == 405050550,
                "an earlier zero seed uses the player key");
        for (std::int32_t value : {0, INT32_MIN, 2031008442, -604423688, INT32_MAX, 0}) {
            p.xp_seed = value;
            const auto source = view::player_data_source(p, 0, true, "XpSeed", tables, wire);
            require(source && source->find("XpSeed") && *source->find("XpSeed") == protocol::nbt::Tag::int_(value) &&
                    !view::player_data_source(p, 0, false, "XpSeed", tables, wire),
                    "only a settled avatar supplies the complete signed int");
            require(gameplay::experience::enchantment_seed(p, current) == value &&
                    gameplay::experience::enchantment_seed(p, previous) == (value ? value : 405050550),
                    "a later draw of zero remains zero in v15");
        }
    }
}

CIRCUIT_TEST("both v15 enchanting menus use the first observed pickaxe offers and update property three after payment") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        Host h(version, portal_rules, nullptr, 0, true, data);
        h.join();
        h.tick();
        const BlockPos at{1, 0, 2};
        h.tick({place({1, -1, 2}, blocks::stone()), place(at, registry_block("enchanting_table")),
                SetPlayerSlot{player, 37, {items::diamond_pickaxe, 1}}, SetPlayerSlot{player, 38, {items::lapis_lazuli, 20}},
                ChangeExperience{player, 30, true, true}});
        h.input(h.play("use_item_on").varint(0).position({at.x, at.y, at.z}).varint(1).f32(.5f).f32(1).f32(.5f)
                    .boolean(false).boolean(false).varint(1).take());
        h.tick();
        const int packet = h.packet("container_set_data");
        const auto initial = h.selected({packet});
        require(std::ranges::count(initial, h.wire.container_data(1, 3, 0)) == 1, "new player seed property");
        const auto shift = [&](int slot) {
            h.input(h.play("container_click").varint(1).varint(0).i16(slot).i8(0).varint(1).varint(0).u8(0).take());
            h.tick();
        };
        shift(30);
        const auto first = h.engine->player(player).value();
        require(!first.xp_seed && first.enchant_costs == std::array{2, 2, 6} &&
                first.enchant_clues == std::array{8, 8, 39} && first.enchant_clue_levels == std::array{1, 1, 1},
                "initial diamond pickaxe with no bookshelves");
        h.input(h.play("container_button_click").varint(1).varint(0).take());
        h.tick();
        const auto unpaid = h.engine->player(player).value();
        require(!unpaid.xp_seed && unpaid.enchant == first.enchant && unpaid.xp_level == 30,
                "a refused selection leaves the seed and item alone");
        shift(31);
        require(!h.engine->player(player)->xp_seed, "adding lapis does not draw a seed");
        const auto expected = static_cast<std::int32_t>(static_cast<std::uint32_t>(
            gameplay::Rng::derive({0, h.engine->time(), player.hi, player.lo}).next()));
        h.input(h.play("container_button_click").varint(1).varint(0).take());
        h.tick();
        const auto result = h.engine->player(player).value();
        require(result.xp_seed == expected && result.enchant[1].count == 19 && result.xp_level == 29 &&
                !result.enchant[0].components.empty(), "first purchase uses the full previous seed then advances it");
        const auto update = h.wire.container_data(1, 3, static_cast<std::int16_t>(expected));
        require(std::ranges::count(h.selected({packet}), update) == 1, "the menu projects the low signed short once");
    }
}

} // namespace circuit::test::avatar
