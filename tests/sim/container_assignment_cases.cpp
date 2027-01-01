// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
constexpr BlockPos left{11, 64, 6}, right{12, 64, 6}, barrel{10, 64, 6}, hopper{8, 64, 6};

WorldDump initial() {
    WorldDump seed;
    seed.entity_namespace = circuit::entity::Uuid{11, 79};
    seed.next_entity_id = 1;
    return seed;
}

CIRCUIT_TEST("container assignment writes one chest half and preserves direct insertion across replay and restore") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        auto state = initial();
        Admissions admit;
        const auto slot = [&](BlockPos pos, int index) {
            const auto* box = block_entity_at(state, pos);
            require(box && box->slots.size() == 27, "one addressed inventory");
            return box->slots.at(index);
        };
        const auto advance = [&](std::vector<CommandBody> bodies, std::size_t changed, std::size_t rejected = 0) {
            auto strict = rt::strict_engine_factory()(bundle, 31, {}, &state);
            auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 31, {}, &state);
            const TickInput tick{state.time + 1, admit(std::move(bodies))};
            const auto replay = decode_tick_input(encode_tick_input(tick)).value();
            require(replay == tick, "mixed tag 2 and tag 89 log round trip");
            strict->advance(tick.commands);
            oracle->advance(replay.commands);
            state = strict->dump();
            require(state == oracle->dump() && strict->trace() == oracle->trace() && strict->events() == oracle->events() &&
                    strict->persistence() == oracle->persistence(), "identical inventories, outcomes and dirty columns");
            const auto& trace = strict->trace();
            require(of_kind(trace, TraceKind::inventory_changed).size() == changed &&
                    of_kind(trace, TraceKind::command_rejected).size() == rejected &&
                    of_kind(trace, TraceKind::command_applied).size() == tick.commands.size() - rejected,
                    "inventory updates only for changes, one verdict per command");
        };
        advance({ticket(1, {}, 1)}, 0);
        advance({place(left, blocks::chest(Direction::north, blocks::ChestType::left)),
                 place(right, blocks::chest(Direction::north, blocks::ChestType::right)),
                 place(barrel, blocks::barrel(Direction::north)), place(hopper, blocks::hopper())}, 0);
        const auto bow = named(items::bow, 1, "test", 7, bundle.protocol);
        const InsertItem write{left, 26, {items::apple, 4}, true};
        advance({insert(left, 26, items::apple, 2), write, write, insert(left, 26, items::apple, 3),
                 InsertItem{right, 26, {items::arrow, 5}, true}, InsertItem{barrel, 0, bow, true},
                 InsertItem{hopper, 4, {items::apple, 1}, true}}, 6);
        require(slot(left, 26) == ItemStack{items::apple, 7} && slot(right, 26) == ItemStack{items::arrow, 5} &&
                slot(barrel, 0) == bow, "an assignment replaces the count while an insertion adds to it");
        const auto* funnel = block_entity_at(state, hopper);
        require(funnel && funnel->slots.size() == 5 && funnel->slots[4] == ItemStack{items::apple, 1},
                "a hopper takes an item (commands/slot_blocks)");
        const InsertItem clear{left, 26, {}, true};
        advance({clear, clear, InsertItem{right, 26, bow, true}}, 2);
        require(slot(left, 26) == ItemStack{} && slot(right, 26) == bow && slot(barrel, 0) == bow,
                "clearing the left half does not touch the right half or barrel");
        advance({InsertItem{right, 26, {items::bow, 2}, true},
                 InsertItem{right, 26, {items::apple, 1, 1}, true},
                 InsertItem{right, 26, named(items::bow, 1, "wrong", 0, bundle.protocol == 769 ? 772 : 769), true},
                 InsertItem{hopper, 5, {items::apple, 1}, true},
                 InsertItem{{13, 64, 6}, 0, {}, true}, InsertItem{{900000, 64, 6}, 0, {}, true},
                 insert(right, 26, items::apple, 3)}, 0, 7);
        require(slot(right, 26) == bow && slot(barrel, 0) == bow, "a refused command cannot remove the previous stack");
    }
}

CIRCUIT_TEST("unavailable replacement rejects a whole legacy batch before its direct additions") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, player_rules);
        const auto seed = initial();
        for (auto factory : {rt::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
            auto engine = factory(bundle, 31, {}, &seed);
            Admissions admit;
            engine->advance(admit({ticket(1, {}, 1)}));
            engine->advance(admit({place(barrel, blocks::barrel(Direction::north))}));
            const auto before = engine->dump();
            bool rejected{};
            try {
                engine->advance(admit({insert(barrel, 0, items::apple, 4), InsertItem{barrel, 0, {}, true}}));
            } catch (const std::invalid_argument&) { rejected = true; }
            require(rejected && engine->dump() == before, "no partial tick under v14");
        }
    }
}
} // namespace
