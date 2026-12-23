// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/dispenser_action.hpp>
#include <limits>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("dispenser action feedback accepts only the block tick source and the six known effects") {
    static_assert(std::to_underlying(TraceKind::dispenser_action) == 117);
    using enum DispenserAction;
    for (const auto action : {mud, pour_water, pour_lava, place_snow, shear_hive, charge_anchor}) {
        TraceRecord record{{19, Phase::block_ticks, 7, 2}, TraceKind::dispenser_action,
                           {-8, -53, 2}, std::to_underlying(action), 0, 0};
        require(dispenser_action(record) == action && describe(record).find("dispenser_action") != std::string::npos,
                "the effect of a completed dispenser use");
        for (unsigned id : {86u, 115u, 116u}) {
            auto other = record;
            other.kind = static_cast<TraceKind>(id);
            require(!dispenser_action(other), "another record cannot masquerade as dispenser feedback");
        }
        record.key.phase = Phase::commands;
        require(!dispenser_action(record), "no player hand");
        record.key.phase = Phase::block_ticks;
        record.b = 1;
        require(!dispenser_action(record), "first reserved field");
        record.b = 0;
        record.c = 1;
        require(!dispenser_action(record), "second reserved field");
        record.c = 0;
        record.a |= std::uint64_t{1} << 63;
        require(!dispenser_action(record), "do not narrow before validation");
        record.a = 0;
        require(!dispenser_action(record), "empty effect");
        record.a = 9;
        require(!dispenser_action(record), "unknown effect");
    }
}
CIRCUIT_TEST("dispenser action evaporation uses its own effect and keeps every earlier value") {
    const TraceRecord record{{22, Phase::block_ticks, 1, 0}, TraceKind::dispenser_action, {4, 163, 5}, 7, 0, 0};
    require(dispenser_action(record) == DispenserAction::evaporate, "evaporating a water bucket");
}
CIRCUIT_TEST("dispenser action places a shulker box only on successful block ticks") {
    TraceRecord record{{22, Phase::block_ticks, 1, 0}, TraceKind::dispenser_action, {4, 163, 5}, 8, 0, 0};
    require(dispenser_action(record) == DispenserAction::place_shulker, "placed box");
    record.b = 1;
    require(!dispenser_action(record), "unexpected field");
    record.b = 0;
    record.key.phase = Phase::commands;
    require(!dispenser_action(record), "unexpected source");
}

CIRCUIT_TEST("fish bucket releases require an adjacent birth and an unambiguous source") {
    using enum TraceKind;
    constexpr BlockPos cell{-8, -60, 0};
    TraceRecord records[] = {
        {{4, Phase::block_ticks, 2, 8}, entity_spawned, cell, 3, 0, 27},
        {{4, Phase::block_ticks, 2, 9}, entity_spawn_position, cell},
        {{4, Phase::block_ticks, 2, 10}, entity_spawn_velocity, cell},
        {{4, Phase::block_ticks, 2, 11}, fish_released, cell, 0, 0, 3}
    };
    require(fish_release_appearance(records) && !spawn_egg_appearance(records), "dispenser has no actor");
    require(!fish_release_appearance(std::span{records}.first(3)), "release missing");
    auto& cue = records[3];
    cue.c = 0;
    require(!fish_release_appearance(records), "missing body");
    cue.c = 4;
    require(!fish_release_appearance(records), "another body");
    cue.c = 3;
    cue.a = 1;
    require(!fish_release_appearance(records), "player assigned to a dispenser");
    for (auto& r : records) r.key.phase = Phase::commands;
    require(fish_release_appearance(records), "player");
    cue.a = 0;
    require(!fish_release_appearance(records), "player key missing");
    cue.b = 2;
    require(fish_release_appearance(records), "low half of player key");
    ++records[2].key.root;
    require(!fish_release_appearance(records), "another root");
    --records[2].key.root;
    ++cue.key.seq;
    require(!fish_release_appearance(records), "gap");
    --cue.key.seq;
    cue.dimension = DimensionId::the_nether;
    require(!fish_release_appearance(records), "another dimension");
    cue.dimension = {};
    ++cue.pos.x;
    require(!fish_release_appearance(records), "another outlet");
}

CIRCUIT_TEST("dispenser equipment feedback is paired with one slot assignment in the same level and tick") {
    static_assert(std::to_underlying(TraceKind::dispensed_equipment) == 151);
    const DispensedEquipment worn{{-.5, -60, 2.5}, {42, 1, 3}};
    const auto packed = pack_stack(worn.item);
    TraceRecord assignment{{11, Phase::block_ticks, 3, 0}, TraceKind::player_slot_changed, {}, 7, 5, 0};
    TraceRecord cue{{11, Phase::block_ticks, 3, 1}, TraceKind::dispensed_equipment, {-1, -60, 1}, 7, 5, 0};
    require(describe(cue).find("dispensed_equipment") != std::string::npos, "trace name");
    for (unsigned i = 0; i <= 46; ++i) {
        cue.c = i;
        assignment.c = (cue.c << 48) | packed;
        require(dispensed_equipment_pair(assignment, cue, worn) == ((i >= 5 && i <= 8) || (i >= 36 && i <= 45)),
                "only armor and hand slots");
    }
    cue.c = 5;
    assignment.c = (cue.c << 48) | packed;
    for (unsigned i = 0; i < 9; ++i) {
        auto event = cue;
        auto first = assignment;
        switch (i) {
        case 0: ++event.key.seq; break;
        case 1: ++event.key.root; break;
        case 2: ++event.a; break;
        case 3: ++event.b; break;
        case 4: event.dimension = DimensionId::the_end; break;
        case 5: first.kind = TraceKind::inventory_changed; break;
        case 6: first.key.phase = event.key.phase = Phase::commands; break;
        case 7: event.c |= 1ULL << 24; break;
        case 8: first.c ^= 1ULL << 40; break;
        }
        require(!dispensed_equipment_pair(first, event, worn), "unrelated assignment");
    }
    auto mob = cue;
    mob.b = 0;
    for (unsigned i = 0; i < 8; ++i) {
        mob.c = mob_equipment_flag | i;
        require(dispensed_mob_equipment(mob, worn) == (i < 6) && !dispensed_equipment_pair(assignment, mob, worn),
                "separate equipment index for mobs");
    }
    mob.c = mob_equipment_flag;
    for (unsigned i = 0; i < 7; ++i) {
        auto bad = mob;
        if (i == 0) bad.c |= 1ULL << 44;
        if (i == 1) bad.c |= 1ULL << 8;
        if (i == 2) bad.a = 0;
        if (i == 3) bad.b = 1;
        if (i == 4) bad.key.phase = Phase::commands;
        if (i == 5) bad.a = UINT64_MAX;
        if (i == 6) bad.c = 5;
        require(!dispensed_mob_equipment(bad, worn), "dirty mob source, index or phase");
    }
    auto invalid = worn;
    invalid.item.count = 2;
    require(!dispensed_mob_equipment(mob, invalid), "mob equipment requires a single item");
    require(!dispensed_equipment_pair(assignment, cue, invalid), "not a single piece");
    invalid = worn;
    invalid.feet.x = std::numeric_limits<double>::infinity();
    require(!dispensed_equipment_pair(assignment, cue, invalid), "invalid source position");
}
} // namespace
