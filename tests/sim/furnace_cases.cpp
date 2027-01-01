// SPDX-License-Identifier: AGPL-3.0-only
#include "saved_fixture.hpp"

namespace {
using namespace circuit::test;

CIRCUIT_TEST("furnace checkpoints keep cooking, hopper collection and comparator updates in order") {
    using Stove = blocks::FurnaceKind;
    using Kind = recipes::Cooking::Kind;
    constexpr BlockPos at{7, 2, 2};
    constexpr auto below = at.relative(Direction::down), reader = at.relative(Direction::east);
    struct Batch {
        Stove stove;
        Kind kind;
        std::uint16_t input, result;
        int duration, burn;
    };
    // The three cooking paths in furnaces. Place the hopper after the
    // furnace so it can take the result on the very tick it finishes.
    constexpr std::array batches{
        Batch{Stove::furnace, Kind::smelting, items::raw_iron, items::iron_ingot, 200, 1600},
        Batch{Stove::smoker, Kind::smoking, items::beef, items::cooked_beef, 100, 800},
        Batch{Stove::blast_furnace, Kind::blasting, items::raw_gold, items::gold_ingot, 100, 800}};
    for (auto version : saved::games) for (const auto& batch : batches) {
        saved::Host rack(version, DimensionId::overworld);
        auto data = std::make_shared<GameData>();
        data->cooking.push_back({batch.kind, "test:batch", {{batch.input}}, {batch.result, 1}, 1, batch.duration});
        rack.options.data = std::move(data);
        rack.open(rack.strict->dump());
        rack.step({place(at, blocks::furnace(batch.stove, Direction::south)), place(below, blocks::hopper()),
                   place(reader.relative(Direction::down), blocks::stone()), place(reader, blocks::comparator(Direction::east)),
                   insert(at, 0, batch.input, 1), insert(at, 1, items::coal, 1)});
        rack.step();
        auto hot = rack.step();
        const auto box = [&](BlockPos pos) { return rack.strict->block_entity(rack.level, pos).value().value(); };
        require(box(reader).signal == 1 && box(at).cook_time == 3 && box(at).cook_total == batch.duration &&
                box(at).lit_total == batch.burn && box(at).lit_time == batch.burn - 2, "lit and cooking");
        // Advance the two clocks together to just before the last tick.
        for (auto& [pos, be] : hot.level(rack.level).block_entities) {
            if (pos != at) continue;
            be.cook_time = batch.duration - 1;
            be.lit_time = batch.burn - batch.duration + 2;
        }
        rack.save(hot);
        rack.saved_step();
        const auto done = box(at);
        require(done.cook_time == 0 && done.lit_time == batch.burn - batch.duration + 1 &&
                std::ranges::all_of(done.slots, &ItemStack::empty) && done.recipes_used.size() == 1 &&
                done.recipes_used.front() == std::pair<std::string, int>{"test:batch", 1}, "experience stays with the furnace");
        require(box(below).slots[0] == ItemStack{batch.result, 1} && box(below).cooldown == 8 &&
                box(reader).signal == 1, "one result collected before the comparator updates");
        rack.step();
        rack.step();
        require(box(reader).signal == 0 && box(below).slots[0] == ItemStack{batch.result, 1} &&
                box(at).recipes_used == done.recipes_used, "pending comparator update survives restore");
    }
}
} // namespace
