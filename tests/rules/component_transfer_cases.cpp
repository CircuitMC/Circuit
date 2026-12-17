// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>

namespace {
using namespace circuit::test;
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};
constexpr BlockPos hopper{15, 64, 1}, output{16, 64, 1}, partner{17, 64, 1}, meter{14, 64, 1};

struct Transfer {
    const VersionBundle& bundle;
    Admissions admit;
    std::unique_ptr<circuit::runtime::Engine> strict, oracle;
    WorldDump state;
    std::vector<TraceRecord> events;

    Transfer(const char* version, std::string_view rules = player_rules)
        : bundle(**BundleRegistry::select_for_replay(version, rules)) {
        state.entity_namespace = circuit::entity::Uuid{89, 17};
        state.next_entity_id = 1;
        strict = circuit::runtime::strict_engine_factory()(bundle, 0, {}, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 0, {}, &state);
        tick({ticket(1, {0, 0}, 0), ticket(2, {1, 0}, 0), SetGameRule{"randomTickSpeed", 0}});
    }

    void tick(std::vector<CommandBody> bodies = {}, bool check = true) {
        const auto commands = admit(std::move(bodies));
        strict->advance(commands);
        oracle->advance(commands);
        state = strict->dump();
        events = strict->events();
        require(oracle->dump() == state && oracle->trace() == strict->trace() &&
                oracle->changes() == strict->changes(), "same world, trace and changes");
        if (check) require(of_kind(events, TraceKind::command_rejected).empty(), "fixture commands accepted");
    }

    ItemStack stone(int count, std::string_view name = "Alpha", bool limited = false) const {
        auto s = named(items::stone, static_cast<std::uint8_t>(count), name, 0, bundle.protocol);
        if (limited) {
            ComponentPatch::Typed typed{};
            typed.max_stack_size = 3;
            s.components = ComponentPatch::make(bundle.protocol, {{1, {std::byte{3}}}, s.components.added().front()}, {}, typed);
        }
        return s;
    }

    void prime(std::vector<ItemStack> stacks) {
        std::vector<CommandBody> setup{place(hopper, blocks::hopper(Direction::east))};
        stacks.resize(5, ItemStack{items::by_name("minecraft:dirt").value(), 64});
        for (std::uint8_t i = 0; i < 5; ++i) setup.push_back(InsertItem{hopper, i, stacks[i]});
        setup.push_back(place(meter.relative(Direction::down), blocks::stone()));
        setup.push_back(place(meter, blocks::comparator(Direction::west)));
        tick(std::move(setup));
        for (int i = 0; i < 3; ++i) tick();
        require(at(hopper).slots == stacks && at(hopper).cooldown == 0, "ready hopper");
    }

    const BlockEntity& at(BlockPos p) const {
        const auto* entity = block_entity_at(state, p);
        require(entity, "block entity present");
        return *entity;
    }

    void remaining(std::vector<ItemStack> expected) const {
        const auto& drops = state.overworld().entities;
        require(drops.size() == expected.size(), "exact number of drops");
        for (std::size_t i = 0; i < expected.size(); ++i)
            require(drops[i].kind == EntityKind::item && drops[i].item().stack == expected[i], "stack left by the intake");
    }
};

SpawnItem drop(ItemStack stack, bool bowl = false) {
    return {{15.5, bowl ? 64.7 : 65.5, 1.5}, {}, stack, 10};
}

// Both releases accept what fits, but only a complete intake starts the cooldown.
// Entity contact in the bowl precedes the block entity's own tick.
CIRCUIT_TEST("component transfer preserves a partial remainder and the historical hopper cooldown") {
    for (auto version : versions) for (auto rules : {player_rules, identity_rules}) for (bool bowl : {false, true}) {
        Transfer t(version, rules);
        const auto capped = [&](int n) { return t.stone(n, "Alpha", true); };
        t.prime({capped(2), capped(2)});
        t.tick({drop(capped(3), bowl)});
        t.remaining({capped(1)});
        require(t.at(hopper).slots[0] == capped(3) && t.at(hopper).slots[1] == capped(3), "two component limits");
        const auto changes = of_kind(t.events, TraceKind::inventory_changed);
        require(changes.size() == 2 && changes[0].a == 0 && changes[1].a == 1, "both hopper slots changed in order");
        require(of_kind(t.events, TraceKind::entity_stack_changed).size() == 1 &&
                of_kind(t.events, TraceKind::entity_removed).empty(), "change the surviving entity once");
        const auto cooldown = rules == player_rules ? 0 : bowl ? 7 : 8;
        require(t.at(hopper).cooldown == cooldown, "only legacy partial intakes start a cooldown");
        t.tick();
        require(t.at(meter).signal == 0, "comparator still pending");
        t.tick();
        require(t.at(meter).signal == 15, "partial intake still notifies the comparator");
        t.remaining({capped(1)});
    }
}

CIRCUIT_TEST("component transfer checks further drops until one is taken whole") {
    for (auto version : versions) for (bool bowl : {false, true}) for (bool whole : {false, true}) {
        Transfer t(version);
        t.prime({t.stone(63), t.stone(63, "Beta")});
        t.tick({drop(t.stone(3), bowl), drop(t.stone(whole ? 1 : 3, "Beta"), bowl)});
        require(t.at(hopper).slots[0] == t.stone(64) && t.at(hopper).slots[1] == t.stone(64, "Beta"),
                "distinct names both reach their own stack");
        if (whole) t.remaining({t.stone(2)});
        else t.remaining({t.stone(2), t.stone(2, "Beta")});
        require(t.at(hopper).cooldown == (whole ? (bowl ? 7 : 8) : 0), "first complete drop starts the cooldown");
        t.tick();
        t.tick();
        require(t.at(meter).signal == 15, "both changes observed");
    }
    for (auto version : versions) {
        Transfer t(version);
        t.prime({t.stone(63), t.stone(63, "Beta")});
        t.tick({drop(t.stone(1, "Beta")), drop(t.stone(3))});
        t.remaining({t.stone(3)});
        require(t.at(hopper).cooldown == 8, "a complete first intake stops the scan");
        for (int step = 2; step <= 9; ++step) t.tick();
        t.remaining({t.stone(2)});
        require(t.at(hopper).cooldown == 0 && t.at(meter).signal == 14, "second drop only partially fits on step nine");
    }
}

CIRCUIT_TEST("component transfer preserves the output cooldown when the following intake is partial") {
    for (auto version : versions) for (bool delayed : {false, true}) {
        Transfer t(version);
        t.prime({t.stone(delayed ? 63 : 64)});
        if (delayed) {
            t.tick({drop(t.stone(3))});
            t.remaining({t.stone(2)});
            t.tick({place(output, blocks::chest())});
        } else t.tick({place(output, blocks::chest()), drop(t.stone(3))});
        t.remaining({t.stone(delayed ? 1 : 2)});
        require(t.at(hopper).slots[0] == t.stone(64) && t.at(output).slots[0] == t.stone(1), "one out, one in");
        const auto writes = of_kind(t.events, TraceKind::inventory_changed);
        require(writes.size() == 3 && writes[0].pos == hopper && writes[1].pos == output &&
                writes[2].pos == hopper, "publish intermediate writes even at zero net change");
        for (int step = 8; step > 0; --step) {
            require(t.at(hopper).cooldown == step, "successful output sets the full cooldown");
            t.tick();
        }
        require(t.at(output).slots[0] == t.stone(2), "second transfer occurs eight ticks later");
    }
}

CIRCUIT_TEST("component transfer selects a compatible slot across paired chest halves") {
    for (auto version : versions) {
        Transfer t(version);
        std::vector<CommandBody> setup{place(hopper, blocks::hopper(Direction::east)), InsertItem{hopper, 0, t.stone(2)},
            place(output, blocks::chest(Direction::north, blocks::ChestType::left)),
            place(partner, blocks::chest(Direction::north, blocks::ChestType::right)),
            InsertItem{output, 0, t.stone(63)}, InsertItem{partner, 0, t.stone(63, "Beta")}};
        const auto dirt = items::by_name("minecraft:dirt").value();
        for (auto p : {output, partner})
            for (std::uint8_t i = 1; i < 27; ++i) setup.push_back(InsertItem{p, i, {dirt, 64}});
        t.tick(std::move(setup));
        require(t.at(output).slots[0] == t.stone(64) && t.at(partner).slots[0] == t.stone(63, "Beta"),
                "skip the first half with a different name");
        const auto changes = of_kind(t.events, TraceKind::inventory_changed);
        require(changes.size() >= 2 && changes[changes.size() - 2].pos == hopper && changes.back().pos == output &&
                changes.back().a == 0, "destination is the actual receiving half");
        for (int i = 0; i < 8; ++i) t.tick();
        require(t.at(hopper).cooldown == 0 && t.at(hopper).slots[0] == t.stone(1) &&
                of_kind(t.events, TraceKind::inventory_changed).empty(), "full compatible stack blocks the next item");
    }
}

CIRCUIT_TEST("component transfer fixed-slot inserts reject unequal patches, damage and excess quantities") {
    for (auto version : versions) {
        Transfer t(version);
        const auto tool = [&](int damage) { return named(items::iron_pickaxe, 1, "Worn", damage, t.bundle.protocol); };
        t.tick({place(output, blocks::chest()), InsertItem{output, 0, t.stone(2, "Alpha", true)},
                InsertItem{output, 0, t.stone(1, "Alpha", true)}, InsertItem{output, 0, t.stone(1, "Alpha", true)},
                InsertItem{output, 0, t.stone(1)}, InsertItem{output, 0, t.stone(1, "Beta")},
                InsertItem{output, 0, {items::stone, 1}}, InsertItem{output, 1, tool(7)}, InsertItem{output, 1, tool(8)}}, false);
        const auto rejected = of_kind(t.events, TraceKind::command_rejected);
        require(rejected.size() == 5 && rejected[0].b == static_cast<unsigned>(ErrorCode::stack_overflow), "slot stack limit");
        for (std::size_t i = 1; i < rejected.size(); ++i)
            require(rejected[i].b == static_cast<unsigned>(ErrorCode::item_mismatch), "item identity is checked before capacity");
        require(t.at(output).slots[0] == t.stone(3, "Alpha", true) && t.at(output).slots[1] == tool(7),
                "failed insert does not change stack or damage");
    }
}
} // namespace
