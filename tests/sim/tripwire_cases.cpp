// SPDX-License-Identifier: AGPL-3.0-only
#include "dispenser_fixture.hpp"
#include <circuit/contracts/tripwire.hpp>
#include <array>

namespace {
using namespace circuit::test;
constexpr PlayerKey walker{26, 64};
constexpr BlockPos at{8, 64, 8};
constexpr auto left = at.relative(Direction::west, 2), right = at.relative(Direction::east, 2);
constexpr auto near_hook = at.relative(Direction::north, 2), far_hook = at.relative(Direction::south, 2);
constexpr auto games = {"java-1.21.4", "java-1.21.8"};

struct Line : dispenser::Rack {
    explicit Line(const char* game, std::string_view rules = portal_rules) : Rack(game, DimensionId::overworld, rules) {}
    BlockState hook(std::string side) const {
        const auto block = registry::find_block(bundle.schema.content_release, "tripwire_hook").value();
        const std::array<registry::Property, 1> fields{{{"facing", side}}};
        return BlockState::registered(registry::state_of(block, fields).value());
    }
    BlockState wire() const {
        const auto block = registry::find_block(bundle.schema.content_release, "tripwire").value();
        return BlockState::registered(registry::block(block).default_state);
    }
    bool flag(BlockPos pos, std::string_view key) const {
        const auto s = strict->block(level, pos).value();
        for (const auto& [k, v] : registry::properties(s.registry_state()))
            if (k == key) return v == "true";
        throw std::logic_error("missing line property");
    }
    void setup(bool crossing = false) {
        std::vector<CommandBody> commands{
            place(at.relative(Direction::down), blocks::stone()),
            place(left.relative(Direction::west), blocks::stone()), place(right.relative(Direction::east), blocks::stone()),
            place(left.relative(Direction::west, 2), blocks::lamp()), place(right.relative(Direction::north), blocks::lamp()),
            place(left, hook("east")), place(right, hook("west")),
            place(at.relative(Direction::west), wire()), place(at.relative(Direction::east), wire())};
        if (crossing) {
            commands.insert(commands.end(), {
                place(near_hook.relative(Direction::north), blocks::stone()),
                place(far_hook.relative(Direction::south), blocks::stone()),
                place(near_hook, hook("south")), place(far_hook, hook("north")),
                place(at.relative(Direction::north), wire()), place(at.relative(Direction::south), wire())});
        }
        commands.push_back(place(at, wire()));
        step(std::move(commands));
    }
    void sounds(tripwire::Action action, std::initializer_list<BlockPos> expected) const {
        const auto cues = of_kind(strict->events(), TraceKind::tripwire_sound);
        require(cues.size() == expected.size(), "hook pair size");
        std::size_t i = 0;
        for (auto pos : expected) {
            const auto& e = cues[i++];
            require(e.pos == pos && tripwire::valid(e) && e.a == std::to_underlying(action), "hook order and pitch");
        }
    }
    void settle() { for (int i = 0; i < 12; ++i) step(); }
};

CIRCUIT_TEST("crossed tripwires power both supports in the observed hook order, then release after ten ticks") {
    using enum tripwire::Action;
    for (auto version : games) {
        Line line(version);
        line.setup(true);
        line.sounds(attach, {near_hook, far_hook, right, left});
        line.settle();
        line.step({PlayerPresence{walker, {8.5, 64, 8.5}, true}});
        require(!line.flag(at, "powered"), "spectator does not make contact");
        line.step({PlayerPresence{walker, {8.5, 64.15625, 8.5}}, PlayerMode{walker, 1}});
        require(!line.flag(at, "powered"), "exact top edge");
        line.step({PlayerPresence{walker, {8.5, 64.156, 8.5}}});
        line.sounds(power_on, {near_hook, far_hook, right, left});
        require(line.flag(at, "powered") && !line.flag(at.relative(Direction::east), "powered"), "local strand");
        require(line.strict->block(line.level, left.relative(Direction::west, 2)) == blocks::lamp(true) &&
                line.strict->block(line.level, right.relative(Direction::north)) == blocks::lamp(true),
                "strongly powered backing stone and side neighbor");
        line.step({PlayerPresence{walker, {}, false, false}});
        for (int i = 2; i <= 9; ++i) line.step();
        require(line.flag(left, "powered"), "still latched on tick nine");
        line.open(line.strict->dump());
        line.step();
        line.sounds(power_off, {near_hook, far_hook, right, left});
        require(!line.flag(at, "powered") && line.flag(at, "attached"), "recheck after restore");
        line.step({place(near_hook, blocks::air())});
        line.sounds(detach, {far_hook, near_hook});
        require(line.flag(left, "attached") && !line.flag(far_hook, "attached") && !line.flag(at, "attached"),
                "the remaining axis keeps both hooks but the common segment slackens");
    }
}

CIRCUIT_TEST("tripwire cutting pulses unless shears disarm the removed strand") {
    using enum tripwire::Action;
    for (auto version : games) for (const bool shears : {false, true}) {
        Line line(version);
        line.setup();
        line.settle();
        line.step({PlayerPresence{walker, {8.5, 64, 10.5}}, PlayerMode{walker, 0},
                   SetPlayerSlot{walker, hotbar_first, shears ? ItemStack{items::shears, 1} : ItemStack{}},
                   PlayerBreak{walker, at, true}});
        line.sounds(shears ? detach : power_on, {right, left});
        require(line.strict->block(line.level, at) == blocks::air() && line.flag(left, "attached") == !shears &&
                line.flag(right, "powered") == !shears, "cut response");
        // The cut is a command: its ten ticks count from the preceding clock.
        for (int i = 2; i <= 9; ++i) line.step();
        require(line.flag(left, "powered") == !shears, "pulse survives nine ticks");
        line.step();
        if (shears) line.sounds(detach, {});
        else line.sounds(power_off, {right, left});
        require(!line.flag(left, "attached") && !line.flag(right, "powered"), "no virtual string remains");
    }
}

CIRCUIT_TEST("tripwire range excludes adjacent hooks and the forty-first string") {
    for (auto version : games) for (auto distance : {1, 2, 41, 42}) {
        Line line(version);
        line.step({ticket(61, {1, 0}, 2)});
        const auto end = at.relative(Direction::east, distance);
        std::vector<CommandBody> setup{place(at.relative(Direction::west), blocks::stone()),
            place(end.relative(Direction::east), blocks::stone()), place(at, line.hook("east")), place(end, line.hook("west"))};
        for (int i = 1; i < distance; ++i) setup.push_back(place(at.relative(Direction::east, i), line.wire()));
        line.step(std::move(setup));
        const bool taut = distance == 2 || distance == 41;
        require(line.flag(at, "attached") == taut && line.flag(end, "attached") == taut, "hook span across columns");
    }
}

CIRCUIT_TEST("tripwire actions are isolated from legacy records and direct hook state writes") {
    for (auto version : games) {
        Line old(version, player_rules);
        old.setup();
        require(!old.flag(at, "attached") && of_kind(old.strict->events(), TraceKind::tripwire_sound).empty(),
                "historical states stay inert");
        Line line(version);
        line.setup();
        line.settle();
        line.step({place(left, blocks::air()), place(left, line.hook("east"))});
        require(!line.flag(left, "attached") && !line.flag(right, "attached"), "raw hook placement does not search");
        line.step({place(left, blocks::air())});
        PlayerUse use{walker, offhand_slot, left.relative(Direction::west), Direction::east, Direction::east,
                      Direction::east, false, true, 3, 3};
        use.tripwire_only = true;
        line.step({PlayerPresence{walker, {6.5, 64, 10.5}}, PlayerMode{walker, 0},
                   SetPlayerSlot{walker, offhand_slot, {items::tripwire_hook, 1}}, use});
        line.sounds(tripwire::Action::attach, {right, left});
        require(line.strict->player(walker)->slots[offhand_slot].empty(), "hook debit");
        line.step({place(left.relative(Direction::west), blocks::air())});
        require(line.strict->block(line.level, left) == blocks::air() && !line.flag(right, "attached"),
                "lost backing breaks the mounted hook");
    }
}
} // namespace
