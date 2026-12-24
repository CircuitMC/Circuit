// SPDX-License-Identifier: AGPL-3.0-only
// Players, creatures and projectiles beyond the build limits, stacks of a
// player who leaves, and the lead of a creature that turns into another.
#include "saved_fixture.hpp"
#include <circuit/storage/world_directory.hpp>
#include "../storage/memory_fs.hpp"

namespace {
using namespace circuit::test;
using namespace circuit::test::saved;

std::size_t kinds(const WorldDump& state, DimensionId level, EntityKind kind) {
    return static_cast<std::size_t>(std::ranges::count(state.level(level).entities, kind, &Entity::kind));
}

Entity& actor(WorldDump& state, EntityKind kind, Vec3 at) {
    auto& e = state.level(DimensionId::overworld).entities.emplace_back(kind);
    e.position = at;
    e.assign_spawn_id({state.next_entity_id++});
    e.uuid = {77, e.id.value};
    e.seeded = true;
    e.own_random = LevelRandom(4411).state();
    e.last_tick = state.time;
    return e;
}

CIRCUIT_TEST("a player who dies beyond the build limits drops items and experience") {
    for (auto game : games) for (auto level : level_order) for (const double y : {318.7, 320., 1000., 5000., 100000., -65., -100.}) {
        Host h(game, level);
        h.step({near, PlayerMode{user, 0}});
        auto state = h.step({SetPlayerSlot{user, 36, {items::dirt, 5}}, SetPlayerSlot{user, 5, {items::iron_helmet, 1}},
                             ChangeExperience{user, 10, true, true}});
        const Vec3 feet{8.5, y, 2.5};
        state = h.step({PlayerDeath{user, {feet.x, feet.y + 1.32, feet.z}},
                              LoseExperience{user, feet, true}});
        const auto faults = of_kind(h.strict->events(), TraceKind::command_rejected);
        require(faults.empty(), std::format("{} refusals at {}, first of {} for {}", faults.size(), y,
                                            faults.empty() ? 0 : faults.front().a, faults.empty() ? 0 : faults.front().b));
        h.save(state);
        // 64 blocks below the floor entities go on their first turn.
        const double bottom = h.bundle.shape(level).min_y - 64;
        require(kinds(state, level, EntityKind::item) == (feet.y + 1.32 < bottom ? 0 : 2) &&
                (kinds(state, level, EntityKind::experience_orb) > 0) == (feet.y >= bottom),
                std::format("{} items and {} orbs at {}", kinds(state, level, EntityKind::item),
                            kinds(state, level, EntityKind::experience_orb), y));
        for (int i = 0; i < 3; ++i) state = h.saved_step();
    }
}

CIRCUIT_TEST("earlier rules still lose the items of a death below the world") {
    dispenser::Rack h("java-1.21.8", DimensionId::overworld, player_rules);
    h.step({near, SetPlayerSlot{user, 36, {items::dirt, 5}}});
    const auto state = h.step({PlayerDeath{user, {8.5, -98.68, 2.5}}});
    require(state.overworld().entities.empty(), "nothing drops");
}

CIRCUIT_TEST("the stacks of a player who leaves in a column that is not loaded stay with the player") {
    constexpr Vec3 far{4000.5, 70, 8.5};
    for (auto game : games) for (const bool loaded : {false, true}) {
        Host h(game, DimensionId::overworld);
        h.step({near, PlayerMode{user, 0}, SetPlayerSlot{user, 36, {items::dirt, 5}}});
        auto state = h.step({ContainerClick{user, std::nullopt, 36, 0, 0, false, {}, {}}});
        require(state.players.at(0).cursor == ItemStack{items::dirt, 5}, "on the cursor");
        if (loaded) h.step({ticket(9, chunk_of(block_of(far)), 1)});
        state = h.step({PlayerTransport{user, PlayerTransport::Mode::teleport, far},
                        CloseContainer{user, far, {0, .2, 0}, true}});
        require(state.players.at(0).cursor.empty() && kinds(state, DimensionId::overworld, EntityKind::item) == loaded &&
                state.players.at(0).slots[36] == (loaded ? ItemStack{} : ItemStack{items::dirt, 5}), "thrown or kept");
        const disk::Checkpoint c{std::string(h.bundle.id), std::string(portal_rules), 23, state, {}};
        MemoryFilesystem fs;
        const disk::Path root{"/left"};
        const auto written = disk::WorldDirectory(fs, root, c.bundle_id, c.rules_id, state.entity_namespace).checkpoint_columns(c);
        require(written.has_value(), written ? "" : "unsaved columns: " + written.error());
        auto image = fs.crashed();
        const auto back = disk::WorldDirectory(image, root, c.bundle_id, c.rules_id, state.entity_namespace).recover().value().value();
        require(back.checkpoint == c, "the saved world");
    }
}

CIRCUIT_TEST("projectiles that climb past the entity heights can be saved on every tick") {
    for (auto game : games) {
        Host h(game, DimensionId::overworld);
        const double top = 320. + 4096.;
        auto state = h.step({SummonEntity{"minecraft:arrow", {8.5, 70, 8.5}, {}}, SummonEntity{"minecraft:snowball", {4.5, 70, 8.5}, {}}});
        for (auto& e : state.level(DimensionId::overworld).entities) {
            e.position.y = top - 100;
            e.velocity = {0, 64, 0};
        }
        h.open(state);
        double highest{};
        bool fell{};
        for (int i = 0; i < 1200 && !fell; ++i) {
            state = h.step();
            const auto& e = state.overworld().entities.front();
            if (e.position.y >= top - 1 || !(i % 100)) h.save(state);
            highest = std::max(highest, e.position.y);
            fell = e.position.y < top - 200;
        }
        require(highest >= top - 1 && highest < top && fell && state.overworld().entities.size() == 2, "both wait at the top and fall again");
        // A charge without gravity or drag never comes back.
        state = h.step({ticket(7, {}, 1)});
        auto& charge = actor(state, EntityKind::wind_charge, {8.5, top - 40, 8.5});
        charge.velocity = {0, 20, 0};
        charge.fireball().launched = charge.fireball().left_owner = true;
        h.open(state);
        for (int i = 0; i < 4; ++i) state = h.saved_step();
        require(!born(state, DimensionId::overworld, EntityKind::wind_charge), "the charge is gone");
    }
}

CIRCUIT_TEST("a creature beyond the build limits can be used") {
    for (auto game : games) for (const double y : {100., 320., 330., -66., -80.}) {
        Host h(game, DimensionId::overworld);
        auto state = h.step({PlayerPresence{user, {8.5, y, 2.5}}, PlayerMode{user, 0}, SetPlayerSlot{user, 36, {items::bucket, 1}},
                             SetGameRule{"doMobSpawning", 0}});
        auto& cow = actor(state, EntityKind::cow, {8.5, y, 4.5});
        cow.animal().activity.origin = animal::BreedOrigin::mobile;
        AnimalTraits traits;
        traits.mobile = true;
        // Below the floor a saved animal always falls.
        traits.floating = cow.animal().no_gravity = y > 0;
        require(cow.set_animal_traits(traits), "a floating cow");
        const auto id = cow.id;
        h.open(state);
        state = h.step({PlayerUseAnimal{user, id, 0, true}});
        require(!h.refused() && state.players.at(0).slots[36].item == items::milk_bucket,
                std::format("milk at {}, {} refusals", y, h.refused()));
        h.save(state);
    }
}
} // namespace
