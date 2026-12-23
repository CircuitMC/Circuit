// SPDX-License-Identifier: AGPL-3.0-only
#include "dispenser_fixture.hpp"

namespace circuit::test::dispenser {
namespace {
using enum SkeletonSpecies;
constexpr auto surface = DimensionId::overworld;
constexpr PlayerKey who{3, 8};
constexpr BlockPos box{6, 10, 6};
constexpr Vec3 feet{7.5, 10., 6.5};
constexpr auto red = items::red_mushroom;
constexpr auto brown = items::brown_mushroom;

SpawnSkeleton target(bool sheared = false) {
    return {.species = bogged, .position = feet, .health = 16.f, .sheared = sheared, .no_ai = true,
            .no_gravity = true, .persistent = true};
}

std::size_t cuts(const Rack& rack) {
    return std::ranges::count(rack.strict->trace(), TraceKind::bogged_sheared, &TraceRecord::kind);
}

CIRCUIT_TEST("skeleton dispenser shears bogged with exactly two named draws or none on a shorn target") {
    // Both releases were sampled with the sequence salt alone, then
    // checked with one more draw in [0, 999999] immediately after cutting.
    struct Trial { std::uint16_t first, second; int next; };
    constexpr Trial trials[]{
        {red, brown, 941680}, {brown, red, 846956}, {brown, red, 19091}, {brown, red, 20170},
        {brown, brown, 951730}, {brown, red, 222706}, {red, brown, 420928}, {brown, red, 223367},
        {0, 0, 786997}};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (int i = 0; i < 9; ++i) {
            Rack rack(version, surface);
            const auto& trial = trials[i];
            const bool shorn = i == 8;
            const ItemStack shears{items::shears, 1, static_cast<std::uint16_t>(i == 6 ? 237 : 0)};
            rack.step({SetDifficulty{2}, SetGameRule{"doMobLoot", 1 - i % 2}, target(shorn),
                       place(box, blocks::dispenser(Direction::east)), InsertItem{box, 0, shears}});
            rack.step({place(box.relative(Direction::west), blocks::redstone_block())});
            rack.step();
            auto armed = rack.step();
            armed.level(surface).sequences.emplace_back("minecraft:shearing/bogged",
                RandomSequence::create(0, {}, {114 + i, false, false}));
            rack.open(armed);
            auto state = rack.step();
            const auto& world = state.overworld();
            require(world.entities.size() == (shorn ? 1u : 3u) && world.entities.front().skeleton().sheared &&
                    cuts(rack) == (shorn ? 0u : 1u), "a bogged has at most one successful cut");
            require(world.sequences.size() == 1, "one loot sequence");
            auto after = world.sequences.front().second;
            require(after.next_int(1000000) == trial.next, "observed random stream position");
            const auto slot = world.block_entities.front().second.slots.at(0);
            const auto expected = shorn ? shears : i == 6 ? ItemStack{} : ItemStack{items::shears, 1, 1};
            require(slot == expected, "the dispenser spends one durability per cut");
            if (!shorn) {
                require(world.entities[1].item().stack == ItemStack{trial.first, 1} &&
                        world.entities[2].item().stack == ItemStack{trial.second, 1}, "ordered independent rolls");
                const auto& log = rack.strict->trace();
                const auto cut = std::ranges::find(log, TraceKind::bogged_sheared, &TraceRecord::kind);
                require(cut->key.phase == Phase::block_ticks && cut->pos == block_of(feet) && cut->a == 1 &&
                        !cut->b && !cut->c, "the machine has no player identity");
            }
            rack.open(state);
            require(rack.step().overworld().entities.front().skeleton().sheared && cuts(rack) == 0, "restored shorn coat");
        }
    }
}

CIRCUIT_TEST("skeleton bogged cuts require two free identities, the right hand, reach and an unshorn target") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (const bool creative : {false, true}) {
            Rack rack(version, surface);
            const ItemStack shears{items::shears, 1, 237};
            auto setup = rack.step({SetDifficulty{2}, PlayerPresence{who, {7.5, 10., 4.5}},
                                    PlayerMode{who, static_cast<std::uint8_t>(creative)},
                                    SetPlayerSlot{who, offhand_slot, shears}, target()});
            const auto refused = [&](std::uint8_t hand) {
                auto state = rack.step({PlayerUseAnimal{who, {1}, hand, true}});
                require(cuts(rack) == 0 && state.overworld().entities.size() == 1 &&
                        !state.overworld().entities.front().skeleton().sheared &&
                        state.overworld().sequences.empty() && state.players.at(0).slots[offhand_slot] == shears,
                        "a failed use keeps the target, sequence and tool");
            };
            refused(0);
            auto limited = setup;
            limited.next_entity_id = UINT64_MAX - 1;
            rack.open(limited);
            refused(1);
            rack.open(setup);
            rack.step({PlayerPresence{who, {7.5, 10., 15.5}}});
            refused(1);
            rack.open(setup);
            auto state = rack.step({PlayerUseAnimal{who, {1}, 1, true}});
            require(cuts(rack) == 1 && state.overworld().entities.size() == 3 &&
                    state.players.at(0).slots[offhand_slot] == (creative ? shears : ItemStack{}),
                    "a successful survival cut breaks only the held shears");
            const auto& log = rack.strict->trace();
            const auto cut = std::ranges::find(log, TraceKind::bogged_sheared, &TraceRecord::kind);
            require(cut->key.phase == Phase::commands && cut->a == 1 && cut->b == who.hi && cut->c == who.lo,
                    "the cut belongs to its player");
            const auto sequence = state.overworld().sequences;
            rack.open(state);
            state = rack.step({SetPlayerSlot{who, 36, {items::shears, 1}}, PlayerUseAnimal{who, {1}, 0, true}});
            require(cuts(rack) == 0 && state.overworld().sequences == sequence &&
                    state.players.at(0).slots[36] == ItemStack{items::shears, 1}, "no second cut after restart");
        }
    }
}
} // namespace
} // namespace circuit::test::dispenser
