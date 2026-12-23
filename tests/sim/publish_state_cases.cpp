// SPDX-License-Identifier: AGPL-3.0-only
// Mobs, the shooters of projectiles, structure records and scores under the
// same rule as every other state: a tick reports exactly what it changed,
// and a change without its mark is caught.
#include "../../src/runtime/strict_world.hpp"
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/runtime/strict.hpp>
#include <algorithm>
#include <format>
#include <map>
#include <random>
#include <string>

namespace {
using namespace circuit::test;
using circuit::runtime::changes_between;
using circuit::runtime::persistence_between;
using circuit::runtime::detail::ColumnStore;
using circuit::runtime::detail::Published;
using circuit::runtime::detail::StrictWorld;
constexpr auto surface = DimensionId::overworld;
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};
constexpr PlayerKey observer{41, 808};

template <class F>
bool refused(F operation) {
    try { operation(); }
    catch (const std::logic_error& e) { return std::string_view(e.what()).contains("missed dirty mark"); }
    return false;
}

// One column with a frozen mob of each kind of state record, and the
// projectiles that keep a shooter's UUID.
WorldDump populated(const VersionBundle& bundle, bool loaded) {
    WorldDump state;
    state.entity_namespace = circuit::entity::Uuid{155, 280};
    state.next_entity_id = 1;
    auto run = circuit::oracle::oracle_engine_factory()(bundle, 3, {}, &state);
    Admissions admit;
    run->advance(admit({ticket(1, {0, 0}, 0), SetGameRule{"doMobSpawning", 0}, SetDifficulty{2}}));
    SpawnZombie zombie;
    zombie.position = {3.5, 70, 3.5};
    zombie.no_ai = zombie.no_gravity = zombie.persistent = zombie.can_pick_up_loot = true;
    SpawnGroundMob enderman;
    enderman.species = GroundSpecies::enderman;
    enderman.position = {8.5, 70, 8.5};
    enderman.health = 40.f;
    enderman.no_ai = enderman.no_gravity = enderman.persistent = true;
    run->advance(admit({zombie, enderman}));
    if (!loaded) run->advance(admit({RemoveTicket{1}}));
    state = run->dump();
    require(state.level(surface).entities.size() == 2, "two mobs");
    Entity trident(EntityKind::trident);
    trident.id = {state.next_entity_id++};
    trident.uuid = {9, 1};
    trident.position = {12.5, 70, 12.5};
    trident.seeded = true;
    trident.last_tick = state.time;
    trident.trident().mob_owner = {9, 2};
    state.level(surface).entities.push_back(trident);
    canonicalize(state);
    return state;
}

CIRCUIT_TEST("a mob or shooter changed without its dirty mark is caught, down to the sign of a zero") {
    const auto& bundle = **BundleRegistry::select_for_replay("java-1.21.8", portal_rules);
    const auto of = [](ColumnStore::Payload& data, EntityKind kind) -> Entity& {
        return **std::ranges::find(data.entities, kind, [](const auto& e) { return e->kind; });
    };
    struct Edit {
        const char* name;
        void (*apply)(Entity&);
        EntityKind kind;
        bool visible; // the change feed compares numbers, a checkpoint compares bits
    };
    const Edit edits[] = {
        {"health", [](Entity& e) { e.undead().health -= 1; }, EntityKind::zombie, true},
        {"section order", [](Entity& e) { e.undead().set_arrival(17); }, EntityKind::zombie, true},
        {"roaming", [](Entity& e) { require(e.set_ground_roam(GroundRoam{{1, 70, 1}, 0, 2}), "roam"); }, EntityKind::zombie, true},
        {"attack target", [](Entity& e) { e.undead().activity.target = observer; }, EntityKind::zombie, true},
        {"leash", [](Entity& e) { require(e.set_leash(Leash{{5, 6}}), "leash"); }, EntityKind::zombie, true},
        {"zombie pitch", [](Entity& e) { e.undead().pitch = -e.undead().pitch; }, EntityKind::zombie, false},
        {"carried block", [](Entity& e) { e.mob().enderman.carried = blocks::stone(); }, EntityKind::enderman, true},
        {"victim", [](Entity& e) { e.mob().victim = {3, 4}; }, EntityKind::enderman, true},
        {"enderman pitch", [](Entity& e) { e.mob().pitch = -e.mob().pitch; }, EntityKind::enderman, false},
        {"shooter", [](Entity& e) { e.trident().mob_owner = {9, 3}; }, EntityKind::trident, true},
        {"trident yaw", [](Entity& e) { e.trident().yaw = -e.trident().yaw; }, EntityKind::trident, false},
    };
    for (const bool loaded : {true, false}) {
        const auto before = populated(bundle, loaded);
        for (const auto& edit : edits) {
            const auto run = [&](bool audit, bool mark) {
                ColumnStore store(bundle.shape(surface), before.level(surface));
                store.track(before.time, audit);
                if (mark) store.touch({0, 0});
                edit.apply(of(*store.payload({0, 0}), edit.kind));
                Published out;
                store.begin_tick();
                store.publish(before.time, out);
                auto after = before;
                after.level(surface) = {};
                store.append_to(after.level(surface), before.time);
                canonicalize(after);
                const auto feed = changes_between(before, after);
                const auto dirty = persistence_between(before, after);
                require(dirty.columns.size() == 1 && feed.entities.empty() != edit.visible,
                        std::string("the full projection sees the edit: ") + edit.name);
                return out.dirty.columns == dirty.columns && out.feed.entities == feed.entities;
            };
            require(run(true, true) && run(false, true), std::string("a marked edit is published: ") + edit.name);
            require(!run(false, false), std::string("an unmarked edit differs: ") + edit.name);
            require(refused([&] { (void)run(true, false); }), std::string("the audit refuses: ") + edit.name);
        }
    }
}

CIRCUIT_TEST("a tick reports the shooters it removed and added once per projectile") {
    const auto& bundle = **BundleRegistry::select_for_replay("java-1.21.8", portal_rules);
    const auto before = populated(bundle, true);
    ColumnStore store(bundle.shape(surface), before.level(surface));
    store.track(before.time, true);
    store.touch({0, 0});
    auto& entities = store.payload({0, 0})->entities;
    const auto it = std::ranges::find(entities, EntityKind::trident, [](const auto& e) { return e->kind; });
    (*it)->trident().mob_owner = {9, 3};
    Published out;
    store.begin_tick();
    store.publish(before.time, out);
    using circuit::entity::Uuid;
    require(out.gone.mobs == std::vector{Uuid{9, 2}} && out.found.mobs == std::vector{Uuid{9, 3}} &&
            out.gone.players.empty() && out.found.players.empty(), "one shooter for another");
}

// Night with natural spawning around one survival player, summoned mobs,
// boats, scores of entities and of the player, and columns that come and go.
CIRCUIT_TEST("published ticks equal the full projections across mobs, shooters, vehicles and scores") {
    using M = ScoreMutation;
    std::map<EntityKind, std::size_t> kinds;
    std::size_t releases = 0, scored = 0, shooters = 0, riders = 0, returns = 0, silent = 0;
    for (auto version : versions) for (const std::uint32_t round : {1u, 2u}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        std::mt19937 random(round);
        const auto pick = [&](int n) { return static_cast<int>(random() % static_cast<unsigned>(n)); };
        circuit::runtime::EngineOptions options;
        options.overworld_floor_y = -64;
        options.overworld_spawn = {0, -64, 0};
        if (round == 2) options.chunk_lifecycle = circuit::runtime::ChunkLifecycle::live;
        WorldDump before;
        before.entity_namespace = circuit::entity::Uuid{155, 280};
        before.next_entity_id = 1;
        before.spawn_monsters = true;
        std::unique_ptr<circuit::runtime::Engine> strict, oracle;
        const auto open = [&] {
            strict = circuit::runtime::strict_engine_factory()(bundle, 41, options, &before);
            oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, options, &before);
        };
        open();
        before = strict->dump();
        Admissions admit;
        const auto spot = [&](double y = -63) { return Vec3{pick(48) - 15.5, y, pick(16) + .5}; };
        for (int tick = 0; tick < 200; ++tick) {
            std::vector<CommandBody> bodies;
            if (!tick)
                append(bodies, {ticket(1, {0, 0}, 1), SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doDaylightCycle", 0},
                                SetGameRule{"doWeatherCycle", 0}, SetDayTime{18000}, SetDifficulty{2},
                                PlayerPresence{observer, {.5, -63, .5}}, PlayerMode{observer, 0},
                                M{M::Create{"kills", ""}}, M{M::Create{"life", "", "health"}},
                                SetCommandBlocks{true}});
            if (tick % 50 == 25) bodies.push_back(RemoveTicket{1});
            if (tick % 50 == 30) bodies.push_back(ticket(1, {0, 0}, 1));
            const auto& there = before.level(surface).entities;
            if (tick && tick % 50 < 25) {
                switch (pick(8)) {
                case 0: { SpawnZombie s; s.position = spot(); s.natural = true; s.drowned = pick(2); bodies.push_back(s); break; }
                case 1: { SpawnSkeleton s; s.position = spot(); s.natural = true; bodies.push_back(s); break; }
                case 2: {
                    SpawnGroundMob s;
                    s.species = pick(2) ? GroundSpecies::witch : GroundSpecies::silverfish;
                    s.health = ground_max_health(s.species, 0);
                    s.position = spot();
                    bodies.push_back(s);
                    break;
                }
                case 3: { SpawnSpider s; s.position = spot(); s.natural = true; bodies.push_back(s); break; }
                case 4: { SummonEntity s; s.type = "minecraft:oak_boat"; s.position = spot(); bodies.push_back(s); break; }
                case 5: { SpawnResident s; s.position = spot(); s.natural = true; bodies.push_back(s); break; }
                default: break;
                }
                if (!there.empty() && pick(3) == 0) {
                    const auto& e = there[static_cast<std::size_t>(pick(static_cast<int>(there.size())))];
                    bodies.push_back(M{M::Set{{e.uuid.text(), "kills"}, pick(9)}});
                    if (pick(2)) bodies.push_back(RemoveEntity{e.id});
                }
                if (pick(12) == 0) bodies.push_back(SetWorldSpawn{{pick(30), -63, 3}, 0.f});
                if (pick(6) == 0) bodies.push_back(PlayerPresence{observer, spot()});
                if (pick(6) == 0) bodies.push_back(place({pick(16), -63 + pick(2), pick(16)}, pick(2) ? blocks::stone() : blocks::air()));
            }
            // A player on the death screen ends the hunt; keep them alive.
            if (tick % 10 == 9) bodies.push_back(PlayerEffect{observer, 10, 9, 200});
            const auto commands = admit(std::move(bodies));
            strict->advance(commands);
            oracle->advance(commands);
            const auto after = strict->dump();
            require(after == oracle->dump(), "state: " + first_difference(after, oracle->dump()));
            require(strict->trace() == oracle->trace(), "trace");
            require(strict->changes() == changes_between(before, after) && strict->changes() == oracle->changes(), "change feed");
            require(strict->persistence() == persistence_between(before, after) &&
                    strict->persistence() == oracle->persistence(), "persistence marks");
            require(std::ranges::equal(strict->score_releases(), oracle->score_releases()) &&
                    strict->score_snapshot() == after.scores, "scores");
            releases += strict->score_releases().size();
            scored += after.scores != before.scores;
            silent += !strict->changes().world && strict->persistence().world;
            returns += of_kind(strict->trace(), TraceKind::entity_loaded).size();
            for (const auto& e : after.level(surface).entities) {
                ++kinds[e.kind];
                shooters += e.kind == EntityKind::arrow && e.arrow().shot && e.arrow().shot->mob_owner() != circuit::entity::Uuid{};
                shooters += e.kind == EntityKind::splash && e.splash().mob_owner() != circuit::entity::Uuid{};
                riders += e.is_vehicle() && e.vehicle_ride().read().seats[0].creature.value != 0;
            }
            before = after;
            if (tick % 70 == 69) {
                open();
                require(strict->dump() == before, "restart");
            }
        }
    }
    std::string seen;
    for (const auto& [kind, count] : kinds) seen += std::to_string(std::to_underlying(kind)) + "x" + std::to_string(count) + " ";
    require(kinds.size() >= 9 && releases && scored && shooters && riders && returns,
            "the run meets every kind of state: " + seen + std::format("releases {} scored {} shooters {} riders {} returns {} silent {}",
                                                                      releases, scored, shooters, riders, returns, silent));
}
} // namespace
