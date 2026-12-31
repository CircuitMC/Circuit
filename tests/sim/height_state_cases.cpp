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

// As on both official servers (tools/probe items/stack_ownership).
CIRCUIT_TEST("the stacks of a player who leaves in a column that is not loaded drop there") {
    constexpr Vec3 far{4000.5, 70, 8.5};
    for (auto game : games) for (const bool loaded : {false, true}) {
        Host h(game, DimensionId::overworld);
        h.step({near, PlayerMode{user, 0}, SetPlayerSlot{user, 36, {items::dirt, 5}}});
        auto state = h.step({ContainerClick{user, std::nullopt, 36, 0, 0, false, {}, {}}});
        require(state.players.at(0).cursor == ItemStack{items::dirt, 5}, "on the cursor");
        if (loaded) h.step({ticket(9, chunk_of(block_of(far)), 1)});
        state = h.step({PlayerTransport{user, PlayerTransport::Mode::teleport, far},
                        CloseContainer{user, far, {0, .2, 0}, true}});
        require(state.players.at(0).cursor.empty() && kinds(state, DimensionId::overworld, EntityKind::item) == 1 &&
                state.players.at(0).slots[36].empty(), "thrown, not kept as well");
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

CIRCUIT_TEST("a creature that turns into another one keeps its lead") {
    using enum EntityKind;
    struct Change { EntityKind from, to; int leads; };
    // Observed on both official servers: these conversions also drop a lead.
    constexpr std::array changes{Change{pig, zombified_piglin, 0}, Change{hoglin, zoglin, 0}, Change{piglin, zombified_piglin, 0},
                                 Change{tadpole, frog, 0}, Change{zombie, drowned, 1}, Change{husk, zombie, 1},
                                 Change{skeleton, stray, 1}, Change{zombie_villager, villager, 1}};
    constexpr BlockPos post{5, 64, 8};
    for (auto game : games) for (const auto change : changes) {
        Host h(game, DimensionId::overworld);
        const auto name = entity_kind_name(change.from);
        std::vector<CommandBody> field{SetDifficulty{2}, SetDayTime{18000}, SetGameRule{"doMobSpawning", 0}, SetGameRule{"doFireTick", 0},
                                       place(post, h.part("oak_fence"))};
        for (int x = 4; x <= 10; ++x) for (int z = 6; z <= 10; ++z) field.push_back(place({x, 63, z}, blocks::stone()));
        if (change.from == skeleton) field.push_back(place({8, 64, 8}, h.part("powder_snow")));
        auto state = h.step(std::move(field));
        if (change.from == zombie_villager) {
            SpawnResident infected;
            infected.position = {8.5, 64, 8.5};
            infected.infected = infected.persistent = true;
            infected.curing = 2;
            infected.healer = user;
            state = h.step({infected});
        } else {
            auto& e = actor(state, change.from, {8.5, 64, 8.5});
            if (change.from == pig) {
                e.animal().activity.origin = animal::BreedOrigin::walking_flock;
                AnimalTraits traits;
                traits.mobile = true;
                require(e.set_animal_traits(traits), "a walking pig");
            } else if (e.undead_family()) {
                e.undead().persistent = true;
                if (change.from == skeleton) {
                    e.skeleton().in_snow_time = 140;
                    e.skeleton().conversion_time = 0;
                } else {
                    e.zombie().in_water_time = 600;
                    e.zombie().conversion_time = 0;
                }
            } else {
                e.mob().persistent = true;
                auto& p = e.mob().edit_equipped().profile;
                if (change.from == tadpole) p.age = 23998;
                else p.data = NetherData{.overworld = 299};
            }
        }
        auto& tied = state.level(DimensionId::overworld).entities.back();
        const Leash link{.fence = post};
        require(tied.kind == change.from && tied.set_leash(link), std::format("a {} on a lead", name));
        h.open(state);
        if (change.from == pig) state = h.step({SummonEntity{"minecraft:lightning_bolt", {8.5, 64, 8.5}, {}}});
        const Entity* next{};
        for (int i = 0; i < 12 && !(next = born(state, DimensionId::overworld, change.to)); ++i) state = h.step();
        require(next && next->leash() && next->leash()->fence == post, std::format("a {} becomes a {} on the lead", name, entity_kind_name(change.to)));
        const auto leads = std::ranges::count_if(state.overworld().entities, [](const Entity& e) {
            return e.kind == item && e.item().stack.item == items::lead;
        });
        require(leads == change.leads, std::format("{} leads from a {}", leads, name));
        h.save(state);
        for (int i = 0; i < 3; ++i) state = h.step();
        h.save(state);
    }
}

CIRCUIT_TEST("what a converting creature held lets go with a lead") {
    using enum EntityKind;
    struct Change { EntityKind from, to; };
    // Observed on both official servers, for the villager and the pig too.
    constexpr std::array changes{Change{pig, zombified_piglin}, Change{hoglin, zoglin}, Change{piglin, zombified_piglin}, Change{tadpole, frog},
                                 Change{zombie, drowned}, Change{zombie_villager, villager}, Change{mooshroom, cow}};
    for (auto game : games) for (const auto change : changes) for (const bool drops : {true, false}) {
        if (change.from == mooshroom && std::string_view(game) == "java-1.21.8") continue; // The first use cuts the lead.
        Host h(game, DimensionId::overworld);
        const auto what = std::format("{} on {}, drops {}", entity_kind_name(change.from), game, drops);
        std::vector<CommandBody> field{near, PlayerMode{user, 0}, SetDifficulty{2}, SetDayTime{18000}, SetGameRule{"doMobSpawning", 0},
                                       SetGameRule{"doFireTick", 0}, SetGameRule{"doEntityDrops", drops}, SetPlayerSlot{user, 36, {items::shears, 1}}};
        for (int x = 1; x <= 15; ++x) for (int z = 1; z <= 10; ++z) field.push_back(place({x, 63, z}, blocks::stone()));
        auto state = h.step(std::move(field));
        // Out of reach of the bolt that would burn the lead.
        constexpr Vec3 site{8.5, 64, 4.5}, away_from{14.5, 64, 8.5};
        if (change.from == zombie_villager) {
            SpawnResident infected;
            infected.position = site;
            infected.infected = infected.persistent = true;
            infected.curing = 6;
            infected.healer = user;
            state = h.step({infected});
        } else {
            auto& e = actor(state, change.from, site);
            if (change.from == pig) {
                e.animal().activity.origin = animal::BreedOrigin::walking_flock;
                AnimalTraits traits;
                traits.mobile = true;
                require(e.set_animal_traits(traits), "a walking pig");
            } else if (e.undead_family()) {
                e.undead().persistent = true;
                e.zombie().in_water_time = 600;
                e.zombie().conversion_time = 4;
            } else {
                e.mob().persistent = true;
                auto& p = e.mob().edit_equipped().profile;
                if (change.from == tadpole) p.age = 23996;
                else if (change.from != mooshroom) p.data = NetherData{.overworld = 297};
            }
        }
        const auto holder = state.overworld().entities.back();
        auto& tied = actor(state, zombie, away_from);
        tied.undead().persistent = tied.undead().no_ai = true;
        const auto held = tied.id;
        require(holder.kind == change.from && tied.set_leash(Leash{.holder = holder.uuid}), "a held zombie");
        h.open(state);
        state = h.step();
        const auto link = [&] { return std::ranges::find(state.overworld().entities, held, &Entity::id)->leash(); };
        require(link() && !link()->missing, "held before: " + what);
        if (change.from == pig) state = h.step({SummonEntity{"minecraft:lightning_bolt", {site.x - 1.5, site.y, site.z}, {}}});
        if (change.from == mooshroom) state = h.step({PlayerUseAnimal{user, holder.id, 0, true}});
        int turns{};
        for (; turns < 14 && std::ranges::contains(state.overworld().entities, holder.id, &Entity::id); ++turns) state = h.step();
        require(born(state, DimensionId::overworld, change.to) || change.from == zombie, "it has changed: " + what);
        h.save(state);
        for (int i = 0; i < 2; ++i) state = h.saved_step();
        const auto leads = std::ranges::count_if(state.overworld().entities, [](const Entity& e) {
            return e.kind == item && e.item().stack.item == items::lead;
        });
        require(!link() && leads == drops, std::format("{} leads, {} from {}", leads, link() ? "still tied" : "free", what));
    }
}

CIRCUIT_TEST("a mob waits for the player who took its lead to another level") {
    // Observed on both official servers, there with 130 ticks.
    for (auto game : games) for (const bool far : {false, true}) {
        Host h(game, DimensionId::overworld);
        auto state = h.step({near, PlayerMode{user, 0}, SetDifficulty{2}, SetGameRule{"doMobSpawning", 0}, SetDayTime{18000}, place({8, 63, 5}, blocks::stone())});
        auto& tied = actor(state, EntityKind::zombie, {8.5, 64, 5.5});
        tied.undead().persistent = tied.undead().no_ai = true;
        require(tied.set_leash(Leash{.holder = {user.hi, user.lo}}), "a zombie on the player's lead");
        const auto id = tied.id;
        h.open(state);
        const auto move = [&](DimensionId to, Vec3 at) {
            const auto list = h.admit({PlayerTransport{user, PlayerTransport::Mode::teleport, at}}, [to](auto) { return to; });
            h.strict->advance(list);
            h.oracle->advance(list);
            require(!h.refused(), "the player moves");
            return h.strict->dump();
        };
        const auto link = [&] {
            const auto& all = state.overworld().entities;
            const auto it = std::ranges::find(all, id, &Entity::id);
            require(it != all.end(), std::format("the zombie is there at {}, {} others", state.time, all.size()));
            return it->leash();
        };
        h.step({ticket(5, chunk_of({8, 64, 5}), 1)});
        state = move(DimensionId::the_nether, {8.5, 100, 2.5});
        h.save(state);
        for (int i = 0; i < 130; ++i) state = h.step();
        require(link() && !link()->missing, "it waits");
        h.save(state);
        state = move(DimensionId::overworld, far ? Vec3{8.5, 64, -30.5} : near.position);
        for (int i = 0; i < 5; ++i) state = h.saved_step();
        require((link() != nullptr) == !far && kinds(state, DimensionId::overworld, EntityKind::item) == far, "tied, or torn when it is too far");
    }
}

CIRCUIT_TEST("a cow that was a mooshroom on a lead stays on it") {
    constexpr BlockPos post{6, 64, 5};
    Host h("java-1.21.4", DimensionId::overworld); // 1.21.8 cuts the lead with the first use
    auto state = h.step({near, PlayerMode{user, 0}, place({8, 63, 4}, blocks::stone()), place(post, h.part("oak_fence")),
                         SetPlayerSlot{user, 36, {items::shears, 1}}});
    auto& body = actor(state, EntityKind::mooshroom, {8.5, 64, 4.5});
    body.mob().persistent = true;
    require(body.set_leash(Leash{.fence = post}), "a mooshroom on a lead");
    const auto id = body.id;
    h.open(state);
    state = h.step({PlayerUseAnimal{user, id, 0, true}});
    const auto* cow = born(state, DimensionId::overworld, EntityKind::cow);
    require(!h.refused() && cow && cow->leash() && cow->leash()->fence == post, "a cow on the same lead");
    h.save(state);
}

CIRCUIT_TEST("caged wolves and striders follow the floor and the space of their species") {
    struct Site { const char* floor; const char* cell; int light; bool wolf, strider; };
    // Recorded on both official servers.
    constexpr std::array sites{Site{"grass_block", "air", 0, false, true}, Site{"grass_block", "light", 8, false, false},
                               Site{"grass_block", "light", 9, true, false}, Site{"podzol", "light", 9, true, false},
                               Site{"coarse_dirt", "light", 9, true, false}, Site{"snow_block", "light", 9, true, false},
                               Site{"dirt", "light", 15, false, false}, Site{"mycelium", "light", 15, false, false},
                               Site{"stone", "light", 15, false, false}, Site{"glowstone", "air", 0, false, true},
                               Site{"stone", "lava", 0, false, true}, Site{"stone", "water", 0, false, true}};
    for (auto game : games) for (const auto& site : sites) for (const bool wolf : {true, false}) {
        Host h(game, DimensionId::the_nether); // without a sky, so that only blocks shine
        const auto kind = wolf ? EntityKind::wolf : EntityKind::strider;
        // Blocks with rules of their own have no plain registry state.
        const auto block = [&](std::string_view name) {
            return name == "air" ? blocks::air() : name == "stone" ? blocks::stone() : name == "water" ? blocks::water_source() :
                   name == "lava" ? lava_source() : h.part(name);
        };
        auto cell = block(site.cell);
        if (site.light) cell = registry_block("light", {{"level", std::to_string(site.light)}, {"waterlogged", "false"}});
        h.prepare();
        std::vector<CommandBody> field{near};
        for (int x = 1; x <= 15; ++x) for (int z = 1; z <= 15; ++z) {
            field.push_back(place({x, 63, z}, block(site.floor)));
            const std::string_view fill(site.cell);
            const int top = fill == "air" ? 63 : fill == "lava" ? 64 : fill == "water" ? 66 : 68;
            for (int y = 64; y <= top; ++y)
                if (BlockPos{x, y, z} != cage) field.push_back(place({x, y, z}, cell));
        }
        h.step(std::move(field));
        require(!h.refused(), std::format("a field of {} and {}", site.floor, site.cell));
        for (int i = 0; i < 3; ++i) h.step({near});
        auto state = h.step({near, h.spawner(kind)});
        for (int i = 0; i < 90 && !born(state, h.level, kind); ++i) state = h.step({near});
        require((born(state, h.level, kind) != nullptr) == (wolf ? site.wolf : site.strider),
                std::format("{} on {} in {} {}", entity_kind_name(kind), site.floor, site.cell, site.light));
    }
}
} // namespace
