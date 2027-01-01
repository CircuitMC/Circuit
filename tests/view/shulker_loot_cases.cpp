// SPDX-License-Identifier: AGPL-3.0-only
#include "../sim/saved_fixture.hpp"
#include "../../src/server/server_data.hpp"

namespace circuit::test {
namespace {
// probes/loot/kept_data, "shulker box with a table" on both releases.
CIRCUIT_TEST("sealed shulkers roll for players and keep their table for TNT and setblock destroy") {
    constexpr BlockPos pos{7, 64, 7};
    const DeferredLoot loot{DeferredLoot::Table::named, 5, "minecraft:chests/igloo_chest"};
    std::vector<ItemStack> expected(23);
    expected[2] = expected[18] = {items::coal, 1};
    expected[6] = expected[10] = expected[22] = {items::gold_nugget, 1};
    expected[7] = {items::coal, 2};
    expected[9] = {items::wheat, 1};
    expected[15] = {items::golden_apple, 1};
    expected[17] = {items::rotten_flesh, 1};
    expected[20] = {items::wheat, 2};
    for (auto game : saved::games) {
        saved::Host h(game, DimensionId::overworld);
        const auto* jar = official_jar(h.bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = server::load_server_data(h.bundle, {jar, {}}).value();
        const auto& codec = *protocol::ComponentCodec::for_protocol(h.bundle.protocol);
        h.options.data = data.game;
        auto sealed = h.step({place(pos, blocks::shulker_box(Direction::up))});
        sealed.level(h.level).block_entities.at(0).second.loot = loot;
        const auto drop = [&](WorldDump before, std::vector<CommandBody> input) {
            h.open(before);
            const auto after = h.saved_step(std::move(input));
            const auto& all = after.overworld().entities;
            require(all.size() == 1 && all.front().kind == EntityKind::item, "only one drop");
            const auto& item = all.front().item().stack;
            require(item.item == items::shulker_box && item.count == 1 && item.components.added().size() == 1,
                    "one box with one component");
            return item.components;
        };
        for (std::uint8_t mode : {0, 1}) {
            const auto patch = drop(sealed, {PlayerPresence{saved::user, {6.5, 64, 7.5}}, PlayerMode{saved::user, mode},
                                             PlayerBreak{saved::user, pos, mode == 0, 36}});
            require(data.game->container_of(patch) == expected, "the player gets the recorded slots");
        }
        StoredPlacement command{pos, pos, 0, false, {}, {}};
        command.return_only = true;
        command.operation = FillBlocks{pos, pos, blocks::air().raw(), FillBlocks::Mode::destroy, true};
        const auto patch = drop(sealed, {command});
        const auto& field = patch.added().front();
        require(field.type == codec.type_id("container_loot"), "unopened box");
        const auto tag = codec.to_save(field.type, field.value, data.components).value();
        require(tag.find("loot_table") && tag.find("loot_table")->text() == loot.key &&
                tag.find("seed") && *tag.find("seed") == protocol::nbt::Tag::long_(loot.seed), "same table and seed");

        // structloot/boxes: the placed box has the table and seed again,
        // and no component. A barrel keeps the seal in the same way.
        auto ground = h.step({place(pos, blocks::stone()), PlayerPresence{saved::user, {5.5, 64, 7.5}}, PlayerMode{saved::user, 0},
                              SetPlayerSlot{saved::user, 36, {items::shulker_box, 1, 0, patch}},
                              SetPlayerSlot{saved::user, offhand_slot, {items::barrel, 1, 0, patch}}});
        std::erase_if(ground.level(h.level).entities, [](const Entity& e) { return e.kind == EntityKind::item; });
        for (const std::uint8_t slot : {hotbar_first, offhand_slot}) {
            h.open(ground);
            const auto placed = h.saved_step({PlayerUse{saved::user, slot, pos, Direction::up, Direction::east, Direction::east, false, true, 3, 3}});
            const auto* box = block_entity_at(placed, pos.relative(Direction::up));
            require(box && box->loot == loot && box->components.empty() && box->slots == std::vector<ItemStack>(27),
                    "the placed container is sealed again");
            require(placed.players.front().slots[slot].empty(), "the placed item is used");
        }

        auto& bomb = sealed.level(h.level).entities.emplace_back(EntityKind::primed_tnt);
        bomb.position = {7.5, 65, 7.5};
        bomb.on_ground = true;
        bomb.assign_spawn_id({sealed.next_entity_id++});
        bomb.uuid = {21, bomb.id.value};
        bomb.tnt().fuse = 1;
        require(drop(sealed, {}) == patch, "TNT leaves the same sealed box");
    }
}
} // namespace
} // namespace circuit::test
