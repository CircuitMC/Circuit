// SPDX-License-Identifier: AGPL-3.0-only
// Riders beyond the seats of a kind: anything on anything, several on one,
// and riders with riders (vehicles/stacks, command/ride).
#include "../oracle/oracle_engine.hpp"
#include "../../src/gameplay/boat.hpp"
#include "saved_fixture.hpp"
#include "../support/check.hpp"
#include <circuit/runtime/strict.hpp>
#include <format>

namespace {
namespace contracts = circuit::contracts;
using namespace circuit::contracts;
using namespace circuit::gameplay;
using namespace circuit::test;
namespace saved = circuit::test::saved;
constexpr auto level = DimensionId::overworld;
constexpr PlayerKey who{41, 58};
constexpr BoundActor person{{}, who.hi, who.lo, level};

BoundActor actor(const Entity& e, DimensionId at = level) { return {e.id, e.uuid.high, e.uuid.low, at}; }

StoredPlacement order(WorldOperation what) {
    StoredPlacement body{{1, 64, 1}, {1, 64, 1}, 0, false, {}, {}};
    body.return_only = true;
    body.operation = std::move(what);
    return body;
}

const Entity& one(const WorldDump& state, EntityKind kind, DimensionId at = level) {
    const auto* e = saved::born(state, at, kind);
    require(e, std::format("there is a {}", entity_kind_name(kind)));
    return *e;
}

void above(const Entity& rider, const Entity& carrier, double height, std::string_view what) {
    require(rider.position == Vec3{carrier.position.x, carrier.position.y + height, carrier.position.z},
            std::format("{}: the rider sits {} above", what, rider.position.y - carrier.position.y));
}

// A pig, a cow, a sheep and a chicken that stand still on a floor.
struct Herd {
    saved::Host f;
    WorldDump state;
    explicit Herd(std::string_view game) : f(game, level) {
        f.prepare();
        std::vector<CommandBody> all;
        float x = 4.5f;
        for (const auto species : {AnimalSpecies::pig, AnimalSpecies::cow, AnimalSpecies::sheep, AnimalSpecies::chicken}) {
            SpawnAnimal body{.species = species, .position = {x, 64., 8.5}};
            if (species == AnimalSpecies::chicken) body.egg_lay_time = 6000;
            all.push_back(body);
            x += 2.f;
        }
        state = f.step(std::move(all));
    }
    void ride(EntityKind rider, EntityKind carrier) {
        state = f.saved_step({order(RideAction{actor(one(state, rider)), actor(one(state, carrier))})});
    }
};
} // namespace

CIRCUIT_TEST("a creature rides any other, and carries riders of its own") {
    for (auto game : saved::games) {
        Herd herd(game);
        herd.ride(EntityKind::cow, EntityKind::pig);
        herd.ride(EntityKind::chicken, EntityKind::cow);
        herd.ride(EntityKind::sheep, EntityKind::pig);
        for (int i = 0; i < 5; ++i) herd.state = herd.f.saved_step();
        const auto& pig = one(herd.state, EntityKind::pig);
        const auto& cow = one(herd.state, EntityKind::cow);
        require(pig.aboard.read().seats.size() == 2 && pig.aboard.read().seats[0].creature == cow.id &&
                pig.aboard.read().seats[1].creature == one(herd.state, EntityKind::sheep).id, "both sit in order");
        above(cow, pig, .9f - .03125, "a cow on a pig");
        above(one(herd.state, EntityKind::sheep), pig, .9f - .03125, "a sheep on a pig");
        above(one(herd.state, EntityKind::chicken), cow, 1.4f - .03125, "a chicken on a cow");
        // Nobody rides what it carries, however far down.
        herd.state = herd.f.step({order(RideAction{actor(pig), actor(one(herd.state, EntityKind::chicken))})});
        require(one(herd.state, EntityKind::chicken).aboard.read().seats.empty(), "no loop");
        herd.state = herd.f.saved_step({order(RideAction{actor(one(herd.state, EntityKind::cow)), {}})});
        require(one(herd.state, EntityKind::pig).aboard.read().seats.size() == 1 &&
                one(herd.state, EntityKind::cow).aboard.read().seats.size() == 1, "the cow gets off with its chicken");
    }
}

CIRCUIT_TEST("riders of a carrier that dies stay until it is removed and carry on alone") {
    for (auto game : saved::games) {
        Herd herd(game);
        herd.ride(EntityKind::cow, EntityKind::pig);
        herd.ride(EntityKind::chicken, EntityKind::cow);
        herd.state = herd.f.saved_step({order(DamageAction{actor(one(herd.state, EntityKind::pig)), 1000.f, "minecraft:generic_kill"})});
        for (int i = 0; i < 3; ++i) herd.state = herd.f.saved_step();
        require(one(herd.state, EntityKind::pig).aboard.read().seats.size() == 1, "still on the dying pig");
        for (int i = 0; i < 20; ++i) herd.state = herd.f.saved_step();
        require(!saved::born(herd.state, level, EntityKind::pig), "the pig is gone");
        const auto& cow = one(herd.state, EntityKind::cow);
        above(one(herd.state, EntityKind::chicken), cow, 1.4f - .03125, "a chicken on a cow");
        herd.state = herd.f.saved_step({order(DamageAction{actor(one(herd.state, EntityKind::chicken)), 1000.f, "minecraft:generic_kill"})});
        for (int i = 0; i < 22; ++i) herd.state = herd.f.saved_step();
        require(one(herd.state, EntityKind::cow).aboard.read().seats.empty(), "the dead rider left its place");
    }
}

CIRCUIT_TEST("a player rides what has no seat for them and gets off again") {
    for (auto game : saved::games) {
        Herd herd(game);
        herd.ride(EntityKind::chicken, EntityKind::cow);
        herd.state = herd.f.saved_step({order(RideAction{person, actor(one(herd.state, EntityKind::cow))})});
        const auto avatar = [&]() -> const PlayerAvatar& { return *herd.state.players.front().avatar; };
        const auto& seats = one(herd.state, EntityKind::cow).aboard.read().seats;
        require(avatar().vehicle == one(herd.state, EntityKind::cow).id && seats.size() == 2 && seats[0].player == who,
                "the player sits in front of the chicken");
        herd.state = herd.f.saved_step({PlayerBoat{who, avatar().vehicle, PlayerBoat::Action::leave}});
        require(!avatar().vehicle.value && one(herd.state, EntityKind::cow).aboard.read().seats.size() == 1, "sneaking gets the player off");
        herd.state = herd.f.saved_step({order(RideAction{person, actor(one(herd.state, EntityKind::cow))})});
        // All of it leaves with its only player, and comes back with them.
        herd.ride(EntityKind::cow, EntityKind::pig);
        herd.state = herd.f.saved_step({PlayerPresence{who, avatar().position, false, false}});
        const auto& parked = herd.state.players.front().saved_boat;
        require(parked.size() == 3 && parked[0].kind == EntityKind::pig && parked[1].kind == EntityKind::cow &&
                parked[2].kind == EntityKind::chicken && parked[1].aboard.read().seats[0].player == who &&
                !avatar().vehicle.value && !saved::born(herd.state, level, EntityKind::pig) &&
                !saved::born(herd.state, level, EntityKind::cow), "three bodies wait for the player");
        herd.state = herd.f.saved_step({PlayerPresence{who, avatar().position, false, true}});
        for (int i = 0; i < 3; ++i) herd.state = herd.f.saved_step();
        require(herd.state.players.front().saved_boat.empty() && avatar().vehicle == one(herd.state, EntityKind::cow).id &&
                one(herd.state, EntityKind::cow).aboard.read().seats.size() == 2, "the player sits where they sat");
        above(one(herd.state, EntityKind::cow), one(herd.state, EntityKind::pig), .9f - .03125, "a cow on a pig");
    }
}

CIRCUIT_TEST("riders change the level with what they ride, under new ids") {
    using contracts::AttributeKey;
    for (auto game : saved::games) for (const bool tuned : {false, true}) {
        Herd herd(game);
        // Saved attributes of the lowest body and of one in the middle go along.
        const auto attributes = [&](const Entity& e) -> const contracts::SavedAttributes& { return e.saved_attributes(); };
        const auto speed = contracts::SavedAttributes::make({{AttributeKey::movement_speed, .125, {}}}).value();
        const auto health = contracts::SavedAttributes::make({{AttributeKey::max_health, 16., {}}}).value();
        if (tuned) {
            for (auto& e : herd.state.level(level).entities) {
                if (e.kind == EntityKind::pig) require(e.set_saved_attributes(speed), "a pig of its own speed");
                if (e.kind == EntityKind::cow) require(e.set_saved_attributes(health), "a cow of more health");
            }
            herd.f.open(herd.state);
        }
        herd.ride(EntityKind::cow, EntityKind::pig);
        herd.ride(EntityKind::chicken, EntityKind::cow);
        herd.state = herd.f.saved_step({order(RideAction{person, actor(one(herd.state, EntityKind::cow))})});
        const auto pig = one(herd.state, EntityKind::pig).uuid;
        const auto trip = [&] {
            return order(MoveActors{.to = Vec3{8.5, 70., 8.5}, .targets = {actor(one(herd.state, EntityKind::pig))}, .level = DimensionId::the_nether});
        };
        // Without a column there nobody leaves.
        herd.state = herd.f.saved_step({trip()});
        require(one(herd.state, EntityKind::pig).uuid == pig && one(herd.state, EntityKind::pig).aboard.read().seats.size() == 1, "the trip has to wait");
        const auto floor = herd.f.admit({ticket(23, {}, 0)}, [](std::size_t) { return DimensionId::the_nether; });
        herd.f.strict->advance(floor);
        herd.f.oracle->advance(floor);
        herd.state = herd.f.saved_step();
        herd.state = herd.f.saved_step({trip()});
        const auto arrived = std::ranges::count_if(herd.state.level(DimensionId::the_nether).entities,
            [](const Entity& e) { return animal_species(e.kind).has_value(); });
        require(arrived == 3, std::format("{} of three arrive", arrived));
        const auto& root = one(herd.state, EntityKind::pig, DimensionId::the_nether);
        const auto& cow = one(herd.state, EntityKind::cow, DimensionId::the_nether);
        require(root.uuid == pig && root.aboard.read().seats.size() == 1, "the cow still rides the pig");
        require(cow.aboard.read().seats.size() == 2 && herd.state.players.front().avatar->vehicle == cow.id, "the player still rides the cow");
        require(attributes(root) == (tuned ? speed : contracts::SavedAttributes{}) && attributes(cow) == (tuned ? health : contracts::SavedAttributes{}),
                "with their attributes");
        for (int i = 0; i < 5; ++i) herd.state = herd.f.saved_step();
    }
}

// A boat takes creatures aboard that it touches, and its carrier touches it always.
CIRCUIT_TEST("a boat or a cart on a creature does not take its own carrier aboard") {
    for (auto game : saved::games) for (const char* hull : {"minecraft:oak_boat", "minecraft:minecart"}) {
        Herd herd(game);
        herd.state = herd.f.step({SummonEntity{hull, {12.5, 64., 8.5}, {}}});
        const auto kind = std::string_view(hull).ends_with("boat") ? EntityKind::boat : EntityKind::minecart;
        herd.ride(EntityKind::cow, EntityKind::pig);
        herd.ride(kind, EntityKind::cow);
        for (int i = 0; i < 25; ++i) herd.state = herd.f.saved_step();
        const auto& vehicle = one(herd.state, kind);
        require(one(herd.state, EntityKind::cow).aboard.read().seats.front().creature == vehicle.id, "it rides the cow");
        for (const auto& seat : vehicle.vehicle_ride().read().seats) require(!seat.occupied(), "nobody is in it");
    }
}

CIRCUIT_TEST("the passenger of a minecart carries riders of its own") {
    for (auto game : saved::games) {
        Herd herd(game);
        herd.state = herd.f.step({SummonEntity{"minecraft:minecart", {12.5, 64., 8.5}, {}}});
        herd.ride(EntityKind::cow, EntityKind::minecart);
        herd.ride(EntityKind::chicken, EntityKind::cow);
        for (int i = 0; i < 3; ++i) herd.state = herd.f.saved_step();
        const auto& cow = one(herd.state, EntityKind::cow);
        require(one(herd.state, EntityKind::minecart).vehicle_ride().read().seats[0].creature == cow.id &&
                one(herd.state, EntityKind::minecart).aboard.read().seats.empty(), "the cow has the seat of the cart");
        above(one(herd.state, EntityKind::chicken), cow, 1.4f - .03125, "a chicken on a cow in a cart");
    }
}

CIRCUIT_TEST("checkpoint marker 322 keeps riders and refuses broken seats") {
    for (auto game : saved::games) {
        Herd herd(game);
        const auto image = [&](const WorldDump& state) {
            return circuit::storage::Checkpoint{std::string(herd.f.bundle.id), std::string(portal_rules), 23, state, {}};
        };
        const auto bytes = [&](const WorldDump& state) { return circuit::storage::encode_checkpoint(image(state)); };
        const auto plain = herd.state;
        herd.ride(EntityKind::cow, EntityKind::pig);
        herd.ride(EntityKind::chicken, EntityKind::cow);
        const auto good = herd.state;
        require(circuit::storage::decode_checkpoint(bytes(good)).value() == image(good), "riders come back");
        const auto find = [](WorldDump& state, EntityKind kind) -> Entity& {
            return *std::ranges::find(state.level(level).entities, kind, &Entity::kind);
        };
        const auto refused = [&](std::string_view what, auto change) {
            auto state = good;
            change(state);
            require(!circuit::gameplay::detail::boats::valid_links(state), what);
        };
        refused("a loop", [&](WorldDump& s) { find(s, EntityKind::chicken).aboard.edit().seats.push_back({.creature = find(s, EntityKind::pig).id}); });
        refused("an unknown rider", [&](WorldDump& s) { find(s, EntityKind::sheep).aboard.edit().seats.push_back({.creature = {99999}}); });
        refused("two carriers", [&](WorldDump& s) { find(s, EntityKind::sheep).aboard.edit().seats.push_back({.creature = find(s, EntityKind::cow).id}); });
        refused("a player who is not there", [&](WorldDump& s) { find(s, EntityKind::sheep).aboard.edit().seats.push_back({.player = {7, 7}}); });
        refused("a rider in another column", [&](WorldDump& s) { find(s, EntityKind::cow).position.x += 64.; });
        require(circuit::gameplay::detail::boats::valid_links(good) && circuit::gameplay::detail::boats::valid_links(plain), "the real ones are fine");
        for (const auto& list : {RiderList{{{.creature = {5}}, {.creature = {5}}}}, RiderList{{BoatSeat{}}}, RiderList{{{.creature = {4}}}},
                                 RiderList{{{.player = who, .creature = {5}}}}, RiderList{std::vector<BoatSeat>(65, BoatSeat{.creature = {5}})}})
            require(!list.valid({4}), "a seat twice, empty, its own or shared");
    }
}
