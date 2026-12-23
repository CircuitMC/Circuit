// SPDX-License-Identifier: AGPL-3.0-only
#include "dispenser_fixture.hpp"
#include <circuit/gameplay/reward_loot.hpp>
#include <format>

namespace {
using namespace circuit::test;
constexpr BlockPos at{7, 64, 7};
constexpr PlayerKey breaker{19, 12};

struct Goods final : RewardTable {
    const std::string& sequence() const noexcept override { static const std::string name{"lab:goods"}; return name; }
    SequenceIdHash sequence_hash() const noexcept override { return {}; }
    std::optional<std::vector<ItemStack>> roll(const GameData&, RewardRandom&, const RewardContext&) const override {
        return std::vector<ItemStack>{{items::rail, 6}, {items::torch, 2}};
    }
};

CIRCUIT_TEST("a sealed shulker box whose loot fits no item drops the loot beside itself") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (std::uint8_t mode : {0, 1}) for (bool fits : {false, true}) {
        dispenser::Rack t(game, DimensionId::overworld);
        const auto data = std::make_shared<GameData>();
        data->reward_tables["lab:goods"] = std::make_shared<Goods>();
        const auto wrapped = named(items::stone, 1, "goods", 0, t.bundle.protocol).components;
        data->with_container = [&](const ComponentPatch&, std::span<const ItemStack>) {
            return fits ? std::optional(wrapped) : std::nullopt;
        };
        t.options.data = data;
        t.step({place(at.relative(Direction::down), blocks::stone()), place(at, blocks::shulker_box(Direction::up)),
                PlayerPresence{breaker, {6.5, 64, 7.5}}, PlayerMode{breaker, mode}});
        auto state = t.strict->dump();
        auto& entities = state.level(t.level).block_entities;
        const auto box = std::ranges::find(entities, at, &std::pair<BlockPos, BlockEntity>::first);
        require(box != entities.end(), "a placed box");
        box->second.loot = {DeferredLoot::Table::named, 3571, "lab:goods"};
        t.open(state);
        const auto after = t.step({PlayerBreak{breaker, at, mode == 0, 36}});
        std::vector<ItemStack> dropped;
        for (const auto& e : after.level(t.level).entities)
            if (e.kind == EntityKind::item) dropped.push_back(e.item().stack);
        // Filling a container splits its stacks, so compare the totals.
        const auto total = [&](std::uint16_t item) {
            int n = 0;
            for (const auto& stack : dropped) if (stack.item == item) n += stack.count;
            return n;
        };
        require(total(items::by_name("minecraft:shulker_box").value()) == 1, "one box");
        require(total(items::rail) == (fits ? 0 : 6) && total(items::torch) == (fits ? 0 : 2) && (!fits || dropped.size() == 1),
                std::format("all of the loot, and only when the box cannot hold it: {} rails, {} torches, {} stacks",
                            total(items::rail), total(items::torch), dropped.size()));
    }
}
} // namespace
