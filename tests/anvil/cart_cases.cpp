// SPDX-License-Identifier: AGPL-3.0-only
#include "column_fixture.hpp"
#include "nested_fixture.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/reward_loot.hpp>
#include <circuit/server/anvil.hpp>

namespace {
using namespace circuit::test;
namespace anvil = circuit::server::anvil;

struct CartReward final : RewardTable {
    const std::string& sequence() const noexcept override { static const std::string name; return name; }
    SequenceIdHash sequence_hash() const noexcept override { return {}; }
    std::optional<std::vector<ItemStack>> roll(const GameData&, RewardRandom&, const RewardContext&) const override {
        return std::vector<ItemStack>{{items::rail, 6}, {items::torch, 2}};
    }
};

CIRCUIT_TEST("unopened minecarts, chest boats and hoppers preserve the table without installing an empty inventory") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const nested_fixture::Items content(game);
        const auto& bundle = content.bundle;
        constexpr circuit::entity::Uuid space{8, 33};
        GameData tables;
        tables.reward_tables["lab:freight"] = std::make_shared<CartReward>();
        WorldDump state;
        state.entity_namespace = space;
        state.next_entity_id = 1;
        state.time = 46;
        auto& level = state.level(DimensionId::overworld);
        level.chunks.push_back({.pos = {0, 0}});
        for (int n = 0; n != 3; ++n) {
            auto& e = level.entities.emplace_back(n == 2 ? EntityKind::boat : EntityKind::minecart);
            e.assign_spawn_id({state.next_entity_id++});
            e.uuid = {9, 100 + e.id.value};
            e.last_tick = state.time;
            e.position = {2.5 + 2.5 * e.id.value, 1.0625, 2.5};
            CartData load;
            load.type = n == 0 ? CartType::hopper : CartType::chest;
            load.slots.resize(CartData::capacity(load.type));
            load.loot = {DeferredLoot::Table::named, n ? 0 : -3571, "lab:freight"};
            e.vehicle_load() = CartRecord(std::move(load));
        }
        column_fixture::Directory dir;
        const auto path = dir.root / "sealed";
        const auto output = anvil::export_world(state, bundle, path, {.expected_entity_namespace = space});
        require(output && output->entities == 3, output ? "three vehicles" : output.error());
        const auto absent = anvil::import_world(path, bundle, {.entity_namespace = space});
        require(!absent || !absent->report.unsupported.empty(), "report an unavailable loot table");
        const auto loaded = anvil::import_world(path, bundle, {.entity_namespace = space, .loot_data = &tables});
        require(loaded && loaded->report.unsupported.empty(), loaded ? "all vehicles recognized" : loaded.error());
        const auto& restored = loaded->state.overworld().entities;
        for (const auto& before : level.entities) {
            const auto it = std::ranges::find(restored, before.uuid, &Entity::uuid);
            require(it != restored.end() && it->kind == before.kind && it->vehicle_load() == before.vehicle_load(),
                    "sealed inventory after cold restore");
        }
    }
}

CIRCUIT_TEST("Anvil cart contents, disabled hoppers and spawner settings survive a cold load without hit effects") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const nested_fixture::Items content(game);
        const auto& bundle = content.bundle;
        constexpr circuit::entity::Uuid space{8, 33};
        WorldDump state;
        state.entity_namespace = space;
        state.next_entity_id = 1;
        state.time = 46;
        auto& level = state.level(DimensionId::overworld);
        level.chunks.push_back({.pos = {0, 0}});
        for (auto type : {CartType::passenger, CartType::hopper, CartType::chest, CartType::spawner,
                          CartType::furnace, CartType::tnt, CartType::command}) {
            auto& cart = level.entities.emplace_back(EntityKind::minecart);
            cart.assign_spawn_id({state.next_entity_id++});
            cart.uuid = {9, 100 + cart.id.value};
            cart.last_tick = state.time;
            cart.position = {2.5 + 1.5 * cart.id.value, 1.0625, 2.5};
            cart.minecart().flipped = true;
            cart.tick_count = 7;
            CartData data;
            data.type = type;
            data.name = named(items::stone, 1, "Cart", 0, bundle.protocol).components;
            data.hurt = 7;
            data.damage = 18.f;
            data.reversed = true;
            data.disabled = type == CartType::hopper;
            data.slots.resize(CartData::capacity(type));
            if (!data.slots.empty()) data.slots.back() = named(items::stone, 38, "Cargo", 0, bundle.protocol);
            if (type == CartType::spawner) data.cage.emplace(AnimalSpecies::pig, 1, 7, 23, 3, 4, 5, 2);
            if (type == CartType::furnace)
                data.device = circuit::contracts::FurnaceCart{3567, -.75, 1.125, true, -.01};
            if (type == CartType::tnt) data.device = circuit::contracts::ExplosiveCart{65536, 2.5f, 3.5f};
            if (type == CartType::command) {
                CommandMemory command;
                command.command = "time query gametime";
                command.success = 26;
                command.last = 45;
                command.track = false;
                data.device = CommandCart{CommandRecord(std::move(command)), 1};
            }
            cart.minecart().load = CartRecord(std::move(data));
        }
        column_fixture::Directory dir;
        const auto path = dir.root / "rail";
        const auto output = anvil::export_world(state, bundle, path, {.expected_entity_namespace = space});
        require(output && output->entities == 7, output ? "all seven carts" : output.error());
        const auto loaded = anvil::import_world(path, bundle, {.entity_namespace = space});
        require(loaded && loaded->report.unsupported.empty(), loaded ? "all carts recognized" : loaded.error());
        const auto& restored = loaded->state.overworld().entities;
        for (const auto& before : level.entities) {
            const auto it = std::ranges::find(restored, before.uuid, &Entity::uuid);
            auto expected = *before.minecart().load;
            expected.hurt = 0;
            expected.damage = 0;
            expected.reversed = false;
            if (auto* card = std::get_if<CommandCart>(&expected.device)) card->wait = 4;
            if (auto* drive = std::get_if<circuit::contracts::FurnaceCart>(&expected.device)) {
                drive->burning = false;
                drive->push_y = 0;
            }
            require(it != restored.end() && it->position == before.position && it->minecart().flipped &&
                    it->tick_count == 1 && it->minecart().load && *it->minecart().load == expected,
                    "same cart, inventory and name after the transient strike fields expire");
        }
    }
}
} // namespace
