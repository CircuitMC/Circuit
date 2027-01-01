// SPDX-License-Identifier: AGPL-3.0-only
#include "../sim/saved_fixture.hpp"
#include "../../src/server/server_data.hpp"
#include <circuit/gameplay/effects.hpp>
#include <circuit/gameplay/recipes.hpp>

namespace circuit::test {
namespace {
using protocol::nbt::Tag;

// menus/workshops on 1.21.8: gold that provides iron makes an iron trim.
// The table refuses a stone with the component, since no recipe takes one.
CIRCUIT_TEST("a smithing table takes the trim material from the addition's own component") {
    saved::Host h("java-1.21.8", DimensionId::overworld);
    const auto* jar = official_jar("CIRCUIT_VANILLA_JAR_1_21_8");
    if (!jar) return;
    const auto data = server::load_server_data(h.bundle, {jar, {}}).value();
    const auto& codec = *protocol::ComponentCodec::for_protocol(h.bundle.protocol);
    h.options.data = data.game;
    const auto item = [](std::string_view name) { return items::by_name(name).value(); };
    const auto type = codec.type_id("provides_trim_material").value();
    const auto patch = [&](std::optional<std::string> material) {
        std::vector<contracts::ComponentPatch::Added> added;
        std::vector<std::uint16_t> removed;
        if (material) added.push_back({type, codec.from_save(type, Tag::string(*material), data.components).value()});
        else removed.push_back(type);
        return contracts::ComponentPatch::make(h.bundle.protocol, std::move(added), std::move(removed), {});
    };
    const BlockPos table{7, 64, 7};
    const auto block = registry::find_block(h.bundle.schema.content_release, "smithing_table").value();
    const auto ground = h.step({place(table, BlockState::registered(registry::block(block).default_state)),
                                PlayerPresence{saved::user, {6.5, 64, 7.5}}, PlayerMode{saved::user, 0}});
    const auto made = [&](const ItemStack& addition) {
        h.open(ground);
        h.step({SetPlayerSlot{saved::user, 36, {item("minecraft:coast_armor_trim_smithing_template"), 1}},
                SetPlayerSlot{saved::user, 37, {item("minecraft:iron_chestplate"), 1}}, SetPlayerSlot{saved::user, 38, addition}});
        std::vector<CommandBody> clicks;
        for (const std::int16_t slot : {31, 32, 33})
            clicks.push_back(ContainerClick{saved::user, std::optional(table), slot, 0, 1, false, {6.5, 64, 7.5}, {}});
        return h.step(std::move(clicks)).players.front().smith;
    };
    const auto trimmed = [&](std::string_view material) {
        return data.game->trimmed({}, material, "minecraft:coast").value();
    };
    const auto gold = item("minecraft:gold_ingot");
    require(made({gold, 1})[3].components == trimmed("minecraft:gold"), "the item's default material");
    require(made({gold, 1, 0, patch("minecraft:iron")})[3].components == trimmed("minecraft:iron"), "its own material");
    require(made({gold, 1, 0, patch({})})[3].empty(), "no material");
    const auto stone = made({items::stone, 1, 0, patch("minecraft:gold")});
    require(stone[2].empty() && stone[3].empty(), "no recipe takes the stone");
}

// menus/handwork: the recipe of each flower gives the stew its effect.
CIRCUIT_TEST("a crafted suspicious stew carries the effect of its flower") {
    struct Stew {
        std::string_view flower, effect;
        int duration;
    };
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::find(version);
        const auto* jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = server::load_server_data(bundle, {jar, {}}).value();
        require(data.recipes.not_crafted.empty(), "every recipe of the game is crafted");
        const auto& codec = *protocol::ComponentCodec::for_protocol(bundle.protocol);
        const auto item = [](std::string_view name) { return items::by_name("minecraft:" + std::string(name)).value(); };
        for (const auto& [flower, effect, duration] : {Stew{"dandelion", "minecraft:saturation", 7}, Stew{"poppy", "minecraft:night_vision", 100}}) {
            const std::vector<ItemStack> grid{{item("bowl"), 1}, {item("red_mushroom"), 1}, {item("brown_mushroom"), 1}, {item(flower), 1}};
            const auto stew = gameplay::crafted(*data.game, {2, 2, grid});
            const auto bytes = protocol::Writer{}.varint(1).varint(gameplay::effects::id(effect).value()).varint(duration).take();
            const auto expected = contracts::ComponentPatch::make(
                bundle.protocol, {{codec.type_id("suspicious_stew_effects").value(), {bytes.begin(), bytes.end()}}}, {}, {});
            require(stew.item == item("suspicious_stew") && stew.count == 1 && stew.components == expected,
                    std::format("{} {}", version, flower));
        }
    }
}
} // namespace
} // namespace circuit::test
