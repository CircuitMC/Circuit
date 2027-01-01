// SPDX-License-Identifier: AGPL-3.0-only
#include "dispenser_fixture.hpp"
#include <circuit/gameplay/spawner.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <array>

namespace {
using namespace circuit::test;
using dispenser::Rack;
constexpr auto surface = DimensionId::overworld;
constexpr std::array versions{"java-1.21.4", "java-1.21.8"};
constexpr BlockPos cage{8, -59, 8};
constexpr PlayerPresence user{{41, 58}, {8.5, -59, 2.5}};

SetBlock configure(EntityKind kind, BlockPos pos = cage, int delay = 0) {
    PassiveSpawner clock{AnimalSpecies::cow, static_cast<std::int16_t>(delay), 40, 40, 16, 3, 16, 3};
    require(set_spawner_target(clock, kind), "supported choice");
    return {pos, registry_block("spawner").raw(), {}, true, clock};
}

WorldDump prepare(Rack& w, bool peaceful = false) {
    return w.step({SetDifficulty{static_cast<std::uint8_t>(peaceful ? 0 : 2)}, SetDayTime{18000},
                   SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doMobSpawning", 0},
                   SetGameRule{"doWeatherCycle", 0}, SetGameRule{"doDaylightCycle", 0}, user});
}

void births(const Rack& w, const WorldDump& result, EntityKind kind, BlockPos pos = cage) {
    const auto& trace = w.strict->events();
    std::size_t count{};
    for (std::size_t i = 0; i < trace.size(); ++i) {
        const auto& mark = trace[i];
        if (mark.kind != TraceKind::level_event || mark.a != 2004) continue;
        require(i >= 3 && mark.key.phase == Phase::block_entities && mark.pos == pos &&
                trace[i - 3].kind == TraceKind::entity_spawned &&
                trace[i - 2].kind == TraceKind::entity_spawn_position &&
                trace[i - 1].kind == TraceKind::entity_spawn_velocity, "one continuous birth and smoke sequence");
        const EntityId id{trace[i - 3].a};
        const auto body = w.strict->appearance(surface, id);
        require(body && body == w.oracle->appearance(surface, id) && body->kind == kind &&
                body->seeded && body->uuid != circuit::entity::Uuid{} && !body->tick_count &&
                body->velocity == Vec3{}, "same visible birth and independent identity");
        if (body->spider_family())
            require(!body->spider().climbing && !body->spider().persistent && body->spider().follow_bonus &&
                    body->spider().health == (kind == EntityKind::spider ? 16.f : 12.f),
                    "a spider's first frame has the correct health before contact");
        if (body->uses_mob_payload())
            require(!body->mob().player_created && !body->mob().persistent && body->mob().follow_bonus &&
                    body->mob().health == circuit::gameplay::ground_body(*body).health,
                    "first frame uses natural traits and species health");
        if (body->fish_family())
            require(!body->fish().from_bucket && !body->fish().persistent && body->fish().follow_bonus,
                    "natural fish traits without bucket protection");
        ++count;
    }
    require(count && count <= 3 && result.next_entity_id == count + 1 &&
            result.overworld().entities.size() == count && block_entity_at(result, pos)->spawner->delay == 40,
            "at least one birth, bounded by the local cap with exactly one restart");
}

CIRCUIT_TEST("mob spawners require dark cells but no floor, population switch or ambient mob budget") {
    for (auto game : versions) {
        Rack w(game, surface);
        const auto night = prepare(w);
        for (auto kind : {EntityKind::endermite, EntityKind::zombie, EntityKind::creeper, EntityKind::skeleton,
                          EntityKind::drowned, EntityKind::zombified_piglin, EntityKind::stray, EntityKind::bogged,
                          EntityKind::spider, EntityKind::cave_spider, EntityKind::silverfish, EntityKind::blaze,
                          EntityKind::witch}) {
            w.open(night);
            const auto armed = w.step({user, configure(kind, cage, 1)});
            require(armed.next_entity_id == 1 && !block_entity_at(armed, cage)->spawner->delay, "no early burst");
            auto result = w.step({user});
            for (int i = 0; i < 5 && result.next_entity_id == 1; ++i) result = w.step({user});
            births(w, result, kind);
            const auto resumed = w.step({user});
            w.open(result);
            require(w.step({user}) == resumed, "the newborns and countdown resume together");
            for (const bool peaceful : {false, true}) {
                w.open(night);
                w.step({user, SetDifficulty{static_cast<std::uint8_t>(peaceful ? 0 : 2)},
                        SetDayTime{peaceful ? 18000 : 6000}, configure(kind, cage, 1)});
                const auto blocked = w.step({user});
                require(blocked.next_entity_id == 1 && !block_entity_at(blocked, cage)->spawner->delay,
                        "peaceful at midnight or open sky at noon keeps the armed cage at zero");
            }
        }
    }
}

CIRCUIT_TEST("cat cages require bright grass but do not require hostile difficulty") {
    for (auto game : versions) for (bool grass : {false, true}) {
        Rack w(game, surface);
        prepare(w, true);
        std::vector<CommandBody> floor{user, SetDayTime{6000}};
        const auto ground = grass ? registry_block("grass_block") : blocks::stone();
        for (int x = 4; x <= 12; ++x)
            for (int z = 4; z <= 12; ++z) floor.push_back(place({x, -60, z}, ground));
        w.step(std::move(floor));
        auto result = w.step({user, configure(EntityKind::cat, cage, 1)});
        for (int i = 0; i < 12 && result.next_entity_id == 1; ++i) result = w.step({user});
        if (grass) births(w, result, EntityKind::cat);
        else require(result.next_entity_id == 1 && !block_entity_at(result, cage)->spawner->delay,
                     "stone never substitutes for grass");
    }
}

CIRCUIT_TEST("a strider cage can place its creature in the lava itself") {
    // Pin the feet to the lava layer of the recorded Nether field.
    // A successful attempt one block higher would only test air.
    constexpr auto nether = DimensionId::the_nether;
    constexpr BlockPos pos{8, 65, 8};
    constexpr Vec3 feet{10.5, 64., 8.5};
    const PlayerPresence near{user.player, {8.5, 64., 2.5}};
    for (auto game : versions) for (bool covered : {false, true}) {
        Rack w(game, nether);
        auto set = configure(EntityKind::strider, pos);
        circuit::contracts::cage_plan::Plan plan;
        plan.current.creature.id = "minecraft:strider";
        plan.current.creature.position = feet;
        set.plan = circuit::contracts::cage_plan::Record(std::move(plan));
        std::vector<CommandBody> input{near, place({10, 63, 8}, blocks::stone()), place({10, 64, 8}, lava_source())};
        if (covered) {
            input.push_back(place({10, 65, 8}, lava_source()));
            input.push_back(place({10, 66, 8}, blocks::stone()));
        }
        input.push_back(set);
        const auto result = w.step(std::move(input));
        const auto& actors = result.level(nether).entities;
        const auto* box = block_entity_at(result, pos, nether);
        require(box && box->spawner && actors.size() == (covered ? 0u : 1u) &&
                box->spawner->delay == (covered ? 0 : 40),
                "the first cell above the lava must be air");
        if (!covered) require(actors.front().kind == EntityKind::strider && actors.front().position == feet,
                              "born in lava on peaceful");
    }
}

CIRCUIT_TEST("mob spawners count only the exact target whose bounds enter the inflated cage") {
    for (auto game : versions) {
        Rack w(game, surface);
        const auto night = prepare(w);
        for (const bool drowned : {false, true}) for (const auto x : {12.299999, 12.3, 12.300001}) {
            w.open(night);
            auto c = configure(EntityKind::zombie, cage, 1);
            c.spawner->nearby = 1;
            SpawnZombie other{{x, -59, 8.5}};
            other.drowned = drowned;
            other.persistent = other.no_ai = other.no_gravity = true;
            const auto armed = w.step({user, other, c});
            require(armed.next_entity_id == 2, "one stationary reference");
            auto result = w.step({user});
            for (int i = 0; i < 5 && !block_entity_at(result, cage)->spawner->delay; ++i) result = w.step({user});
            const bool full = !drowned && x <= 12.3;
            require(result.next_entity_id == (full ? 2U : 3U) && block_entity_at(result, cage)->spawner->delay == 40,
                    "the float width admits the exact boundary and a drowned never fills a zombie cage");
        }
    }
}

CIRCUIT_TEST("mob spawners admit a ghast in daylight after independent open-space attempts") {
    for (auto game : versions) {
        Rack w(game, surface);
        prepare(w, true);
        auto request = configure(EntityKind::ghast, cage, 1);
        request.spawner->spawn_range = 5;
        w.step({user, SetDayTime{6000}, request});
        const auto still = w.step({user});
        require(still.next_entity_id == 1 && !block_entity_at(still, cage)->spawner->delay,
                "Peaceful rejects the attempt without rearming");
        auto result = w.step({user, SetDifficulty{2}});
        for (int i = 0; i < 96 && result.next_entity_id == 1; ++i) result = w.step({user});
        births(w, result, EntityKind::ghast);
        const auto next = w.step({user});
        w.open(result);
        require(w.step({user}) == next, "first aerial course and cooldown survive a warm restart");
    }
}

CIRCUIT_TEST("mob spawners require footing for iron golems in bright, wet and peaceful cells") {
    for (auto game : versions) {
        Rack w(game, surface);
        const auto blank = prepare(w, true);
        for (bool wet : {false, true}) {
            w.open(blank);
            auto result = w.step({user, SetDayTime{6000}, configure(EntityKind::iron_golem, cage)});
            require(result.next_entity_id == 1 && !block_entity_at(result, cage)->spawner->delay,
                    "no floor never produces a guard in midair");
            std::vector<CommandBody> base{user};
            for (int x = 4; x <= 12; ++x)
                for (int z = 4; z <= 12; ++z) {
                    base.push_back(place({x, -61, z}, blocks::stone()));
                    if (wet) base.push_back(place({x, -60, z}, blocks::water_source()));
                }
            result = w.step(std::move(base));
            for (int i = 0; i != 6 && result.next_entity_id == 1; ++i) result = w.step({user});
            births(w, result, EntityKind::iron_golem);
            const auto after = w.step({user});
            require(!after.overworld().entities.empty(), "a peaceful guard remains");
            w.open(result);
            require(w.step({user}) == after, "the guard and its marker survive recovery");
        }
    }
}

CIRCUIT_TEST("mob spawners use each spider form's own life and nearby count") {
    for (auto game : versions) {
        Rack w(game, surface);
        const auto night = prepare(w);
        for (bool cave : {false, true}) for (bool same : {false, true}) for (bool dead : {false, true}) {
            w.open(night);
            auto c = configure(cave ? EntityKind::cave_spider : EntityKind::spider, cage, 1);
            c.spawner->nearby = 1;
            SpawnSpider other{{10.5, -59, 8.5}};
            other.cave = same ? cave : !cave;
            other.health = dead ? 0.f : 8.f;
            other.persistent = other.no_ai = other.no_gravity = true;
            const auto armed = w.step({user, SetDayTime{6000}, other, c});
            require(armed.next_entity_id == 2, "one spider at the cage");
            const auto result = w.step({user});
            // Direct daylight prevents a successful attempt from also
            // resetting the clock. A matching live actor is the only reset.
            const auto delay = block_entity_at(result, cage)->spawner->delay;
            require(result.next_entity_id == 2 && delay == (same && !dead ? 40 : 0),
                    "an adjacent species or a corpse occupies space without filling the cap");
        }
    }
}

CIRCUIT_TEST("mob spawners wait for established light after promotion, removal and a checkpoint") {
    for (auto game : versions) {
        Rack w(game, surface);
        prepare(w);
        const auto armed = w.step({user, configure(EntityKind::endermite, cage, 1)});
        require(!block_entity_at(armed, cage)->spawner->delay, "ready to try");
        const auto border = w.step({user, RemoveTicket{22}, AddTicket{23, {}, 0, TicketType::unknown, 33}});
        require(border.next_entity_id == 1, "border cells do not run");
        w.open(border);
        const auto pending = w.step({user, RemoveTicket{23}, ticket(22, {}, 0)});
        require(pending.next_entity_id == 1, "the eight neighbors have no previous frame of light");
        w.open(pending);
        births(w, w.step({user}), EntityKind::endermite);
        w.open(armed);
        const auto closed = w.step({RemoveTicket{22}});
        w.open(closed);
        auto back = w.step({user, ticket(22, {}, 0)});
        for (Tick tick = 0; tick < reload_resume; ++tick) {
            require(back.next_entity_id == 1, "empty light histories cannot cause early births");
            w.open(back);
            back = w.step({user});
        }
        births(w, back, EntityKind::endermite);
    }
}

CIRCUIT_TEST("mob spawners accept fish on peaceful only at a wet eligible depth") {
    for (auto game : versions) {
        Rack w(game, surface);
        const auto dry = prepare(w, true);
        for (const bool shallow : {false, true}) {
            w.open(dry);
            std::vector<CommandBody> water{user};
            for (int y = -64; y <= (shallow ? -63 : -62); ++y)
                for (int z = 5; z <= 11; ++z) for (int x = 5; x <= 11; ++x)
                    water.push_back(place({x, y, z}, blocks::water_source()));
            const auto pool = w.step(std::move(water));
            for (auto kind : {EntityKind::cod, EntityKind::salmon, EntityKind::tropical_fish, EntityKind::pufferfish}) {
                constexpr BlockPos pos{8, -63, 8};
                w.open(pool);
                auto result = w.step({user, configure(kind, pos)});
                if (shallow) {
                    require(result.next_entity_id == 1 && !block_entity_at(result, pos)->spawner->delay,
                            "an open surface above the feet blocks fish");
                } else {
                    for (int i = 0; i < 3 && result.next_entity_id == 1; ++i) result = w.step({user});
                    births(w, result, kind, pos);
                    for (const auto& fish : result.overworld().entities)
                        require(fish.position.y == -63., "the only submerged site with water above and below");
                }
            }
        }
    }
}

} // namespace
