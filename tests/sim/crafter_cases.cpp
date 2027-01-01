// SPDX-License-Identifier: AGPL-3.0-only
#include "saved_fixture.hpp"

namespace {
using namespace circuit::test;

CIRCUIT_TEST("a restored crafter reserves only its overflow before spending the grid") {
    constexpr BlockPos at{2, 1, 2};
    constexpr auto hopper = at.relative(Direction::east), reader = at.relative(Direction::west);
    for (auto version : saved::games) {
        saved::Host rack(version, DimensionId::overworld);
        auto data = std::make_shared<GameData>();
        data->crafting = {
            {recipes::Recipe::Kind::shapeless, "test:planks", 0, 0, {recipes::Ingredient{{items::oak_log}}}, {items::oak_planks, 4}},
            {recipes::Recipe::Kind::shapeless, "test:sugar", 0, 0, {recipes::Ingredient{{items::milk_bucket}}}, {items::sugar, 1}}};
        rack.options.data = std::move(data);
        rack.open(rack.strict->dump());
        const auto box = [&](BlockPos pos) { return rack.strict->block_entity(rack.level, pos).value().value(); };
        // crafters_partial, with an empty slot disabled and a comparator behind.
        rack.step({place(at, blocks::crafter(Direction::east)), place(hopper, blocks::hopper()),
                   place(reader.relative(Direction::down), blocks::stone()), place(reader, blocks::comparator(Direction::west)),
                   SetSlotEnabled{saved::user, at, 0, false}, insert(at, 4, items::oak_log, 2),
                   insert(hopper, 0, items::stone, 64), insert(hopper, 1, items::stone, 64),
                   insert(hopper, 2, items::stone, 64), insert(hopper, 3, items::stone, 64),
                   insert(hopper, 4, items::oak_planks, 62)});
        rack.step({place(at.relative(Direction::north), blocks::redstone_block())});
        rack.step();
        auto armed = rack.saved_step();
        require(box(reader).signal == 2 && box(at).disabled == 1, "one disabled and one occupied slot");
        const auto partial = rack.step();
        require(box(at).slots[4].count == 1 && box(hopper).slots[4].count == 64 && partial.overworld().entities.size() == 1 &&
                partial.overworld().entities.front().item().stack == ItemStack{items::oak_planks, 2}, "two in, two out");

        armed.next_entity_id = UINT64_MAX;
        rack.open(armed);
        rack.step();
        require(box(at).slots[4].count == 2 && !box(at).crafting_ticks && box(hopper).slots[4].count == 62,
                "no partial delivery without room for the rest");
        for (auto& [pos, be] : armed.level(rack.level).block_entities)
            if (pos == hopper) be.slots[4].count = 60;
        rack.open(armed);
        rack.step();
        require(box(at).slots[4].count == 1 && box(hopper).slots[4].count == 64, "no id for a complete delivery");

        // The result fits the one free slot, leaving no room for its bucket.
        for (auto& [pos, be] : armed.level(rack.level).block_entities) {
            if (pos == hopper) be.slots[4] = {};
            if (pos == at) be.slots[4] = {items::milk_bucket, 1};
        }
        rack.open(armed);
        rack.step();
        require(box(at).slots[4].item == items::milk_bucket && box(hopper).slots[4].empty(), "reserve the remainder too");
    }
}
} // namespace
