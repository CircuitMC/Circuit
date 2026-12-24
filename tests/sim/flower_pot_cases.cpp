// SPDX-License-Identifier: AGPL-3.0-only
#include "dispenser_fixture.hpp"
#include <circuit/gameplay/flower_pot.hpp>

namespace {
using namespace circuit::test;
constexpr BlockPos pot{8, 64, 8};
constexpr PlayerKey gardener{42, 15};
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};

struct Garden : dispenser::Rack {
    explicit Garden(const char* version) : Rack(version, DimensionId::overworld) {
        step({place({6, 63, 8}, blocks::stone()), PlayerPresence{gardener, {6.5, 64, 8.5}}, PlayerMode{gardener, 0}});
    }
    PlayerUse use(std::uint8_t slot = hotbar_first) const {
        return {gardener, slot, pot, Direction::north, Direction::east, Direction::east, false, true, 3, 3};
    }
    BlockState state(std::uint16_t plant) const {
        return flower_pot::state(bundle.schema.content_release, plant).value();
    }
    auto contents() const { return flower_pot::contents(strict->block(level, pot).value()); }
    ItemStack stack(std::uint8_t slot = hotbar_first) const { return strict->player(gardener)->slots[slot]; }
};

CIRCUIT_TEST("flower pots preserve species through placement, loss of support and a cold reload") {
    for (const auto version : versions) {
        Garden g(version);
        const auto below = pot.relative(Direction::down);
        auto build = g.use();
        build.pos = below;
        build.face = Direction::up;
        g.step({place(below, blocks::stone()), SetPlayerSlot{gardener, hotbar_first, {items::flower_pot, 1}}, build});
        require(g.contents() == 0 && g.stack().empty(), "one empty pot placed");
        g.step({place(below, blocks::air())});
        require(g.contents() == 0, "the pot does not pop off");
        for (const auto plant : {items::poppy, items::azalea, items::flowering_azalea, items::cactus,
                                  items::bamboo, items::oak_sapling, items::closed_eyeblossom}) {
            const auto original = named(plant, 2, "Rose", 0, g.bundle.protocol);
            g.step({SetPlayerSlot{gardener, offhand_slot, original}, g.use(offhand_slot)});
            require(g.contents() == plant && g.stack(offhand_slot).same_kind(original) && g.stack(offhand_slot).count == 1, "one component-bearing plant");
            g.open(g.strict->dump());
            g.step({SetPlayerSlot{gardener, offhand_slot, {}}, g.use(offhand_slot)});
            require(g.contents() == plant && g.stack(offhand_slot).empty(), "empty offhand does not eject");
            g.step({g.use()});
            require(g.contents() == 0 && g.stack() == ItemStack{plant, 1}, "plain species returned to main hand");
            g.step({SetPlayerSlot{gardener, hotbar_first, {}}});
        }
        require(!flower_pot::state(g.bundle.schema.content_release, items::stone), "not every item has a pot");
    }
}

CIRCUIT_TEST("flower pots refuse replacement, reach bypass and foreign restricted block actions") {
    for (const auto version : versions) {
        Garden g(version);
        auto action = g.use();
        action.flower_pot_only = true;
        g.step({place(pot, g.state(items::poppy)), SetPlayerSlot{gardener, hotbar_first, {items::dandelion, 2}}, action});
        require(g.contents() == items::poppy && g.stack().count == 2, "new plant does not replace old one");
        g.step({place(pot, g.state(0))});
        for (int i = 0; i < 4; ++i) {
            auto denied = action;
            if (i == 0) denied.reach = 2;
            if (i == 1) denied.cooling = true;
            if (i == 2) denied.sneaking = true;
            if (i == 3) denied.slot = hotbar_first + 1;
            g.step({denied});
            require(g.contents() == 0 && g.stack().count == 2, "restricted rejection is atomic");
        }
        g.step({place(pot, blocks::stone()), action});
        require(!g.contents() && g.stack().count == 2, "changed block cannot redirect a frozen intent");
        action.survival = false;
        g.step({place(pot, g.state(0)), PlayerMode{gardener, 1}, action});
        require(g.contents() == items::dandelion && g.stack().count == 2, "creative insertion");
        g.step({SetPlayerSlot{gardener, hotbar_first, {items::stone, 1}}, action});
        require(g.contents() == 0 && g.stack().item == items::stone &&
                g.stack(hotbar_first + 1) == ItemStack{items::dandelion, 1}, "creative occupied hand returns a plant");
    }
}

CIRCUIT_TEST("full flower pot recovery throws one plant, while a survival break releases both items") {
    for (const auto version : versions) {
        Garden g(version);
        std::vector<CommandBody> inputs{place(pot, g.state(items::poppy))};
        for (std::uint8_t slot = 9; slot <= offhand_slot; ++slot)
            inputs.emplace_back(SetPlayerSlot{gardener, slot, {items::stone, 64}});
        inputs.push_back(g.use());
        g.step(std::move(inputs));
        const auto born = of_kind(g.strict->events(), TraceKind::entity_spawned);
        require(g.contents() == 0 && born.size() == 1, "the pot is now empty");
        const auto drop = g.strict->appearance(g.level, {born[0].a});
        require(drop && drop->item().stack == ItemStack{items::poppy, 1} && drop->item().pickup_delay == 40 &&
                drop->position == Vec3{6.5, (64. + 1.62f) - .3f, 8.5}, "drop by the player");
        g.step({place(pot, g.state(items::poppy)), PlayerBreak{gardener, pot, true}});
        const auto broken = of_kind(g.strict->events(), TraceKind::entity_spawned);
        require(broken.size() == 2, "both break drops");
        auto first = g.strict->appearance(g.level, {broken[0].a})->item().stack;
        auto second = g.strict->appearance(g.level, {broken[1].a})->item().stack;
        if (first.item == items::poppy) std::swap(first, second);
        require(first == ItemStack{items::flower_pot, 1} && second == ItemStack{items::poppy, 1}, "plain pot and species");
    }
}
} // namespace
