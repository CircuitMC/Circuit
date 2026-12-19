// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/world_directory.hpp>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
namespace storage = circuit::storage;
constexpr circuit::entity::Uuid ns{53, 71};
constexpr PlayerKey player{25, 59};
constexpr Vec3 feet{8.5, 64, 2.5};
constexpr auto ow = DimensionId::overworld;
static_assert(sizeof(animal::CowOrigin) == 1 && sizeof(animal::CowActivity) == 24);
static_assert(static_cast<unsigned>(animal::CowOrigin::cage_flock) == 10);
static_assert(static_cast<unsigned>(animal::CowOrigin::egg_cow) == 11);
static_assert(static_cast<unsigned>(animal::CowOrigin::egg_flock) == 12);
constexpr BlockPos cage{9, 64, 2}, pad{10, 64, 2};

PlayerUse click(BlockPos p, std::uint8_t slot, bool survival) {
    return {player, slot, p, Direction::up, Direction::east, Direction::east, false, survival, 3, 3};
}

CIRCUIT_TEST("spawn egg hand, child, mite and configured cage survive a durable log and a fresh column checkpoint") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        storage::Checkpoint base{game, std::string(portal_rules), 91, {}, {}};
        base.state.entity_namespace = ns;
        base.state.next_entity_id = 1;
        base.state.difficulty = 2;
        auto live = rt::strict_engine_factory()(bundle, 91, {}, &base.state);
        Admissions admit;
        live->advance(admit({ticket(1, {}, 0), SetGameRule{"doMobSpawning", 0}}));
        const PassiveSpawner before{AnimalSpecies::pig, 1273, 256, 720, 5, 7, 12, 3};
        SpawnAnimal parent{AnimalSpecies::sheep, {8.5, 64, 4.5}};
        parent.wool_color = 14;
        live->advance(admit({place({8, 63, 2}, blocks::stone()), place({8, 63, 4}, blocks::stone()), place(pad, blocks::stone()),
                             PlayerPresence{player, feet}, PlayerMode{player, 0}, parent,
                             SetBlock{cage, registry_block("spawner").raw(), {}, true, before},
                             SetPlayerSlot{player, 45, {items::chicken_spawn_egg, 3}},
                             SetPlayerSlot{player, 36, {items::sheep_spawn_egg, 2}}}));
        base.state = live->dump();
        require(base.state.next_entity_id == 2 && block_entity_at(base.state, cage) &&
                block_entity_at(base.state, cage)->spawner->delay == 1272, "saved parent and active cage");
        const TickInput actions{base.state.time + 1,
            admit({click(cage, 45, false), click(cage, 45, true), PlayerUseAnimal{player, {1}, 0, true},
                   PlayerMode{player, 1}, SetPlayerSlot{player, 36, {items::endermite_spawn_egg, 1}}, click(pad, 36, false)})};
        live->advance(actions.commands);
        auto after = base;
        after.state = live->dump();
        const auto& inventory = after.state.players.at(0);
        auto changed = before;
        changed.species = AnimalSpecies::chicken;
        changed.delay -= 2;
        require(of_kind(live->events(), TraceKind::command_rejected).size() == 1 &&
                of_kind(live->events(), TraceKind::spawn_egg_sound).size() == 1 &&
                of_kind(live->events(), TraceKind::spawn_egg_child).size() == 1 &&
                block_entity_at(after.state, cage)->spawner == changed &&
                inventory.slots[45] == ItemStack{items::chicken_spawn_egg, 2} &&
                inventory.slots[36] == ItemStack{items::endermite_spawn_egg, 1} &&
                live->entity(ow, {2}).value().animal().wool_color == 14 &&
                live->entity(ow, {3}).value().kind == EntityKind::endermite, "one refused stale click, two births and one cage");

        MemoryFilesystem fs;
        const storage::Path root{"/spawn-egg"};
        {
            storage::WorldDirectory writer(fs, root, game, base.rules_id, ns);
            writer.checkpoint_columns(base).value();
            writer.append(actions, true).value();
        }
        auto first = fs.crashed();
        {
            storage::WorldDirectory journal(first, root, game, base.rules_id, ns);
            const auto recovered = journal.recover().value().value();
            require(recovered.checkpoint == base && recovered.inputs == std::vector{actions},
                    "durable log carries the original commands");
            auto replay = circuit::oracle::oracle_engine_factory()(bundle, 91, {}, &recovered.checkpoint.state);
            replay->advance(recovered.inputs.at(0).commands);
            require(replay->trace() == live->trace() && replay->events() == live->events() &&
                    replay->dump() == after.state && digest(replay->dump()) == digest(after.state),
                    "cold replay preserves every random draw and ordered receipt");
            journal.checkpoint_columns(after).value();
        }
        auto second = first.crashed();
        const auto settled = storage::WorldDirectory(second, root, game, base.rules_id, ns).recover().value().value();
        require(settled.inputs.empty() && settled.checkpoint == after &&
                storage::decode_checkpoint(storage::encode_checkpoint(after), {.expected_entity_namespace = ns}) == after,
                "the column and whole checkpoint agree with the replayed state");
        auto restored = rt::strict_engine_factory()(bundle, 91, {}, &settled.checkpoint.state);
        const auto next = admit({PlayerPresence{player, feet}});
        restored->advance(next);
        live->advance(next);
        require(restored->dump() == live->dump() && restored->trace() == live->trace() &&
                restored->persistence() == live->persistence(), "same next turn after reopening the saved world");
    }
}
} // namespace
