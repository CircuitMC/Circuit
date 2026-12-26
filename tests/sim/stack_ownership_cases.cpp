// SPDX-License-Identifier: AGPL-3.0-only
// Stacks that change their owner in unusual places. The official servers'
// results are those of tools/probe items/stack_ownership.
#include "saved_fixture.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <map>

namespace {
using namespace circuit::test;
using namespace circuit::test::saved;

constexpr Vec3 distant{10000.5, 70, 8.5};
constexpr Vec3 eyes{distant.x, distant.y + 1.32, distant.z};

// How many of each item lie in the overworld's columns, and the experience.
struct Ground {
    std::map<std::uint16_t, int> items;
    std::int64_t experience{};
    explicit Ground(const WorldDump& state) {
        for (const auto& e : state.level(DimensionId::overworld).entities) {
            if (e.kind == EntityKind::item) items[e.item().stack.item] += e.item().stack.count;
            if (e.kind == EntityKind::experience_orb) experience += std::int64_t{e.orb().experience} * e.orb().orbs;
        }
    }
};

CIRCUIT_TEST("a death right after a distant teleport drops everything in the column that nobody loaded") {
    for (auto game : games) {
        Host h(game, DimensionId::overworld);
        h.step({near, PlayerMode{user, 0}});
        h.step({SetPlayerSlot{user, 36, {items::dirt, 5}}, SetPlayerSlot{user, 9, {items::stone, 64}},
                SetPlayerSlot{user, 5, {items::iron_helmet, 1}}, ChangeExperience{user, 5, true, true}});
        auto state = h.step({PlayerTransport{user, PlayerTransport::Mode::teleport, distant},
                             PlayerDeath{user, eyes}, LoseExperience{user, distant, true}});
        require(!h.refused(), "accepted");
        const auto fallen = Ground(state);
        require(fallen.items == std::map<std::uint16_t, int>{{items::dirt, 5}, {items::stone, 64}, {items::iron_helmet, 1}},
                "every stack fell once");
        require(fallen.experience == 35, "with the experience of five levels");
        require(std::ranges::all_of(state.players.at(0).slots, &ItemStack::empty), "and left the player");
        h.save(state);
        // The column unloads again, and keeps them for the next visitor.
        for (int i = 0; i < 4; ++i) state = h.saved_step();
        state = h.step({ticket(9, chunk_of(block_of(distant)), 1)});
        for (int i = 0; i < 2; ++i) state = h.saved_step();
        require(Ground(state).items == fallen.items && Ground(state).experience == 35, "still there");
    }
}

CIRCUIT_TEST("a departure right after a distant teleport drops the carried stack and the grid there") {
    for (auto game : games) {
        Host h(game, DimensionId::overworld);
        h.step({near, PlayerMode{user, 0}});
        std::vector<CommandBody> full;
        for (std::uint8_t slot = 9; slot <= 44; ++slot) full.emplace_back(SetPlayerSlot{user, slot, {items::stone, 64}});
        full.emplace_back(SetPlayerSlot{user, 36, {items::diamond, 5}});
        h.step(std::move(full));
        h.step({ContainerClick{user, std::nullopt, 36, 0, 0, false, {}, {}}});
        h.step({SetPlayerSlot{user, 36, {items::stone, 64}}, SetPlayerSlot{user, 1, {items::emerald, 3}}});
        const auto state = h.step({PlayerTransport{user, PlayerTransport::Mode::teleport, distant},
                                   CloseContainer{user, eyes, {0, .2, 0}, true}});
        require(!h.refused(), "accepted");
        require(Ground(state).items == std::map<std::uint16_t, int>{{items::diamond, 5}, {items::emerald, 3}}, "both stacks fell once");
        const auto& inv = state.players.at(0);
        require(inv.cursor.empty() && inv.slots[1].empty() &&
                std::ranges::count(inv.slots, ItemStack{items::stone, 64}) == 36, "the rest stays");
        h.save(state);
    }
}
} // namespace
