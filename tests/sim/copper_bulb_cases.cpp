// SPDX-License-Identifier: AGPL-3.0-only
#include "dispenser_fixture.hpp"
#include <circuit/gameplay/copper_bulb.hpp>
#include <circuit/gameplay/plain_placement.hpp>

namespace {
using namespace circuit::test;
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};
constexpr BlockPos lamp{8, 64, 8}, floor_pos{8, 63, 8}, east{9, 64, 8}, north{8, 64, 7};
constexpr PlayerKey owner{31, 67};

struct Lamps : dispenser::Rack {
    explicit Lamps(const char* game, std::string_view rules = portal_rules)
        : Rack(game, DimensionId::overworld, rules) {
        step({place({5, 63, 8}, blocks::stone()), PlayerPresence{owner, {5.5, 64, 8.5}}, PlayerMode{owner, 0}});
    }
    BlockState state(std::uint16_t id = items::copper_bulb, bool glow = false, bool powered = false) const {
        const auto block = registry::find_block(bundle.schema.content_release, items::info(id)->name).value();
        const std::vector<registry::Property> props{{"lit", glow ? "true" : "false"},
                                                    {"powered", powered ? "true" : "false"}};
        return BlockState::registered(registry::state_of(block, props).value());
    }
    auto sounds() const { return of_kind(strict->events(), TraceKind::copper_bulb_sound); }
    BlockState at(BlockPos p = lamp) const { return strict->block(level, p).value(); }
    PlayerUse request(std::uint16_t item) const {
        PlayerUse use{owner, hotbar_first, floor_pos, Direction::up, Direction::east, Direction::east,
                      false, true, 3, 3};
        use.place_item = item;
        return use;
    }
};

CIRCUIT_TEST("copper bulbs retain their stage and latch through power loss and a cold reload") {
    for (auto game : versions) for (const auto& [item, emission] : {
             std::pair{items::copper_bulb, 15}, std::pair{items::exposed_copper_bulb, 12},
             std::pair{items::weathered_copper_bulb, 8}, std::pair{items::oxidized_copper_bulb, 4},
             std::pair{items::waxed_copper_bulb, 15}, std::pair{items::waxed_exposed_copper_bulb, 12},
             std::pair{items::waxed_weathered_copper_bulb, 8}, std::pair{items::waxed_oxidized_copper_bulb, 4}}) {
        Lamps m(game);
        m.step({place(lamp, m.state(item)), place(east, blocks::redstone_block())});
        require(m.at() == m.state(item, true, true) && bulb::rising(m.state(item), m.at(), true) &&
                bulb::signal(m.at()) == 15 && registry::light_emission(m.at().registry_state()) == emission &&
                m.sounds().size() == 1 && m.sounds()[0].a == 1, "only light output depends on age");
        const auto saved = m.step({place(north, blocks::redstone_block()), place(east, blocks::air())});
        require(m.at() == m.state(item, true, true) && m.sounds().empty(), "a second input holds the high level");
        m.open(saved);
        m.step({place(north, blocks::air())});
        require(m.at() == m.state(item, true, false) && m.sounds().empty(), "falling edge is silent");
        m.step({place(east, blocks::redstone_block()), place(east, blocks::air()),
                place(north, blocks::redstone_block())});
        require(m.at() == m.state(item, true, true) && m.sounds().size() == 2 &&
                !m.sounds()[0].a && m.sounds()[1].a == 1, "two genuine rising edges in a single tick");
    }
}

CIRCUIT_TEST("copper bulb comparator reads through a solid block and observer follows both edges") {
    for (auto game : versions) for (bool through : {false, true}) {
        Lamps m(game);
        const auto reader = lamp.relative(Direction::west, through ? 2 : 1);
        m.step({place(lamp, m.state()), place(reader.relative(Direction::down), blocks::stone()),
                place(north, blocks::observer(Direction::south))});
        if (through) m.step({place(lamp.relative(Direction::west), blocks::stone())});
        m.step({place(reader, blocks::comparator(Direction::west))});
        const auto read = [&] { return m.strict->block_entity(m.level, reader).value()->signal; };
        for (int n = 0; n < 3; ++n) {
            m.step({place(east, n == 1 ? blocks::air() : blocks::redstone_block())});
            require(read() == (n ? 15 : 0) && !m.at(north).flag(), "no immediate output");
            for (int i = 0; i < 2; ++i) m.step();
            require(read() == (n == 2 ? 0 : 15) && m.at(north).flag(), "two ticks for analog and observer");
            m.step();
            m.step();
            require(!m.at(north).flag(), "observer finishes its pulse");
        }
    }
}

CIRCUIT_TEST("plain placement is bound to the held item, target cell and clicked surface") {
    for (auto game : versions) {
        Lamps m(game);
        const auto item = items::waxed_weathered_copper_bulb;
        const auto give = [=](std::uint16_t id) { return SetPlayerSlot{owner, hotbar_first, {id, 2}}; };
        const auto use = m.request(item);
        m.step({place(floor_pos, blocks::stone()), give(items::stone), use, m.request(items::stone)});
        require(m.at().is_air() && m.sounds().empty() && m.strict->player(owner)->slots[hotbar_first].count == 2,
                "replaced hand and disallowed item do not place");
        m.step({give(item), place(lamp, blocks::glass()), use});
        require(m.at() == blocks::glass() && m.sounds().empty(), "occupied cell is unchanged");
        m.step({place(lamp, blocks::air()), place(floor_pos, blocks::air()), use});
        require(m.at().is_air() && m.sounds().empty(), "the original anchor must still exist");
        auto obstructed = use;
        obstructed.free = 1;
        m.step({place(floor_pos, blocks::redstone_block()), obstructed});
        require(m.at().is_air() && m.sounds().empty(), "occupied player hit box");
        m.step({use, use});
        const auto cues = m.sounds();
        require(m.at() == m.state(item, true, true) && m.strict->player(owner)->slots[hotbar_first] == ItemStack{item, 1} &&
                cues.size() == 2 && cues[0].a == 1 && cues[1].a == 2 && PlayerKey{cues[1].b, cues[1].c} == owner,
                "one debit, one toggle and one placement on a powered surface");
        Lamps old(game, player_rules);
        old.step({place(lamp, old.state()), place(east, blocks::redstone_block())});
        require(old.at() == old.state() && old.sounds().empty(), "legacy rules leave the registry state passive");
    }
}

CIRCUIT_TEST("copper bulb tools keep the latch while piston movement samples the destination") {
    for (auto game : versions) {
        Lamps m(game);
        auto touch = m.request(0);
        touch.pos = lamp;
        touch.face = Direction::west;
        touch.sneaking = true;
        m.step({place(lamp, m.state(items::oxidized_copper_bulb)), place(east, blocks::redstone_block())});
        m.step({SetPlayerSlot{owner, hotbar_first, {items::honeycomb, 2}}, touch});
        require(m.at() == m.state(items::waxed_oxidized_copper_bulb, true, true) &&
                m.strict->player(owner)->slots[hotbar_first].count == 1 && m.sounds().empty(),
                "waxing a lit powered bulb does not toggle it");
        m.step({SetPlayerSlot{owner, hotbar_first, {items::iron_axe, 1}}, touch});
        require(m.at() == m.state(items::oxidized_copper_bulb, true, true) && m.sounds().empty(), "remove the wax");
        m.step({touch});
        require(m.at() == m.state(items::weathered_copper_bulb, true, true) &&
                m.strict->player(owner)->slots[hotbar_first].damage == 2 && m.sounds().empty(), "reduce oxidation once");

        Lamps push(game);
        push.step({place(lamp.relative(Direction::west), blocks::redstone_block()),
                   place(east.relative(Direction::east), blocks::piston(Direction::west)),
                   place(east, push.state())});
        push.step({place(east.relative(Direction::east, 2), blocks::redstone_block())});
        auto clicks = push.sounds().size();
        for (int i = 0; i < 6; ++i) {
            push.step();
            clicks += push.sounds().size();
        }
        require(push.at() == push.state(items::copper_bulb, true, true) && clicks == 1,
                "arrive next to a live input and switch exactly once");
    }
}

CIRCUIT_TEST("fresh bulb identity and same-block property changes have different power sampling") {
    for (auto game : versions) {
        Lamps m(game);
        const auto explicit_state = m.state(items::copper_bulb, true, true);
        m.step({place(lamp, explicit_state)});
        require(m.at() == m.state(items::copper_bulb, true) && m.sounds().empty(), "new block clears an absent input");
        m.step({place(lamp, explicit_state)});
        require(m.at() == explicit_state && m.sounds().empty(), "explicit properties stay on the same block");
        m.step({place(north, blocks::stone())});
        require(m.at() == m.state(items::copper_bulb, true) && m.sounds().empty(), "a neighbor change resamples");
        m.step({place(east, blocks::redstone_block()), place(lamp, m.state(items::exposed_copper_bulb))});
        require(m.at() == m.state(items::exposed_copper_bulb, true, true) && m.sounds().size() == 2,
                "a different oxidation stage installed from scratch samples the existing signal");
    }
}
} // namespace
