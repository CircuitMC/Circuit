// SPDX-License-Identifier: AGPL-3.0-only
// States that machines reach at the edges of a level, of a speed or of a rule
// set. Every tick runs in the engine and in the oracle, must be saved and read
// back (saved_ticks.cpp), and must come out the same in both.
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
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
} // namespace
