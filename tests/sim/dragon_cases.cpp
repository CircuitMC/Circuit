// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "transit.hpp"
#include <circuit/contracts/container_use.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <algorithm>
#include <array>
#include <cmath>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
constexpr PlayerKey owner{27, 9};
constexpr auto end = DimensionId::the_end;
constexpr auto surface = DimensionId::overworld;
constexpr std::array games{"java-1.21.4", "java-1.21.8"};

struct Arena {
    const VersionBundle& bundle;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;

    explicit Arena(std::string_view release) : bundle(**BundleRegistry::select_for_replay(release, portal_rules)) {
        WorldDump world;
        world.entity_namespace = circuit::entity::Uuid{16, 77};
        world.next_entity_id = 1;
        open(world);
        step({SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doMobSpawning", 0},
              SetGameRule{"mobGriefing", 0}, SetDifficulty{2}, ticket(21, {0, 0}, 1)}, surface);
    }
    void open(const WorldDump& world) {
        strict = rt::strict_engine_factory()(bundle, 0, {}, &world);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 0, {}, &world);
        require(strict->dump() == oracle->dump(), "the arena and its actors survive recovery");
    }
    WorldDump step(std::vector<CommandBody> input = {}, DimensionId level = end) {
        auto actions = admit(std::move(input), [=](auto) { return level; });
        strict->advance(actions);
        oracle->advance(actions);
        auto world = strict->dump();
        const auto expected = oracle->dump();
        require(world == expected && digest(world) == digest(expected) && strict->trace() == oracle->trace() &&
                strict->events() == oracle->events() && strict->changes() == oracle->changes() &&
                strict->persistence() == oracle->persistence(), "same fight, entity order, sounds and dirty columns");
        return world;
    }
    WorldDump arrive() {
        auto cold = step({ticket(29, {}, 1)});
        require(!cold.end_fight, "a forced column by itself does not summon a dragon");
        constexpr Vec3 feet{1.5, 66, 1.5};
        auto state = step({place({0, 62, 0}, blocks::stone()), PlayerPresence{owner, feet}, PlayerMode{owner, 1}});
        for (int i = 0; i < 22 && (!state.end_fight || state.end_fight->needs_scan); ++i) state = step();
        require(state.end_fight && state.end_fight->dragon && !state.end_fight->killed &&
                state.end_fight->portal == BlockPos{0, 62, 0} && state.end_fight->gateways.size() == 20,
                "first audience creates an inactive fountain at the central surface");
        require(std::ranges::count(state.level(end).entities, EntityKind::ender_dragon, &Entity::kind) == 1,
                "only one fight owner");
        return state;
    }
};

Entity& add(WorldDump& world, EntityKind kind, Vec3 at) {
    auto& e = world.level(surface).entities.emplace_back(kind);
    e.position = at;
    e.assign_spawn_id({world.next_entity_id++});
    e.uuid = {34, e.id.value};
    e.seeded = true;
    e.own_random = LevelRandom(77).state();
    return e;
}

CIRCUIT_TEST("a dragon summoned inside a Nether portal stays in the Overworld") {
    // Both ender_dragon rows of tests/fixtures/travel/nether_arrivals.txt.
    for (auto game : games) {
        transit::Transit trial(game);
        transit::ignite(trial, transit::lower, {{64, 64, 0}, Direction::east, 3, 4}, 11);
        transit::ignite(trial, surface, {{512, 64, 0}, Direction::east, 2, 3}, 12);
        SummonEntity summon{"minecraft:ender_dragon", {512.9, 64.25, .4}, {}};
        summon.dragon.emplace().no_ai = true;
        summon.dragon->yaw = 33.f;
        const auto first = trial.advance(trial.admit({summon}));
        const auto& actors = first.overworld().entities;
        const auto dragon = std::ranges::find(actors, EntityKind::ender_dragon, &Entity::kind);
        require(dragon != actors.end(), "the dragon is in the opening");
        trial.open(first);
        trial.advance({});
        const auto after = trial.advance({});
        require(std::ranges::contains(after.overworld().entities, dragon->uuid, &Entity::uuid) &&
                !std::ranges::contains(after.level(transit::lower).entities, dragon->uuid, &Entity::uuid),
                "the dragon never arrives");
    }
}

CIRCUIT_TEST("the parent id does not attack a dragon and the eight part ids have distinct damage") {
    for (auto game : games) {
        Arena arena(game);
        SummonEntity dragon{"minecraft:ender_dragon", {.5, 64., 2.5}, {}};
        dragon.dragon.emplace();
        const auto sword = items::by_name("minecraft:diamond_sword").value();
        const auto scene = arena.step({PlayerPresence{owner, {.5, 64, -5}}, PlayerMode{owner, 1},
                                       SetPlayerSlot{owner, 36, {sword, 1}}, dragon}, surface);
        const auto& target = scene.overworld().entities.at(0);
        require(target.kind == EntityKind::ender_dragon && target.dragon().health == 200.f, "summoned actor");
        constexpr std::array<Vec3, 8> feet{{{.5, 64, -5}, {.5, 64, -3}, {.5, 64, 1}, {.5, 64, 6},
                                             {.5, 64, 8}, {.5, 64, 10}, {5, 64, 2}, {-4, 64, 2}}};
        for (std::uint8_t i = 0; i <= 8; ++i) {
            arena.open(scene);
            const auto actor = i ? feet[i-1] : feet.front();
            const auto after = arena.step({PlayerPresence{owner, actor}, PlayerAttackAnimal{owner, target.id, 30, false, i}},
                                          surface);
            const auto hp = after.overworld().entities.at(0).dragon().health;
            require(hp == (!i ? 200.f : i == 1 ? 193.f : 197.25f),
                    "axial sword blows deal seven to the head and 2.75 to neck, body, tails and wings");
        }
        arena.open(scene);
        const auto ninth = arena.admit({PlayerAttackAnimal{owner, target.id, 30, false, 9}},
                                       [](std::size_t) { return surface; });
        for (auto* engine : {arena.strict.get(), arena.oracle.get()}) {
            bool refused{};
            try { engine->advance(ninth); } catch (const std::invalid_argument&) { refused = true; }
            require(refused && engine->dump() == scene, "a ninth part does not exist");
        }
        auto still = scene;
        still.level(surface).entities.at(0).dragon().no_ai = true;
        arena.open(still);
        const auto after = arena.step({PlayerAttackAnimal{owner, target.id, 30, false, 1}}, surface);
        require(after.overworld().entities.at(0).dragon().health == 200.f, "disabled AI leaves no active part");
    }
}

CIRCUIT_TEST("the same arrow is expended on a flying dragon and ignited and deflected on a perched one") {
    for (auto game : games) for (bool perched : {false, true}) {
        Arena arena(game);
        auto world = arena.step({PlayerPresence{owner, {.5, 64., -12}}, PlayerMode{owner, 1}}, surface);
        auto& dragon = add(world, EntityKind::ender_dragon, {.5, 64., 2.5});
        if (perched) dragon.dragon().phase = DragonPhase::scan;
        auto& shot = add(world, EntityKind::arrow, {.5, perched ? 63.35 : 64.35, -6.});
        shot.velocity.z = 3.;
        shot.arrow().shot = PlayerArrow{owner, true, false};
        arena.open(world);
        const auto after = arena.step({}, surface);
        const auto& actors = after.overworld().entities;
        if (perched) {
            require(actors.size() == 2 && actors[0].dragon().health == 200 && actors[1].arrow().fire == 19 &&
                    std::abs(actors[1].velocity.z + .297) < .000001, "the first reflected tick burns down from twenty");
        } else {
            require(actors.size() == 1 && actors[0].dragon().health == 197.5f &&
                    of_kind(arena.strict->events(), TraceKind::dragon_shooter).size() == 1,
                    "the axial arrow hits the neck, names its shooter and disappears");
        }
    }
}

CIRCUIT_TEST("a bottle samples only a reachable dragon cloud, including the waiting period") {
    for (auto game : games) for (bool creative : {false, true}) {
        Arena arena(game);
        auto world = arena.step({PlayerPresence{owner, {.5, 64., 2.5}},
            PlayerMode{owner, static_cast<std::uint8_t>(creative)}, SetPlayerSlot{owner, 36, {items::glass_bottle, 3}}}, surface);
        auto& dragon = add(world, EntityKind::ender_dragon, {.5, 94., 12.5});
        dragon.dragon().no_ai = true;
        const auto uuid = dragon.uuid;
        auto& cloud = add(world, EntityKind::area_effect_cloud, {4.81, 64., 2.5});
        cloud.area_cloud().dragon_mode = DragonCloud::perched;
        cloud.area_cloud().dragon_owner = uuid;
        cloud.area_cloud().radius = 2.f;
        const PlayerUseItem use{owner, 36, {}, 0, 0, creative ? 5. : 4.5, !creative, {}, true};
        arena.open(world);
        const auto miss = arena.step({use}, surface);
        require(miss.overworld().entities.at(1).area_cloud().radius == 2.f, "outside the expanded player box");
        cloud.position.x = 4.79;
        arena.open(world);
        const auto hit = arena.step({use}, surface);
        const auto breath = items::by_name("minecraft:dragon_breath").value();
        const auto& slots = hit.players.front().slots;
        const auto events = of_kind(arena.strict->events(), TraceKind::container_use);
        require(hit.overworld().entities.at(1).area_cloud().radius == 1.5f &&
                slots[36].count == (creative ? 3 : 2) && std::ranges::count(slots, breath, &ItemStack::item) == 1 &&
                events.size() == 1 && container_use_data(events[0])->action == ContainerUse::bottle_breath,
                "one bottle and one neutral sound, even when waiting");
    }
}

CIRCUIT_TEST("bottled dragon breath can be saved before the cloud's next turn") {
    for (auto game : games) {
        Arena arena(game);
        auto world = arena.step({PlayerPresence{owner, {.5, 64., 2.5}}, PlayerMode{owner, 0},
            SetPlayerSlot{owner, 36, {items::glass_bottle, 1}}}, surface);
        auto& dragon = add(world, EntityKind::ender_dragon, {.5, 94., 12.5});
        dragon.dragon().no_ai = true;
        const auto uuid = dragon.uuid;
        auto& cloud = add(world, EntityKind::area_effect_cloud, {-.5, 64., 2.5});
        auto& breath = cloud.area_cloud();
        breath.dragon_mode = DragonCloud::impact;
        breath.dragon_owner = uuid;
        breath.age = 20;
        breath.radius = 3.f + 4.f / 600.f - 5 * .5f;
        arena.open(world);
        // The player can reach across the edge of the ticking columns.
        const PlayerUseItem use{owner, 36, {}, 0, 0, 4.5, true, {}, true};
        const auto after = arena.step({RemoveTicket{21}, ticket(22, {}, 0), use}, surface);
        const auto* left = entity_in(after, cloud.id);
        require(left && left->area_cloud().age == 20 && left->area_cloud().radius == breath.radius - .5f &&
                after.players.front().slots[36].item == items::dragon_breath, "filled before expiry");
        const circuit::storage::Checkpoint point{game, std::string(portal_rules), 0, after, {}};
        const auto saved = circuit::storage::decode_checkpoint(circuit::storage::encode_checkpoint(point));
        require(saved && *saved == point, "the depleted cloud survives a checkpoint");
        arena.open(saved->state);
        require(!entity_in(arena.step({ticket(23, {}, 1)}, surface), cloud.id), "expires when it ticks again");
    }
}

CIRCUIT_TEST("the first End visit owns one boss, and the arena ticket expires without an audience") {
    for (auto game : games) {
        Arena arena(game);
        auto state = arena.arrive();
        const auto bar = arena.strict->dragon_bar();
        require(bar && bar == arena.oracle->dragon_bar() && bar->identity == *state.end_fight->dragon &&
                bar->progress == 1.f, "both tracking paths follow the saved dragon UUID");
        const auto uuid = bar->identity;
        arena.open(state);
        state = arena.step({PlayerPresence{owner, {1.5, 66, 1.5}, false, false}});
        for (int n = 0; n < 21; ++n) state = arena.step();
        require(std::ranges::none_of(state.tickets, [](const Ticket& t) { return t.type == TicketType::dragon; }) &&
                state.end_fight->dragon == uuid, "the central lease expires, the dragon record remains");
        const auto prior = *state.end_fight;
        arena.open(state);
        const auto idle = arena.step();
        require(idle.end_fight == prior, "empty arenas do not dirty fight metadata indefinitely");
    }
}

CIRCUIT_TEST("a suspended fight owner keeps its UUID even with another dragon at the fountain") {
    for (auto game : games) {
        Arena arena(game);
        const auto other = arena.arrive().level(end).entities.front().id;
        arena.step({ticket(30, {20, 0}, 1)});
        SummonEntity distant{"minecraft:ender_dragon", {320.5, 90., .5}, {}};
        distant.dragon.emplace().no_ai = true;
        distant.dragon->health = 80.f;
        auto saved = arena.step({distant});
        const auto& boss = saved.level(end).entities.at(1);
        saved.end_fight->dragon = boss.uuid;
        saved.end_fight->absent_ticks = 1199;
        for (bool alone : {false, true}) {
            arena.open(saved);
            std::vector<CommandBody> leave{RemoveTicket{30}};
            if (alone) leave.emplace_back(RemoveEntity{other});
            const auto away = arena.step(std::move(leave));
            require(away.end_fight->dragon == boss.uuid && !away.end_fight->killed &&
                    away.next_entity_id == saved.next_entity_id && !arena.strict->dragon_bar() &&
                    !arena.oracle->dragon_bar(), "neither adopt a different dragon nor spawn a replacement");
            arena.open(away);
            arena.step({ticket(30, {20, 0}, 1)});
            const auto back = arena.step();
            const auto bar = arena.strict->dragon_bar();
            require(bar && bar == arena.oracle->dragon_bar() && bar->identity == boss.uuid &&
                    bar->progress == .4f && !entity_in(back, boss.id), "the same boss returns under a new id");
        }
    }
}

CIRCUIT_TEST("the last two dragon XP awards survive hot recovery and only one gateway is consumed") {
    for (auto game : games) for (bool repeat : {false, true}) {
        Arena arena(game);
        auto state = arena.arrive();
        auto& end_world = state.level(end);
        auto& dragon = end_world.entities.front();
        dragon.dragon().health = 0;
        dragon.dragon().death_ticks = 199;
        state.end_fight->previously_killed = repeat;
        const auto last = state.end_fight->gateways.back();
        arena.open(state);
        const auto after = arena.step({SetGameRule{"doMobLoot", 1}});
        int value = 0;
        for (const auto& e : after.level(end).entities)
            if (e.kind == EntityKind::experience_orb) value += e.orb().experience * e.orb().orbs;
        const auto& fight = *after.end_fight;
        require(value == (repeat ? 140 : 3360) && fight.killed && fight.previously_killed &&
                fight.gateways.size() == 19 && std::ranges::find(fight.gateways, last) == fight.gateways.end() &&
                !arena.strict->dragon_bar(), "eight percent and a fifth, portal and gateway");
        arena.open(state);
        require(arena.step({SetGameRule{"doMobLoot", 1}}) == after, "identical last tick after recovery");
    }
}

std::vector<CommandBody> offerings(BlockPos center) {
    std::vector<CommandBody> uses;
    for (auto face : {Direction::north, Direction::east, Direction::south, Direction::west}) {
        const auto base = center.relative(face, 3);
        uses.emplace_back(PlayerUse{.player = owner, .slot = 36, .pos = base, .face = Direction::up,
                                    .survival = false, .reach = 3, .free = 3});
    }
    return uses;
}

CIRCUIT_TEST("a ritual waits for its offerings to return after the last player leaves") {
    for (auto game : games) {
        Arena arena(game);
        const auto first = arena.arrive();
        const auto center = *first.end_fight->portal;
        arena.step({RemoveEntity{first.level(end).entities.front().id},
                    SetPlayerSlot{owner, 36, {items::end_crystal, 4}}});
        const auto started = arena.step(offerings(center));
        auto cold = arena.step({PlayerPresence{owner, {}, false, false}, RemoveTicket{29}});
        for (int i = 0; i < 21; ++i) cold = arena.step();
        require(cold.end_fight->summoning() && cold.end_fight->ritual_tick &&
                std::ranges::all_of(cold.level(end).chunks, [](const auto& column) {
                    return column.level == ChunkLevel::unloaded;
                }), "the ritual is saved while the whole arena is suspended");
        for (bool imported : {false, true}) {
            auto saved = cold;
            auto& fight = *saved.end_fight;
            if (imported) {
                fight.find_crystals = true;
                fight.offerings = {};
                fight.ritual_tick = 0;
            }
            fight.audience_clock = 19;
            arena.open(saved);
            auto state = arena.step({PlayerPresence{owner, {1.5, 66., 1.5}}});
            require(state.level(end).entities.size() == 4 && state.level(end).entities.front().returns &&
                    state.end_fight->summoning() &&
                    state.end_fight->ritual_tick == fight.ritual_tick, "unavailable crystals have not been broken");
            arena.open(state);
            for (Tick i = 0; i < reload_resume; ++i) state = arena.step();
            require(state.end_fight->offerings == started.end_fight->offerings &&
                    state.end_fight->ritual_tick == fight.ritual_tick + 1 &&
                    state_at(state, center.relative(Direction::east), end).is_air(),
                    "the same four UUIDs resume with the exit closed");
        }
    }
}

CIRCUIT_TEST("four offerings bind by identity, abort when broken and ignite all four on the last turn") {
    for (auto game : games) {
        Arena arena(game);
        const auto first = arena.arrive();
        const auto boss = first.level(end).entities.at(0).id;
        auto won = arena.step({RemoveEntity{boss}, SetPlayerSlot{owner, 36, {items::end_crystal, 4}}});
        require(won.end_fight->killed && won.end_fight->previously_killed && won.end_fight->gateways.size() == 19,
                "command removal of the tracked dragon restores the exit");
        auto ritual = arena.step(offerings(*won.end_fight->portal));
        require(ritual.end_fight->summoning() && !ritual.end_fight->find_crystals, "four recorded offerings");
        if (!ritual.end_fight->ritual_tick) ritual = arena.step();
        require(ritual.end_fight->ritual_tick == 1 && ritual.level(end).entities.size() == 4,
                "all offerings survive the initial focus");
        for (const auto& e : ritual.level(end).entities)
            require(e.kind == EntityKind::end_crystal && e.crystal().beam == BlockPos{0, 128, 0},
                    "beams point at the center");
        arena.open(ritual);
        const auto abort = arena.step({RemoveEntity{ritual.level(end).entities.at(1).id}});
        require(abort.end_fight->killed && !abort.end_fight->summoning() && abort.level(end).entities.size() == 3,
                "a missing offering opens the portal without creating another gateway");
        for (const auto& e : abort.level(end).entities)
            require(e.crystal().beam == BlockPos{0, 128, 0}, "surviving beams persist after an abort");
        ritual.end_fight->ritual_tick = 102;
        arena.open(ritual);
        auto target = arena.step();
        const auto aim = target.level(end).entities.front().crystal().beam;
        require(aim && aim->x == 42 && !aim->z, "first spike on turn 103");
        target.end_fight->ritual_tick = 141;
        arena.open(target);
        auto rebuilt = arena.step();
        require(rebuilt.level(end).entities.size() == 5, "a new guarded crystal on turn 142");
        rebuilt.end_fight->ritual_tick = 503;
        arena.open(rebuilt);
        auto closing = arena.step();
        require(closing.level(end).entities.front().crystal().beam == BlockPos{0, 128, 0}, "focus returns on 504");
        closing.end_fight->ritual_tick = 603;
        arena.open(closing);
        auto reborn = arena.step();
        const auto& fight = *reborn.end_fight;
        require(!fight.killed && fight.previously_killed && !fight.summoning() &&
                fight.dragon != first.end_fight->dragon && fight.gateways.size() == 19 &&
                std::ranges::count(reborn.level(end).entities, EntityKind::ender_dragon, &Entity::kind) == 1 &&
                of_kind(arena.strict->events(), TraceKind::explosion).size() == 4, "four blasts and one new dragon");
        arena.open(closing);
        require(arena.step() == reborn, "the same offerings are consumed in the same order on recovery");
    }
}

CIRCUIT_TEST("a gateway keeps the pending item and both independent cooldowns across recovery") {
    constexpr BlockPos cell{1,64,2};
    constexpr BlockPos target{24,74,3};
    for (auto game : games) {
        Arena arena(game);
        auto scene = arena.step({place(cell, registry_block("end_gateway"))}, surface);
        auto& gate = scene.level(surface).block_entities.at(0).second.gateway.value();
        gate.exit = target;
        gate.exact = true;
        auto& apple = add(scene, EntityKind::item, {1.5, 64, 2.5});
        apple.item().stack = {items::by_name("minecraft:apple").value(), 1};
        apple.item().pickup_delay = 200;
        apple.item().no_gravity = true;
        arena.open(scene);
        const auto waiting = arena.step({}, surface);
        const auto& first = waiting.overworld().entities.at(0);
        require(first.gateway_cell == cell && first.position == apple.position, "contact before travel");
        arena.open(waiting);
        const auto arrived = arena.step({}, surface);
        const auto& moved = arrived.overworld().entities.at(0);
        require(moved.id == apple.id && moved.uuid == apple.uuid && !moved.gateway_cell &&
                moved.item().portal.cooldown == 300 && moved.position == Vec3{24.5,74.,3.5} &&
                arrived.overworld().block_entities.at(0).second.gateway->cooldown == 39, "two independent clocks");
        arena.open(waiting);
        require(arena.step({}, surface) == arrived, "same arrival after restart");
        auto second = arrived;
        auto& second_drop = add(second, EntityKind::item, {1.5,64,2.5});
        second_drop.item().stack = {items::by_name("minecraft:iron_ingot").value(), 1};
        second_drop.item().pickup_delay = 200;
        second_drop.item().no_gravity = true;
        arena.open(second);
        auto current = arena.step({}, surface);
        require(of_kind(arena.strict->events(), TraceKind::gateway_pulse).size() == 1,
                "one delayed action, also after a restart");
        for (int t = 2; t <= 40; ++t) current = arena.step({}, surface);
        require(current.overworld().entities.at(1).gateway_cell == cell &&
                current.overworld().entities.at(1).position == second_drop.position, "second visitor still at the entrance");
        current = arena.step({}, surface);
        require(current.overworld().entities.at(1).item().portal.cooldown == 300,
                "the next transfer is 41 turns after the first");
    }
}

CIRCUIT_TEST("the gateway resolves player landings, skips its bedrock frame and ignores spectators") {
    constexpr BlockPos source{1, 64, 2};
    constexpr Vec3 at{1.5, 64, 2.5};
    for (auto game : games) for (const bool exact : {false, true}) {
        Arena arena(game);
        auto scene = arena.step({place(source, registry_block("end_gateway")),
            place({24,81,3}, blocks::stone()), place({24,83,5}, registry_block("bedrock")),
            place({29,79,8}, blocks::stone()), place({18,80,6}, blocks::stone())}, surface);
        auto& g = *scene.level(surface).block_entities.at(0).second.gateway;
        g.exit = BlockPos{24,74,3};
        g.exact = exact;
        arena.open(scene);
        const auto spectator = arena.step({PlayerPresence{owner, at, true}, PlayerMode{owner,3}}, surface);
        require(of_kind(arena.strict->events(), TraceKind::gateway_arrival).empty() &&
                !spectator.overworld().block_entities.at(0).second.gateway->cooldown, "spectators cannot trigger it");
        arena.open(scene);
        const auto arrival = arena.step({PlayerPresence{owner, at}, PlayerMode{owner,1}}, surface);
        const auto expected = exact ? Vec3{24.5, 74., 3.5} : Vec3{29.5, 80., 8.5};
        require(arrival.overworld().presences.at(0).position == expected &&
                arrival.players.at(0).avatar->position == expected &&
                of_kind(arena.strict->events(), TraceKind::gateway_arrival).size() == 1,
                "exact target or highest eligible block inside the five block square");
        g.age = 2399;
        arena.open(scene);
        const auto periodic = arena.step({}, surface);
        require(periodic.overworld().block_entities.at(0).second.gateway->cooldown == 40,
                "idle flash after 2400 ticks");
        arena.open(periodic);
        arena.step({}, surface);
        require(of_kind(arena.strict->events(), TraceKind::gateway_pulse).size() == 1, "one visual action");
    }
}

CIRCUIT_TEST("an unlinked End gateway creates a stable return and allocates no dragon without players") {
    constexpr BlockPos source{96,75,0};
    for (auto game : games) {
        Arena arena(game);
        arena.step({ticket(29,{6,0},1)});
        auto scene = arena.step({place(source, registry_block("end_gateway"))});
        auto& item = scene.level(end).entities.emplace_back(EntityKind::item);
        item.assign_spawn_id({scene.next_entity_id++});
        item.uuid = {42,7};
        item.position = {96.5,75.,.5};
        item.item().no_gravity = true;
        item.item().stack = {items::by_name("minecraft:apple").value(), 1};
        item.seeded = true;
        item.own_random = LevelRandom(4).state();
        arena.open(scene);
        auto pending = arena.step();
        arena.open(pending);
        const auto far = arena.step();
        require(!far.end_fight && far.level(end).block_entities.size() == 2 &&
                of_kind(arena.strict->events(), TraceKind::gateway_link).size() == 1, "one return pair");
        const auto& entrance = far.level(end).block_entities.front();
        const auto& exit = far.level(end).block_entities.back();
        require(entrance.first == source && entrance.second.gateway->exit == exit.first &&
                exit.second.gateway->exit == source && !exit.second.gateway->exact &&
                far.level(end).entities.at(0).position.x > 1000., "symmetric link above an isolated island");
        arena.open(pending);
        require(arena.step() == far, "position-stable island and return gate after restart");
    }
}
} // namespace
