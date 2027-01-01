// SPDX-License-Identifier: AGPL-3.0-only
// States that machines reach at the edges of a level, of a speed or of a rule
// set. Every tick runs in the engine and in the oracle, must be saved and read
// back (saved_ticks.cpp), and must come out the same in both.
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/saved_ticks.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/entity_height.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/runtime/strict.hpp>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
constexpr auto games = {"java-1.21.4", "java-1.21.8"};
constexpr auto surface = DimensionId::overworld;

struct Yard {
    const VersionBundle& bundle;
    DimensionId level;
    rt::EngineOptions options;
    Admissions admit;
    std::unique_ptr<rt::Engine> strict, oracle;

    explicit Yard(std::string_view game, DimensionId host = surface, std::string_view rules = portal_rules,
                  std::shared_ptr<const GameData> data = {})
        : bundle(**BundleRegistry::select_for_replay(game, rules)), level(host) {
        options.data = std::move(data);
        WorldDump seed;
        seed.entity_namespace = circuit::entity::Uuid{12, 34};
        seed.next_entity_id = 1;
        open(seed);
        step({ticket(1, {}, 1)});
    }
    void open(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 5, options, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 5, options, &state);
    }
    WorldDump step(std::vector<CommandBody> bodies = {}) {
        const auto list = admit(std::move(bodies), [&](std::size_t) { return level; });
        strict->advance(list);
        oracle->advance(list);
        auto now = strict->dump();
        require(now == oracle->dump(), "the engine and the oracle agree");
        return now;
    }
    // Puts entities into the level as a saved world would hold them.
    void put(std::vector<Entity> bodies) {
        auto state = strict->dump();
        auto& list = state.level(level).entities;
        for (auto& e : bodies) list.push_back(std::move(e));
        std::ranges::sort(list, {}, &Entity::id);
        state.next_entity_id = list.back().id.value + 1;
        open(state);
    }
    const Entity& body(const WorldDump& state, std::uint64_t id) const {
        const auto it = std::ranges::find(state.level(level).entities, EntityId{id}, &Entity::id);
        require(it != state.level(level).entities.end(), "the entity is there");
        return *it;
    }
};

Entity body(EntityKind kind, std::uint64_t id, Vec3 position, Vec3 velocity = {}) {
    Entity e{kind};
    e.assign_spawn_id({id});
    e.uuid = {7, id};
    e.position = position;
    e.velocity = velocity;
    return e;
}
// A cow without gravity: without a mind, or with one and a speed of zero.
Entity cow(std::uint64_t id, Vec3 position, bool mind, Vec3 velocity = {}) {
    auto e = body(EntityKind::cow, id, position, velocity);
    e.animal().no_gravity = true;
    e.animal().timers.no_ai = !mind;
    if (mind) e.animal().activity.origin = animal::BreedOrigin::controlled;
    return e;
}
// A boat whose only seat is taken by the creature `rider`.
Entity full_boat(std::uint64_t id, Vec3 position, std::uint64_t rider) {
    auto e = body(EntityKind::boat, id, position);
    CartData chest;
    chest.type = CartType::chest;
    chest.slots.resize(27);
    e.boat().load = CartRecord(std::move(chest));
    e.boat().fittings.no_gravity = true;
    e.boat().ride.edit().seats[0].creature = {rider};
    return e;
}

CIRCUIT_TEST("moving honey carries an armor stand through a restart in each direction") {
    // The first lane of carry_honey_a, stopped halfway through both strokes.
    constexpr BlockPos drive{2, 1, 2}, base{3, 1, 2}, start{4, 1, 2}, end{5, 1, 2};
    constexpr auto kind = GroundSpecies::armor_stand;
    for (auto game : games) {
        Yard yard(game);
        yard.step({place({4, 0, 2}, blocks::obsidian()), place({5, 0, 2}, blocks::obsidian()),
                   place(base, blocks::piston(Direction::east, true)), place(start, blocks::honey())});
        yard.step();
        yard.step({SpawnGroundMob{.species = kind, .position = {4.5, 2, 2.5}, .health = 20,
                                  .equipment = EquipmentProfile::initial(kind)}});
        for (int tick = 3; tick <= 20; ++tick) {
            const auto state = tick == 8 ? yard.step({place(drive, blocks::redstone_block())}) :
                               tick == 18 ? yard.step({place(drive, blocks::air())}) : yard.step();
            if (tick < 7) continue;
            const auto& stand = yard.body(state, 1);
            const bool halfway = tick == 8 || tick == 18;
            const double x = halfway ? 5.0 : tick > 8 && tick < 18 ? 5.5 : 4.5;
            require(stand.position == Vec3{x, 1.9375, 2.5}, "the stand travels half a block each step");
            require(stand.on_ground == (tick < 8 || (tick >= 10 && tick < 18) || tick == 20), "feet on settled honey");
            if (halfway) {
                const auto* load = block_entity_at(state, tick == 8 ? end : start);
                require(load && load->progress == 1 && load->moving == blocks::honey().raw(), "halfway with honey");
                const auto& b = yard.bundle;
                yard.open(round_trip({std::string(b.id), std::string(b.rules->id), 5, state, {}}).state);
            }
            if (tick == 10 || tick == 20)
                require(state_at(state, tick == 10 ? end : start) == blocks::honey(), "load arrived");
        }
    }
}

CIRCUIT_TEST("a piston that comes back at the edge of the height range changes nothing beyond it") {
    for (auto game : games) for (auto level : {DimensionId::overworld, DimensionId::the_nether, DimensionId::the_end})
        for (bool sticky : {false, true}) for (bool top : {false, true}) for (bool one_in : {false, true}) {
            Yard yard(game, level);
            const auto& shape = yard.bundle.shape(level);
            const auto edge = top ? shape.min_y + shape.height - 1 : shape.min_y;
            const BlockPos at{3, edge + (one_in ? (top ? -1 : 1) : 0), 3};
            const auto base = blocks::piston(top ? Direction::up : Direction::down, sticky);
            yard.step({place(at, base.with_flag(true))});
            yard.step({place(at.relative(Direction::east), blocks::stone())});
            WorldDump state;
            for (int i = 0; i < 5; ++i) state = yard.step();
            require(state_at(state, at, level) == base, "the base is back");
        }
}

CIRCUIT_TEST("boats, carts and slime set an animal moving that has a mind but no walking speed") {
    for (auto game : games) {
        {
            Yard yard(game);
            yard.put({full_boat(2, {3.5, 64., 3.5}, 3), cow(3, {3.5, 64.1875, 3.5}, false), cow(4, {3.5, 64., 4.6}, true)});
            WorldDump state;
            for (int i = 0; i < 40; ++i) state = yard.step();
            require(yard.body(state, 4).position.z > 4.65, "the boat pushed it away");
        }
        {
            Yard yard(game);
            yard.step({place({3, 63, 3}, blocks::stone())});
            yard.put({body(EntityKind::minecart, 2, {3.5, 64., 3.5}, {0., 0., .3}), cow(3, {3.5, 64., 4.6}, true)});
            for (int i = 0; i < 20; ++i) yard.step();
        }
        {
            Yard yard(game);
            yard.step({place({2, 64, 3}, blocks::piston(Direction::east)), place({3, 64, 3}, BlockState::of(BlockType::slime_block))});
            yard.put({cow(3, {4.5, 64., 3.5}, true)});
            yard.step({place({1, 64, 3}, blocks::redstone_block())});
            WorldDump state;
            for (int i = 0; i < 10; ++i) state = yard.step();
            require(yard.body(state, 3).position.x > 5.4, "thrown on by the slime block");
        }
    }
}

CIRCUIT_TEST("what a boat, a cart or a stand pushes for a long time stays within the speeds a world can hold") {
    for (auto game : games) for (bool stand : {false, true}) {
        Yard yard(game);
        auto other = stand ? body(EntityKind::minecart, 4, {3.5, 64., 4.6}) : cow(4, {3.5, 64., 4.6}, false);
        other.velocity.z = max_entity_speed - .01;
        if (stand) other.on_ground = false;
        yard.put({full_boat(2, {3.5, 64., 3.5}, 3), cow(3, {3.5, 64.1875, 3.5}, false), other});
        for (int i = 0; i < 4; ++i)
            require(valid_velocity(yard.body(yard.step(), 4).velocity), "a speed that can be saved");
    }
}

CIRCUIT_TEST("an animal that kept its motion can lose it to a piston or a seat") {
    for (auto game : games) {
        const auto drifting = [](std::uint64_t id, Vec3 at) {
            auto e = cow(id, at, false, {0., .1, 0.});
            require(e.set_animal_traits(AnimalTraits{.held_motion = true}), "kept motion");
            return e;
        };
        {
            Yard yard(game);
            yard.step({place({3, 62, 3}, blocks::piston(Direction::up)), place({3, 63, 3}, blocks::stone()),
                       place({3, 66, 3}, blocks::stone())});
            yard.put({drifting(3, {3.5, 64., 3.5})});
            yard.step({place({3, 61, 3}, blocks::redstone_block())});
            WorldDump state;
            for (int i = 0; i < 6; ++i) state = yard.step();
            require(yard.body(state, 3).velocity.y == 0., "stopped below the ceiling");
        }
        {
            Yard yard(game);
            yard.put({body(EntityKind::boat, 2, {3.5, 64., 3.5}), drifting(3, {3.5, 64., 4.4})});
            const auto state = yard.step();
            require(yard.body(state, 2).boat().ride.read().seats[0].creature == EntityId{3}, "it sits");
            yard.step();
        }
    }
}

CIRCUIT_TEST("a cart that falls onto the lower end of a slope keeps a speed that can be saved") {
    const auto data = std::make_shared<GameData>();
    data->minecart_improvements = true;
    for (auto game : games) for (double off : {.0002, .00001, .000003}) {
        Yard yard(game, surface, portal_rules, data);
        yard.step({place({3, 63, 3}, blocks::stone()), place({4, 64, 3}, blocks::stone()),
                   place({3, 64, 3}, blocks::rail(blocks::RailKind::rail, blocks::RailShape::ascending_east))});
        auto cart = body(EntityKind::minecart, 2, {3. + off, 64.9, 3.5}, {-.3, -.1, 0.});
        cart.tick_count = 5;
        yard.put({cart});
        for (int i = 0; i < 4; ++i)
            require(valid_velocity(yard.body(yard.step(), 2).velocity), "a speed that can be saved");
    }
}

CIRCUIT_TEST("a lever, a button and a wall torch fall off the side of honey from v15 on") {
    for (auto game : games) for (bool newest : {false, true}) {
        Yard yard(game, surface, newest ? portal_rules : player_rules);
        const BlockPos block{3, 70, 3};
        const auto north = block.relative(Direction::north), south = block.relative(Direction::south), east = block.relative(Direction::east);
        yard.step({place(block, blocks::stone())});
        yard.step({place(north, blocks::lever(false, Direction::north, blocks::LeverFace::wall)),
                   place(south, blocks::button(blocks::ButtonKind::oak, false, Direction::south, blocks::LeverFace::wall)),
                   place(east, blocks::wall_torch(Direction::east))});
        yard.step({place(block, BlockState::of(BlockType::honey_block))});
        const auto state = yard.step();
        for (const auto pos : {north, south, east})
            require(state_at(state, pos).is_air() == newest, "whether honey bears it");
    }
}

CIRCUIT_TEST("a still animal that machines push down for ever keeps a fall that a world can hold") {
    for (auto game : games) {
        Yard yard(game);
        yard.step({place({3, 67, 3}, blocks::piston(Direction::down))});
        auto still = cow(3, {3.5, 65.5, 3.5}, false);
        const double most = fall_limit;
        still.fall_distance = most - .25;
        yard.put({still});
        yard.step({place({3, 68, 3}, blocks::redstone_block())});
        WorldDump state;
        for (int i = 0; i < 5; ++i) state = yard.step();
        const auto& e = yard.body(state, 3);
        require(e.position.y < 65.5 && e.fall_distance == most, "pushed, and no longer a fall than that");
    }
}

CIRCUIT_TEST("rule sets before v15 keep what honey bears, where an arrow at rest is and how water slows a cart") {
    for (auto game : games) {
        Yard yard(game, surface, player_rules);
        const BlockPos honey{3, 64, 3};
        yard.step({place(honey, BlockState::of(BlockType::honey_block)), place(honey.relative(Direction::up), blocks::rail())});
        yard.step({place({4, 65, 3}, blocks::stone())});
        yard.step();
        require(state_at(yard.step(), honey.relative(Direction::up)).is(BlockType::rail), "a rail on honey");

        yard.step({place({8, 64, 8}, blocks::stone())});
        yard.put({body(EntityKind::arrow, 20, {8.5, 64.5, 8.5})});
        require(yard.body(yard.step(), 20).arrow().in_ground, "an arrow without speed is stuck in the block around it");

        const auto run = [&](bool wet) {
            Yard track(game, surface, player_rules);
            std::vector<CommandBody> rails;
            for (int z = 0; z < 6; ++z) rails.push_back(place({3, 63, z}, blocks::stone())), rails.push_back(place({3, 64, z}, blocks::rail()));
            track.step(std::move(rails));
            auto cart = body(EntityKind::minecart, 2, {3.5, 64.0625, 2.5}, {0., 0., .1});
            cart.minecart().in_water = wet;
            track.put({cart});
            return track.body(track.step(), 2).velocity.z;
        };
        require(run(true) == run(false) * .95, "in double precision");
    }
}
CIRCUIT_TEST("an animal that still drifts from a snowball can lose its motion to a seat or a piston") {
    const auto hit = [](std::uint64_t id, Vec3 at, Vec3 v) {
        auto e = cow(id, at, false, v);
        e.animal().snow_contact = 0;
        return e;
    };
    for (auto game : games) {
        for (std::uint64_t vehicle : {2, 4}) for (bool rail : {false, true}) {
            Yard yard(game);
            yard.step({place({3, 63, 3}, blocks::stone()), place({3, 63, 4}, blocks::stone())});
            auto hull = body(rail ? EntityKind::minecart : EntityKind::boat, vehicle, {3.5, 64., 3.5}, {0., 0., rail ? .3 : 0.});
            yard.put({hull, hit(3, {3.5, 64., 4.4}, {0., .1, 0.})});
            WorldDump state;
            for (int i = 0; i < 4; ++i) state = yard.step();
            require(yard.body(state, vehicle).vehicle_ride().read().seats[0].creature == EntityId{3}, "it sits");
        }
        for (bool blocked : {false, true}) {
            Yard yard(game);
            yard.step({place({3, 62, 3}, blocks::piston(Direction::up)), place({3, 63, 3}, blocks::stone())});
            if (blocked) yard.step({place({3, 66, 3}, blocks::stone())});
            yard.put({hit(3, {3.5, 64., 3.5}, {0., blocked ? .1 : -.02, 0.})});
            yard.step({place({3, 61, 3}, blocks::redstone_block())});
            for (int i = 0; i < 6; ++i) yard.step();
        }
    }
}

// Two cows in a boat whose middle is in one column and one of its seats in the
// next. Each column is unloaded alone, and comes back.
CIRCUIT_TEST("a boat and its riders in two columns leave and come back together") {
    constexpr auto forced = circuit::contracts::TicketType::forced;
    constexpr ChunkPos south{20, 1}, north{20, 0};
    for (auto game : games) for (double z : {16.2, 15.8}) for (bool away : {false, true}) for (bool live : {false, true})
        for (std::uint64_t dies : {0, 2, 3, 4}) for (int when : {1, 30}) {
            if (!dies && when != 1) continue;
            Yard yard(game);
            if (live) yard.options.chunk_lifecycle = rt::ChunkLifecycle::live;
            const auto home = z > 16. ? south : north, other = z > 16. ? north : south;
            const auto leaves = away ? other : home, stays = away ? home : other;
            // Entities only move at level 31, and that loads the neighbours.
            yard.step({AddTicket{2, leaves, 0, forced, 33}, AddTicket{3, stays, 0, forced, 33}, AddTicket{4, home, 0, forced, 31}});
            auto hull = body(EntityKind::boat, 2, {328.5, 80., z});
            hull.boat().fittings.no_gravity = true;
            hull.boat().ride.edit().seats[0].creature = {3};
            hull.boat().ride.edit().seats[1].creature = {4};
            yard.put({hull, cow(3, {328.5, 80.1875, z}, false), cow(4, {328.5, 80.1875, z}, false)});
            auto state = yard.step();
            const auto column = [&](std::uint64_t id) { return chunk_of(block_of(yard.body(state, id).position)); };
            require(column(3) == south && column(4) == north, "the boat lies over the edge");
            yard.step({RemoveTicket{4}});
            state = yard.step({RemoveTicket{2}});
            require(column(2) == home && column(3) == home && column(4) == home, "all over the middle");
            for (int i = 0; i < 3; ++i) state = yard.step();
            yard.step({AddTicket{5, leaves, 0, forced, 33}});
            const auto count = [&] { return state.level(surface).entities.size(); };
            for (int i = 0; i < 40; ++i) {
                std::vector<CommandBody> bodies;
                if (dies && i == when) {
                    // A body that came back has a new number.
                    const auto& list = state.level(surface).entities;
                    const auto it = std::ranges::find(list, circuit::entity::Uuid{7, dies}, &Entity::uuid);
                    require(it != list.end(), "the body to remove");
                    bodies.push_back(RemoveEntity{it->id});
                }
                state = yard.step(std::move(bodies));
            }
            // One that waits for its return can be removed too.
            require(count() == (dies ? 2U : 3U), "how many are left");
            state = yard.step({AddTicket{6, home, 0, forced, 31}});
            for (int i = 0; i < 25; ++i) state = yard.step();
            const auto& list = state.level(surface).entities;
            const auto boat = std::ranges::find(list, EntityKind::boat, &Entity::kind);
            if (boat != list.end()) {
                const auto& seats = boat->boat().ride.read().seats;
                require(static_cast<std::size_t>(seats[0].occupied() + seats[1].occupied()) + 1 == list.size(), "all aboard");
            }
        }
}
} // namespace
