// SPDX-License-Identifier: AGPL-3.0-only
#include "dispenser_fixture.hpp"

namespace {
using namespace circuit::test;

CIRCUIT_TEST("a restored brew finishes with its glass bottle or waits with the ingredient intact") {
    // brewing and item_inside_thrown record the last dose and a stack of two.
    constexpr BlockPos at{12, 1, 2};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        dispenser::Rack rack(version, DimensionId::overworld);
        auto data = std::make_shared<GameData>();
        data->brewing_fuel = {items::blaze_powder};
        data->potion_of = [](const ComponentPatch&) { return std::string_view("minecraft:swiftness"); };
        data->with_potion = [](const ComponentPatch&, std::string_view) { return ComponentPatch{}; };
        rack.options.data = std::move(data);
        rack.open(rack.strict->dump());
        auto cold = rack.step({place(at, blocks::brewing_stand()), insert(at, 0, items::splash_potion, 1),
                               insert(at, 3, items::dragon_breath, 2), insert(at, 4, items::blaze_powder, 1)});
        auto& be = cold.level(rack.level).block_entities.at(0).second;
        require(be.cook_time == 400 && be.lit_time == 19 && be.cook_total == items::dragon_breath, "brew started");
        be.cook_time = 1;
        const auto stand = [&] { return rack.strict->block_entity(rack.level, at).value().value(); };
        rack.open(cold);
        const auto done = rack.step();
        require(stand().slots[0].item == items::lingering_potion && stand().slots[3] == ItemStack{items::dragon_breath, 1} &&
                stand().cook_time == 0 && done.overworld().entities.size() == 1 &&
                done.overworld().entities.front().item().stack == ItemStack{items::glass_bottle, 1}, "one bottle ejected");

        cold.next_entity_id = UINT64_MAX;
        rack.open(cold);
        rack.step();
        require(stand().slots == be.slots && stand().cook_time == 1 && stand().lit_time == 19, "no partial brew");
        be.slots[3].count = 1;
        rack.open(cold);
        const auto last = rack.step();
        require(stand().slots[0].item == items::lingering_potion && stand().slots[3].empty() &&
                stand().cook_time == 0 && last.overworld().entities.empty(), "last dose needs no entity id");
    }
}
} // namespace
