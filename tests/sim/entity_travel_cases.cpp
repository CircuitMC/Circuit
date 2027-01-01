// SPDX-License-Identifier: AGPL-3.0-only
#include "transit.hpp"
#include "../../src/gameplay/boat.hpp"
#include "../../src/gameplay/entity_travel.hpp"
#include <circuit/gameplay/entity_clock.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>

// The expected landings are those of both official servers: a two by three
// opening at x 512 of the overworld and a three by four one at x 64 of the
// Nether (.local recordings netherA, netherB, netherC and endA).
namespace {
using namespace circuit::test;
using namespace circuit::test::transit;
using circuit::gameplay::Leash;
constexpr Opening near{{512, 64, 0}, Direction::east, 2, 3};
constexpr Opening across{{64, 64, 0}, Direction::east, 3, 4};
constexpr Opening turned{{64, 64, 0}, Direction::south, 3, 4};
constexpr Vec3 inside{512.9, 64.25, 0.4};
constexpr auto games = {"java-1.21.4", "java-1.21.8"};

Entity still_husk(Vec3 at, std::uint64_t id = 50) {
    Entity e{EntityKind::husk};
    e.id = {id};
    e.uuid = {id, 7};
    e.position = at;
    e.seeded = true;
    auto& body = e.undead();
    body.no_ai = body.no_gravity = body.persistent = true;
    return e;
}

Entity plain(EntityKind kind, Vec3 at, std::uint64_t id = 50) {
    Entity e{kind};
    e.id = {id};
    e.uuid = {id, 7};
    e.position = at;
    e.seeded = true;
    if (kind == EntityKind::primed_tnt) e.tnt().fuse = 80;
    return e;
}

// Puts the entities into a saved world and opens it in both engines.
void put(Transit& world, DimensionId where, std::vector<Entity> list) {
    auto state = world.advance(world.admit({SetDifficulty{2}}));
    for (auto& e : list) {
        e.last_tick = state.time;
        state.next_entity_id = std::max(state.next_entity_id, e.id.value + 1);
        state.level(where).entities.push_back(std::move(e));
    }
    world.open(state);
}

// Null when it is not there; `at` is for an entity that has to be. The first
// half of the UUID names it, since a trip gives a new id.
const Entity* find(const WorldDump& state, DimensionId where, std::uint64_t id = 50) {
    const auto& list = state.level(where).entities;
    const auto it = std::ranges::find(list, circuit::entity::Uuid{id, 7}, &Entity::uuid);
    return it == list.end() ? nullptr : &*it;
}

const Entity& at(const WorldDump& state, DimensionId where, std::uint64_t id = 50) {
    const auto* e = find(state, where, id);
    require(e != nullptr, "the entity is in this level");
    return *e;
}

void same(Vec3 a, Vec3 b, std::string_view what) {
    require(std::abs(a.x - b.x) < 1.e-6 && std::abs(a.y - b.y) < 1.e-6 && std::abs(a.z - b.z) < 1.e-6, what);
}

CIRCUIT_TEST("a body leaves by the portal it touched even when another block replaced it") {
    // Recorded on both official servers (swapA) with air, stone, both portals
    // and gateways as the replacement, in the turn between contact and departure.
    for (auto game : games) for (auto block : {blocks::air(), blocks::stone(), registry_block("end_portal")}) {
        Transit trial(game);
        ignite(trial, lower, across, 11);
        ignite(trial, surface, near, 12);
        put(trial, surface, {still_husk(inside)});
        auto waiting = trial.advance({});
        require(at(waiting, surface).contact_kind == PortalContactKind::nether, "the kind of the contact");
        trial.open(waiting);
        std::vector<CommandBody> fill;
        for (int x = 512; x < 514; ++x) for (int y = 64; y < 67; ++y) fill.push_back(place({x, y, 0}, block));
        const auto arrived = trial.advance(trial.admit(std::move(fill)));
        require(of_kind(trial.strict->trace(), TraceKind::command_rejected).empty(), "every block replaced");
        const auto* there = find(arrived, lower);
        require(there && !find(arrived, surface) && there->contact_kind == PortalContactKind::unrecorded &&
                there->gateway_wait == 300, "through the Nether portal that is gone");
        same(there->position, {65.5, 64., 0.5}, "in the middle of the exit without a place to keep");
    }
    for (auto game : games) for (auto block : {blocks::air(), registry_block("nether_portal")}) {
        Transit trial(game);
        put(trial, surface, {});
        trial.advance(trial.admit({ticket(2, {}, 1)}));
        trial.advance(trial.admit({place({0, 64, 0}, registry_block("end_portal"))}));
        put(trial, surface, {still_husk({0.9, 64.2, 0.4})});
        const auto waiting = trial.advance({});
        require(at(waiting, surface).contact_kind == PortalContactKind::end, "the kind of the contact");
        const auto arrived = trial.advance(trial.admit({place({0, 64, 0}, block)}));
        const auto* there = find(arrived, destination);
        require(there && !find(arrived, surface), "through the End portal that is gone");
        same(there->position, {100.5, 50., 0.5}, "on the platform");
    }
}

CIRCUIT_TEST("a mob enters the Nether on its second turn and comes out in the middle of the portal") {
    for (auto game : games) for (bool quarter : {false, true}) {
        Transit trial(game);
        ignite(trial, lower, quarter ? turned : across, 11);
        ignite(trial, surface, near, 12);
        auto husk = still_husk(inside);
        husk.undead().yaw = husk.undead().head_yaw = 33.f;
        put(trial, surface, {husk});
        const auto waiting = trial.advance({});
        const auto* before = find(waiting, surface);
        require(before && before->gateway_cell == block_of(inside) && before->position == inside, "contact, then a turn later");
        trial.open(waiting);
        const auto arrived = trial.advance({});
        const auto* after = find(arrived, lower);
        require(after && !find(arrived, surface) && after->uuid == husk.uuid, "the same entity in the other level");
        same(after->position, quarter ? Vec3{64.5, 64.48809525, 1.328571427} : Vec3{65.3285714, 64.48809525, 0.5},
             "relative place without the depth");
        require(after->undead().yaw == (quarter ? 123.f : 33.f) && after->gateway_wait == 300 && !after->gateway_cell,
                "a quarter turn between crossed portals and a full cooldown");
        trial.open(arrived);
        require(at(trial.advance({}), lower).gateway_wait == 300, "standing in the portal keeps the cooldown full");
    }
}

// The saved-tick check of the engines reopens the world on both sides.
CIRCUIT_TEST("an animal that was loaded with its pose goes to the Nether and back") {
    for (auto game : games) for (auto kind : {EntityKind::cow, EntityKind::pig, EntityKind::sheep, EntityKind::chicken}) {
        Transit trial(game);
        ignite(trial, lower, across, 11);
        ignite(trial, surface, near, 12);
        Entity e{kind};
        e.id = {50};
        e.uuid = {50, 7};
        e.position = inside;
        e.seeded = true;
        auto& body = e.animal();
        body.no_gravity = body.timers.no_ai = false;
        if (kind == EntityKind::chicken) body.timers.egg_lay_time = 6400;
        body.activity.origin = kind == EntityKind::cow ? animal::BreedOrigin::mobile : animal::BreedOrigin::walking_flock;
        body.activity.yaw = 91.5f;
        require(e.set_animal_traits({.mobile = true, .persistent = false, .yaw = 91.5f}), "a loaded pose");
        put(trial, surface, {e});
        WorldDump state;
        for (int i = 0; i < 4 && !find(state, lower); ++i) state = trial.advance({});
        require(at(state, lower).animal_traits().mobile, "the pose goes along");
        auto& back = state.level(lower).entities.front();
        back.gateway_wait = 0;
        trial.open(state);
        for (int i = 0; i < 4 && !find(state, surface); ++i) state = trial.advance({});
        require(at(state, surface).animal_traits().mobile, "and comes back");
    }
}

// The basic summons. The pig and the two chest vehicles have their own
// cases below to check saves on both sides of the portal.
std::optional<Entity> summoned(std::string_view name) {
    using enum EntityKind;
    struct Known { std::string_view name; EntityKind kind; };
    constexpr Known list[]{
        {"zombie", zombie}, {"villager", villager}, {"blaze", blaze}, {"ghast", ghast}, {"warden", warden},
        {"armor_stand", armor_stand}, {"wither", wither}, {"shulker", shulker}, {"oak_boat", boat},
        {"minecart", minecart}, {"tnt", primed_tnt}, {"small_fireball", small_fireball}, {"fireball", fireball},
        {"wither_skull", wither_skull}, {"wind_charge", wind_charge}, {"shulker_bullet", shulker_bullet},
        {"end_crystal", end_crystal}, {"marker", marker}, {"interaction", interaction},
    };
    const auto known = std::ranges::find(list, name, &Known::name);
    if (known == std::end(list)) return {};
    auto e = plain(known->kind, inside);
    const auto still = [&](auto& mob) {
        mob.no_ai = mob.persistent = e.kind != armor_stand;
        mob.yaw = mob.head_yaw = 33.f;
    };
    if (e.undead_family()) still(e.undead());
    else if (e.has_ground_body()) still(e.hostile_mob());
    else if (e.kind == boat) e.boat().yaw = 33.f;
    else if (e.kind == minecart) e.minecart().yaw = 33.f;
    else if (e.kind == end_crystal) e.crystal().yaw = 33.f;
    else if (e.directional_projectile()) {
        e.fireball().yaw = 33.f;
        e.fireball().no_gravity = e.kind == shulker_bullet;
        if (e.kind == small_fireball || e.kind == fireball) e.fireball().item = {items::fire_charge, 1};
    }
    return e;
}

CIRCUIT_TEST("arrivals through a Nether portal match the recording of both official servers") {
    std::ifstream file(std::string(CIRCUIT_SOURCE_DIR) + "/tests/fixtures/travel/nether_arrivals.txt");
    require(file.good(), "the recorded arrivals");
    int compared = 0;
    std::string differences;
    const auto expect = [&](bool same, const std::string& line) {
        if (!same) differences += "\n" + line;
    };
    for (std::string line; std::getline(file, line);) {
        if (line.starts_with('#')) continue;
        std::istringstream row(line);
        std::string version, name, axis, after;
        row >> version >> name >> axis >> after;
        const auto body = summoned(name);
        if (!body) continue;
        Transit trial("java-" + version);
        ignite(trial, lower, axis == "z" ? turned : across, 11);
        ignite(trial, surface, near, 12);
        put(trial, surface, {*body});
        if (after == "stays") {
            trial.advance({});
            trial.advance({});
            expect(find(trial.advance({}), surface) != nullptr, line);
        } else {
            Vec3 to;
            int wait;
            float yaw;
            row >> to.x >> to.y >> to.z >> wait >> yaw;
            WorldDump state;
            for (int i = std::stoi(after); i > 0; --i) {
                expect(!find(state, lower), line);
                state = trial.advance({});
            }
            const auto* there = find(state, lower);
            if (!there) {
                expect(false, line);
                continue;
            }
            expect(std::abs(there->position.x - 64. - to.x) < 2.e-6 && std::abs(there->position.y - to.y) < 2.e-6 &&
                    std::abs(there->position.z - to.z) < 2.e-6 && there->gateway_wait == wait, line);
            // The turn of a TNT block is not part of its state.
            if (name != "tnt") expect(std::abs(circuit::gameplay::detail::travel::yaw(*there) - yaw) < .01f, line);
        }
        ++compared;
    }
    require(differences.empty(), differences);
    require(compared == 38, "every kind on both versions");
}

void reopen(Transit& trial, std::string_view game, const WorldDump& state) {
    circuit::storage::Checkpoint point{std::string(game), std::string(portal_rules), 41, state, {}};
    const auto loaded = circuit::storage::decode_checkpoint(circuit::storage::encode_checkpoint(point)).value();
    require(loaded.state == state, "the complete traveller survives a save");
    trial.open(loaded.state);
}

CIRCUIT_TEST("chest boats and chest minecarts keep their cargo through a saved Nether crossing") {
    // The two x-axis arrivals in travel/nether_arrivals.txt. The cargo is
    // an additional check on the two engines and the native save format.
    CartData chest;
    chest.type = CartType::chest;
    for (unsigned i = 0; i < CartData::capacity(chest.type); ++i)
        chest.slots.push_back({items::coal, static_cast<std::uint8_t>(i + 1)});
    const CartRecord cargo{chest};
    for (auto game : games) for (bool boat : {true, false}) {
        Transit trial(game);
        ignite(trial, lower, across, 11);
        ignite(trial, surface, near, 12);
        auto e = summoned(boat ? "oak_boat" : "minecart").value();
        (boat ? e.boat().load : e.minecart().load) = cargo;
        put(trial, surface, {e});
        const auto waiting = trial.advance({});
        require(at(waiting, surface).contact_kind == PortalContactKind::nether, "one turn in the entrance");
        reopen(trial, game, waiting);
        const auto state = trial.advance({});
        const auto& vehicle = at(state, lower);
        same(vehicle.position, boat ? Vec3{65.24, 64.216154, .5} : Vec3{65.301961, 64.223304, .5},
             "the recorded second turn");
        require(!find(state, surface) && vehicle.gateway_wait == 10 &&
                circuit::gameplay::detail::travel::yaw(vehicle) == 33.f, "one vehicle with its original heading");
        require((boat ? vehicle.boat().load : vehicle.minecart().load) == cargo, "each stack in the same slot");
        reopen(trial, game, state);
    }
}

CIRCUIT_TEST("a pig without AI crosses a Nether portal alone or with its rider") {
    // Pig rows of travel/nether_arrivals.txt and the seated player of riderA.
    constexpr circuit::contracts::PlayerKey alice{3, 9};
    for (auto game : games) for (bool ridden : {false, true}) {
        Transit trial(game);
        ignite(trial, lower, turned, 11);
        ignite(trial, surface, near, 12);
        auto pig = plain(EntityKind::pig, inside);
        pig.animal().timers.no_ai = true;
        require(pig.set_animal_traits({.held_motion = true, .yaw = 33.f}), "the summoned pig's pose");
        if (ridden) {
            auto& seat = pig.animal().pig.edit();
            seat.saddle = {items::saddle, 1};
            seat.rider = alice;
            const auto feet = circuit::gameplay::detail::boats::player_seat(pig);
            auto state = trial.advance(trial.admit({circuit::contracts::PlayerPresence{alice, feet}}));
            auto& a = *state.players.front().avatar;
            a.vehicle = pig.id;
            a.yaw = 10.f;
            a.portal = {};
            pig.last_tick = state.time;
            state.next_entity_id = pig.id.value + 1;
            state.level(surface).entities.push_back(pig);
            trial.open(state);
        } else put(trial, surface, {pig});
        const auto waiting = trial.advance({});
        require(at(waiting, surface).contact_kind == PortalContactKind::nether, "contact on turn one");
        reopen(trial, game, waiting);
        const auto state = trial.advance({});
        const auto& body = at(state, lower);
        same(body.position, {64.5, 64.369048, 1.309091}, "the recorded second turn");
        require(!find(state, surface) && body.gateway_wait == 300 && body.animal_traits().yaw == 123.f &&
                body.animal().timers.no_ai, "one pig turned with the portal");
        if (ridden) {
            const auto& a = *state.players.front().avatar;
            require(a.vehicle == body.id && body.animal().pig.read().rider == alice && a.dimension == lower &&
                    a.position == circuit::gameplay::detail::boats::player_seat(body) && a.yaw == 100.f &&
                    !a.portal.active(), "the rider turns with the pig and stays seated");
        }
        reopen(trial, game, state);
        require(at(trial.advance({}), lower).gateway_wait == 300, "the pig stays in the exit");
    }
}

CIRCUIT_TEST("a cooldown runs out only away from the portal") {
    for (auto game : games) {
        Transit trial(game);
        ignite(trial, lower, across, 11);
        ignite(trial, surface, near, 12);
        auto in = still_husk(inside), out = still_husk({512.9, 64., 2.4}, 51);
        in.gateway_wait = 5;
        out.gateway_wait = 5;
        put(trial, surface, {in, out});
        const auto state = trial.advance({});
        require(at(state, surface).gateway_wait == 300 && at(state, surface, 51).gateway_wait == 4, "refresh or count down");
    }
}

CIRCUIT_TEST("vehicles wait ten ticks and other bodies keep their distance from the portal plane") {
    for (auto game : games) {
        struct Case { EntityKind kind; Vec3 to; std::uint16_t wait; };
        const Case cases[]{
            {EntityKind::boat, {65.24, 64.21615385, 0.5}, 10},
            {EntityKind::minecart, {65.3019608, 64.22330435, 0.5}, 10},
            {EntityKind::primed_tnt, {65.301960782, 64.2347604, 0.4}, 300},
        };
        for (const auto& c : cases) {
            Transit trial(game);
            ignite(trial, lower, across, 11);
            ignite(trial, surface, near, 12);
            put(trial, surface, {plain(c.kind, inside)});
            require(find(trial.advance({}), surface), "still in the overworld");
            const auto arrived = trial.advance({});
            const auto* after = find(arrived, lower);
            require(after && after->gateway_wait == c.wait, "arrival and its cooldown");
            same(after->position, c.to, "one turn of falling after the arrival");
        }
    }
}

CIRCUIT_TEST("projectiles and crystals leave in the turn that touches the portal") {
    for (auto game : games) {
        const bool modern = std::string_view(game) == "java-1.21.8";
        for (auto kind : {EntityKind::small_fireball, EntityKind::wither_skull, EntityKind::end_crystal, EntityKind::shulker_bullet}) {
            Transit trial(game);
            ignite(trial, lower, across, 11);
            ignite(trial, surface, near, 12);
            auto shot = plain(kind, inside);
            if (kind == EntityKind::small_fireball) shot.fireball().item = {items::fire_charge, 1};
            if (kind == EntityKind::shulker_bullet) shot.fireball().no_gravity = true;
            put(trial, surface, {shot});
            const auto state = trial.advance({});
            const auto* after = find(state, lower);
            if (kind == EntityKind::shulker_bullet && !modern) {
                require(!after && find(state, surface), "a bullet has no portal on the older release");
                continue;
            }
            require(after != nullptr, "in the Nether within one tick");
            same(after->position, kind == EntityKind::end_crystal ? Vec3{65.5, 64.5, 0.4} : Vec3{65.340740741, 64.34302326, 0.4},
                 "the depth stays");
            require(after->gateway_wait == (kind == EntityKind::end_crystal ? 299 : kind == EntityKind::shulker_bullet ? 2 : 1),
                    "the cooldown after one more turn");
        }
    }
}

CIRCUIT_TEST("a falling block passes a portal before it slows down") {
    for (auto game : games) {
        Transit trial(game);
        ignite(trial, lower, across, 11);
        ignite(trial, surface, near, 12);
        auto sand = plain(EntityKind::falling_block, inside);
        sand.falling().carried = registry_block("sand");
        put(trial, surface, {sand});
        const auto state = trial.advance({});
        const auto* after = find(state, lower);
        require(after && after->falling().fall_time == 2 && after->gateway_wait == 299, "two turns in one tick");
        require(std::abs(after->velocity.y - (-0.04 - 0.04) * 0.98) < 1.e-12, "the first turn ended at the portal");
    }
}

CIRCUIT_TEST("kinds outside portal travel stay where they are") {
    for (auto game : games) {
        Transit trial(game);
        ignite(trial, surface, near, 12);
        const auto e = plain(EntityKind::marker, inside);
        put(trial, surface, {e});
        trial.advance({});
        const auto state = trial.advance({});
        require(find(state, surface) && !at(state, surface).in_transit(), "no contact");
    }
}

CIRCUIT_TEST("a boat takes both its riders along and they have no cooldown of their own") {
    for (auto game : games) for (bool back : {false, true}) {
        Transit trial(game);
        ignite(trial, lower, across, 11);
        ignite(trial, surface, near, 12);
        const auto from = back ? lower : surface, to = back ? surface : lower;
        auto boat = plain(EntityKind::boat, back ? Vec3{65.4, 64., 0.5} : Vec3{512.9, 64., 0.5});
        boat.on_ground = true;
        auto seat = boat.position;
        seat.y += .1875;
        auto a = still_husk(seat, 51), b = still_husk(seat, 52);
        for (auto* rider : {&a, &b}) rider->undead().no_gravity = false;
        auto& seats = boat.boat().ride.edit().seats;
        seats[0].creature = a.id;
        seats[1].creature = b.id;
        put(trial, from, {boat, a, b});
        trial.advance({});
        const auto state = trial.advance({});
        const auto* hull = find(state, to);
        require(hull && find(state, to, 51) && find(state, to, 52) && state.level(from).entities.empty(), "one group");
        require(hull->boat().ride.read().seats[0].creature == at(state, to, 51).id &&
                hull->boat().ride.read().seats[1].creature == at(state, to, 52).id,
                "still seated");
        // Two riders sit before and behind the middle (boat_kinds); the boat looks
        // along z. A seat over another column is left empty on arrival, and
        // for good when that column is not there: the rider sits in the middle.
        const auto on_seat = [&](const WorldDump& now, std::uint64_t id, bool arriving) {
            const auto* boat = find(now, to);
            const auto* rider = find(now, to, id);
            auto middle = boat->position, feet = middle;
            middle.y += .1875;
            feet = {middle.x, middle.y, middle.z + (id == 51 ? .2f : -.6f)};
            const auto column = chunk_of(block_of(feet));
            const bool there = std::ranges::any_of(now.level(to).chunks, [&](const auto& c) {
                return c.pos == column && c.level != ChunkLevel::unloaded; });
            const bool over = column != chunk_of(block_of(middle));
            return !rider->gateway_wait && ((over && (arriving || !there) && rider->position == middle) ||
                                            (there && rider->position == feet));
        };
        for (auto id : {51, 52}) require(on_seat(state, id, true), "on the seat without a cooldown");
        trial.open(state);
        const auto next = trial.advance({});
        for (auto id : {51, 52}) require(on_seat(next, id, false), "on the seat after a turn");
    }
}

CIRCUIT_TEST("an End portal turns the arriving entity to the west and the return adds the spawn angle on the newer release") {
    for (auto game : games) {
        const bool modern = std::string_view(game) == "java-1.21.8";
        Transit trial(game);
        trial.config.overworld_spawn = {3, 40, 7};
        trial.config.overworld_spawn_angle = 37.5f;
        put(trial, surface, {});
        trial.advance(trial.admit({ticket(2, {}, 1)}));
        trial.advance(trial.admit({place(gate, registry_block("end_portal"))}));
        auto husk = still_husk({0.9, 64.2, 0.4});
        husk.undead().yaw = 33.f;
        husk.undead().no_gravity = false;
        put(trial, surface, {husk});
        const auto waiting = trial.advance({});
        require(at(waiting, surface).gateway_cell == gate, "one contact");
        const auto arrived = trial.advance({});
        const auto* there = find(arrived, destination);
        require(there && there->undead().yaw == 90.f && there->gateway_wait == 299, "facing west, out of the portal");
        same(there->position, {100.5, 50., 0.5}, "a block above the platform");
        // Back through a portal beside the platform.
        auto next = arrived;
        auto& body = next.level(destination).entities.front();
        body.gateway_wait = 0;
        trial.open(next);
        const auto cell = block_of(there->position);
        trial.advance(trial.admit({place(cell, registry_block("end_portal"))}, [](auto) { return destination; }));
        const auto home = trial.advance({});
        const auto* back = find(home, surface);
        require(back && back->undead().yaw == (modern ? 127.5f : 90.f) && back->gateway_wait == 300, "not run again this tick");
        require(back->position.x == 3.5 && back->position.z == 7.5, "at the world spawn");
    }
}

CIRCUIT_TEST("a lead parts when only one of its ends goes through a portal") {
    for (auto game : games) {
        Transit trial(game);
        ignite(trial, lower, across, 11);
        ignite(trial, surface, near, 12);
        trial.advance(trial.admit({place({515, 65, 2}, registry_block("oak_fence"))}));
        // 50 is tied to a fence, 51 to a mob that stays, 52 holds 53.
        auto tied = still_husk(inside, 50), led = still_husk(inside, 51), holder = still_husk({512.5, 64., 2.5}, 54);
        auto guide = still_husk(inside, 52), left = still_husk({513.5, 64., 2.5}, 53);
        require(tied.set_leash(Leash{.fence = BlockPos{515, 65, 2}}) && led.set_leash(Leash{.holder = holder.uuid}) &&
                left.set_leash(Leash{.holder = guide.uuid}), "leads");
        put(trial, surface, {tied, led, guide, left, holder});
        trial.advance({});
        auto state = trial.advance({});
        require(!at(state, lower, 50).leash() && at(state, lower, 51).leash() && !at(state, surface, 53).leash(),
                "the knot stays, the mob waits for its holder, the one left behind is free");
        const auto leads = [&](DimensionId where) {
            return std::ranges::count_if(state.level(where).entities, [](const Entity& e) {
                return e.kind == EntityKind::item && e.item().stack.item == items::lead;
            });
        };
        require(leads(lower) == 1 && leads(surface) == 1, "each lead drops beside the mob it held");
        for (int i = 0; i < 99; ++i) state = trial.advance({});
        require(at(state, lower, 51).leash() != nullptr, "a hundred ticks of waiting");
        state = trial.advance({});
        // The first lead fell into the portal and may be back by now.
        require(!at(state, lower, 51).leash() && leads(lower) + leads(surface) == 3, "then the lead drops");
    }
}

CIRCUIT_TEST("a passenger that leaves with its boat lets go of the mob it holds") {
    // Both official servers drop the lead in the tick of the trip.
    for (auto game : games) for (bool follows : {false, true}) for (bool drops : {true, false}) {
        Transit trial(game);
        trial.advance(trial.admit({SetGameRule{"doEntityDrops", drops}}));
        ignite(trial, lower, across, 11);
        ignite(trial, surface, near, 12);
        auto boat = plain(EntityKind::boat, {512.9, 64., 0.5});
        boat.on_ground = true;
        auto guide = still_husk({512.9, 64.1875, 0.5}, 51), left = still_husk(follows ? Vec3{512.9, 64., 0.4} : Vec3{513.5, 64., 2.5}, 53);
        guide.undead().no_gravity = false;
        boat.boat().ride.edit().seats[0].creature = guide.id;
        require(left.set_leash(Leash{.holder = guide.uuid}), "lead");
        put(trial, surface, {boat, guide, left});
        trial.advance({});
        auto state = trial.advance({});
        require(find(state, lower, 51), "the passenger has left");
        const auto leads = [&](DimensionId where) {
            return std::ranges::count_if(state.level(where).entities, [](const Entity& e) {
                return e.kind == EntityKind::item && e.item().stack.item == items::lead;
            });
        };
        if (follows) require(at(state, lower, 53).leash() && !leads(surface) && !leads(lower), "both went through");
        else require(!at(state, surface, 53).leash() && leads(surface) == drops, "one free mob and its lead");
        trial.open(state);
        trial.advance({});
    }
}

CIRCUIT_TEST("a mob and its holder that both travel stay tied") {
    for (auto game : games) {
        Transit trial(game);
        ignite(trial, lower, across, 11);
        ignite(trial, surface, near, 12);
        auto guide = still_husk({512.9, 64., 0.4}, 50), led = still_husk({512.9, 64., 0.6}, 51);
        require(led.set_leash(Leash{.holder = guide.uuid}), "lead");
        put(trial, surface, {guide, led});
        trial.advance({});
        const auto state = trial.advance({});
        require(find(state, lower, 50) && at(state, lower, 51).leash() &&
                at(state, lower, 51).leash()->holder == guide.uuid && !at(state, lower, 51).leash()->missing, "one lead");
    }
}

CIRCUIT_TEST("a body that is far from its portal when it leaves still lands in a loaded column") {
    // Both official servers keep a distance of 2.4 blocks (diag_arrow in netherC).
    // How far a body can get is not recorded; it must not leave the arrival area.
    for (auto game : games) for (bool quarter : {false, true})
        for (const double from : {2.4, -1.6, 500.4, -500.4}) {
            Transit trial(game);
            ignite(trial, lower, quarter ? turned : across, 11);
            ignite(trial, surface, near, 12);
            put(trial, surface, {plain(EntityKind::primed_tnt, inside)});
            auto state = trial.advance(trial.admit({ticket(13, chunk_of(block_of({inside.x, 64., from})), 1)}));
            auto& body = state.level(surface).entities.front();
            require(body.gateway_cell.has_value(), "one contact");
            body.position.z = from;
            trial.open(state);
            state = trial.advance({});
            const auto& there = at(state, lower);
            const auto off = quarter ? there.position.x - 64. : there.position.z;
            // The far ones get a new portal where they were, up to 16 blocks off.
            if (std::abs(from) < 16.) require(std::abs(off - from) < 1.e-6, "at its distance from the exit");
            else require(std::abs(there.position.x - 64.) <= 49. && std::abs(there.position.z - from / 8.) <= 49.,
                         "within the arrival area");
            trial.open(state);
            require(find(trial.advance({}), lower), "still there");
        }
}

CIRCUIT_TEST("a knot below the floor of the Nether does not follow the mob it held") {
    for (auto game : games) for (int height : {-30, 300}) for (bool seated : {false, true}) {
        Transit trial(game);
        const auto there = [](auto) { return lower; };
        ignite(trial, lower, across, 11);
        ignite(trial, surface, near, 12);
        trial.advance(trial.admit({RemoveTicket{11}}, there));
        auto husk = still_husk(inside);
        require(husk.set_leash(Leash{.fence = BlockPos{515, height, 2}, .fence_age = 3}), "a lead");
        auto boat = plain(EntityKind::boat, inside, 49);
        auto list = seated ? std::vector{boat, husk} : std::vector{husk};
        put(trial, surface, list);
        auto state = trial.strict->dump();
        // Neither the distance nor boarding cuts the lead before the trip.
        for (auto& e : state.level(surface).entities) {
            e.gateway_cell = block_of(inside);
            e.contact_kind = PortalContactKind::nether;
            if (seated && e.kind == EntityKind::boat) e.boat().ride.edit().seats[0].creature = husk.id;
            if (seated && e.kind == EntityKind::husk) {
                e.gateway_cell.reset();
                e.contact_kind = {};
                e.position = circuit::gameplay::detail::boats::seat_of(state.level(surface).entities.front(), e);
            }
        }
        trial.open(state);
        state = trial.advance({});
        require(find(state, lower), "through the portal");
        trial.open(state);
        for (int i = 0; i < 3; ++i) trial.open(state = trial.advance({}));
        require(!at(state, lower).leash() && std::ranges::count(state.level(lower).entities, EntityKind::item, &Entity::kind) == 1,
                "one lead beside the mob");
    }
}

CIRCUIT_TEST("a cow returns to a world spawn on the highest block") {
    for (auto game : games) for (bool seated : {false, true}) {
        Transit trial(game);
        trial.config.overworld_spawn = {3, 319, 7};
        put(trial, surface, {});
        const auto there = [](auto) { return destination; };
        trial.advance(trial.admit({ticket(2, {}, 1)}));
        trial.advance(trial.admit({ticket(3, {}, 1)}, there));
        trial.advance(trial.admit({place({3, 319, 7}, blocks::stone())}));
        trial.advance(trial.admit({place(gate, registry_block("end_portal"))}, there));
        Entity cow{EntityKind::cow};
        cow.id = {50};
        cow.uuid = {50, 7};
        cow.seeded = true;
        cow.animal().no_gravity = cow.animal().timers.no_ai = true;
        cow.position = {0.5, 64.2, 0.5};
        auto boat = plain(EntityKind::boat, cow.position, 49);
        if (seated) {
            boat.boat().ride.edit().seats[0].creature = cow.id;
            cow.position = circuit::gameplay::detail::boats::seat_of(boat, cow);
        }
        put(trial, destination, seated ? std::vector{boat, cow} : std::vector{cow});
        WorldDump state;
        for (int i = 0; i < 3 && !find(state, surface); ++i) trial.open(state = trial.advance({}));
        require(at(state, surface).position.y >= 319.5, "above the highest block");
        for (int i = 0; i < 3; ++i) trial.open(state = trial.advance({}));
        require(find(state, surface) && (!seated || at(state, surface, 49).vehicle_ride().read().seats[0].creature == at(state, surface).id), "and stays there");
    }
}

// Seen on both official servers for players who left the End.
CIRCUIT_TEST("the way back from the End leads into the border when the world spawn lies outside") {
    for (auto game : games) {
        Transit trial(game);
        put(trial, surface, {});
        const auto there = [](auto) { return destination; };
        WorldBorder border;
        border.x = 80;
        border.z = -160;
        border.rest(20);
        trial.advance(trial.admit({ticket(2, {}, 1), WorldBorderChange{0, border}}));
        trial.advance(trial.admit({ticket(3, {}, 1)}, there));
        trial.advance(trial.admit({place(gate, registry_block("end_portal"))}, there));
        Entity cow{EntityKind::cow};
        cow.id = {50};
        cow.uuid = {50, 7};
        cow.seeded = true;
        cow.animal().no_gravity = cow.animal().timers.no_ai = true;
        cow.position = {0.5, 64.2, 0.5};
        put(trial, destination, {cow});
        WorldDump state;
        for (int i = 0; i < 3 && !find(state, surface); ++i) trial.open(state = trial.advance({}));
        const auto p = at(state, surface).position;
        require(p.x == 80.5 && p.z == -159.5, "in the middle of the border");

        // A player who has seen the credits takes the same way (inferred).
        constexpr circuit::contracts::PlayerKey alice{3, 9};
        trial.advance(trial.admit({SetGameRule{"spawnRadius", 0}}));
        state = trial.advance(trial.admit({circuit::contracts::PlayerPresence{alice, {4.5, 64., 0.5}, false, true, 0}}, there));
        auto& avatar = *std::ranges::find(state.players, alice, &circuit::gameplay::PlayerInventory::player)->avatar;
        avatar.seen_credits = true;
        avatar.position = state.level(destination).presences.front().position = {0.5, 64.2, 0.5};
        trial.open(state);
        for (int i = 0; i < 6 && state.level(surface).presences.empty(); ++i) trial.open(state = trial.advance({}));
        require(!state.level(surface).presences.empty(), "the player is back");
        const auto feet = state.level(surface).presences.front().position;
        require(feet.x == 80.5 && feet.z == -159.5, "there too");
    }
}

CIRCUIT_TEST("a turn between crossed portals leaves a heading that can be saved") {
    using namespace circuit::gameplay;
    const auto fault = [](const Entity& e) { return std::string(entity_payload_fault(e).value_or("")); };
    for (int id = 1; id < static_cast<int>(entity_kind_count); ++id) {
        const auto kind = static_cast<EntityKind>(id);
        for (float from : {-359.f, -180.f, 0.f, 90.f, 270.f, 359.f}) {
            Entity e = plain(kind, inside);
            if (kind == EntityKind::arrow) e.arrow().shot.emplace();
            if (kind == EntityKind::snowball) e.snowball().thrown.emplace();
            if (kind == EntityKind::egg) e.egg().thrown.emplace();
            circuit::gameplay::detail::travel::face(e, from);
            const auto before = fault(e);
            for (float by : {90.f, 90.f, 90.f, 37.5f, -200.f, -300.f}) circuit::gameplay::detail::travel::turn(e, by);
            require(fault(e) == before, std::format("{} from {}: {}", entity_kind_name(kind), from, fault(e)));
        }
    }
    for (auto game : games) {
        Transit trial(game);
        ignite(trial, lower, turned, 11);
        ignite(trial, surface, near, 12);
        auto cart = plain(EntityKind::minecart, inside);
        cart.minecart().yaw = 270.f;
        put(trial, surface, {cart});
        WorldDump state;
        for (int i = 0; i < 3 && !find(state, lower); ++i) trial.open(state = trial.advance({}));
        require(at(state, lower).minecart().yaw == 0.f, "a quarter turn further");
    }
}

CIRCUIT_TEST("items and players leave the Nether next to the world border") {
    constexpr circuit::contracts::PlayerKey alice{3, 9};
    const auto there = [](auto) { return lower; };
    for (auto game : games) for (int side : {3'750'100, -3'750'100}) for (bool along_x : {true, false}) {
        Transit trial(game);
        const Opening edge{{along_x ? side : 0, 64, along_x ? 0 : side}, Direction::east, 2, 3};
        ignite(trial, lower, edge, 11);
        const Vec3 feet{edge.origin.x + .9, 64., edge.origin.z + .5};
        trial.advance(trial.admit({SetGameRule{"playersNetherPortalCreativeDelay", 0}, SpawnItem{feet, {}, {items::coal, 2}, 17, 84},
                                   circuit::contracts::PlayerPresence{alice, feet, false, true, 0},
                                   circuit::contracts::PlayerMode{alice, 1}}, there));
        WorldDump state;
        const auto arrived = [&] {
            return !state.level(surface).entities.empty() && !state.level(surface).presences.empty();
        };
        for (int i = 0; i < 8 && !arrived(); ++i) trial.open(state = trial.advance({}));
        require(arrived(), "both left through the portal");
        const auto& item = state.level(surface).entities.front();
        const auto far = [&](Vec3 p) { return (along_x ? p.x : p.z) * (side > 0 ? 1. : -1.); };
        const auto feet_now = state.level(surface).presences.front().position;
        require(far(item.position) > 29'999'900. && far(feet_now) > 29'999'900. &&
                circuit::contracts::within_border(item.position) && circuit::contracts::within_border(feet_now), "inside the border");
        trial.open(trial.advance({}));
    }
}

CIRCUIT_TEST("the way back from the End leads next to a world spawn at the world border") {
    constexpr circuit::contracts::PlayerKey alice{3, 9};
    const auto there = [](auto) { return destination; };
    // The outermost blocks of the widest border. A spawn beyond it gives way
    // to the middle of the border (recorded on both official servers).
    for (auto game : games) for (int side : {29'999'983, -29'999'984}) for (bool along_x : {true, false}) {
        Transit trial(game);
        trial.config.overworld_spawn = along_x ? BlockPos{side, 64, 7} : BlockPos{7, 64, side};
        put(trial, surface, {});
        trial.advance(trial.admit({SetGameRule{"spawnRadius", 0}}));
        trial.advance(trial.admit({ticket(2, {}, 1)}, there));
        trial.advance(trial.admit({place(gate, registry_block("end_portal"))}, there));
        auto state = trial.advance(trial.admit({circuit::contracts::PlayerPresence{alice, {4.5, 64., 0.5}, false, true, 0}}, there));
        auto husk = still_husk({0.9, 64.2, 0.4});
        husk.last_tick = state.time;
        state.next_entity_id = 51;
        state.level(destination).entities.push_back(husk);
        auto& avatar = *std::ranges::find(state.players, alice, &circuit::gameplay::PlayerInventory::player)->avatar;
        avatar.seen_credits = true;
        avatar.position = state.level(destination).presences.front().position = {0.5, 64.2, 0.5};
        trial.open(state);
        const auto arrived = [&] { return find(state, surface) && !state.level(surface).presences.empty(); };
        for (int i = 0; i < 6 && !arrived(); ++i) trial.open(state = trial.advance({}));
        require(arrived(), "both are back");
        const auto far = [&](Vec3 p) { return (along_x ? p.x : p.z) * (side > 0 ? 1. : -1.); };
        require(far(at(state, surface).position) > 29'999'900. && far(state.level(surface).presences.front().position) > 29'999'900.,
                "next to the spawn");
    }
}

CIRCUIT_TEST("a gateway whose exit cannot be loaded lets nobody through") {
    constexpr BlockPos gateway{8, 66, 8};
    for (auto game : games) for (int side : {29'999'990, -29'999'990}) for (bool along_x : {true, false}) {
        Transit trial(game);
        trial.advance(trial.admit({ticket(2, {}, 1)}));
        auto state = trial.advance(trial.admit({place(gateway, registry_block("end_gateway"))}));
        auto& way = state.level(surface).block_entities.at(0).second.gateway.value();
        way.exit = along_x ? BlockPos{side, 70, 20} : BlockPos{20, 70, side};
        way.exact = true;
        way.age = 300;
        trial.open(state);
        const Vec3 feet{8.5, 66.2, 8.5};
        put(trial, surface, {still_husk(feet)});
        for (int i = 0; i < 4; ++i) trial.open(state = trial.advance({}));
        same(at(state, surface).position, feet, "still in the gateway");
    }
}

CIRCUIT_TEST("a player whose pearl or boat waits at the world border can come back") {
    using circuit::contracts::PlayerPresence;
    constexpr circuit::contracts::PlayerKey alice{3, 9};
    for (auto game : games) for (bool sails : {false, true}) for (double x : {29'999'990.5, -29'999'990.5}) {
        Transit trial(game);
        put(trial, surface, {});
        const Vec3 home{sails ? x : 0.5, 64., 0.5};
        trial.advance(trial.admit({ticket(2, chunk_of(block_of(home)), 0), PlayerPresence{alice, home, false, true, 0}}));
        auto state = trial.advance(trial.admit({PlayerPresence{alice, home, false, false, 0}}));
        auto& account = *std::ranges::find(state.players, alice, &circuit::gameplay::PlayerInventory::player);
        if (sails) {
            auto boat = plain(EntityKind::boat, home, 1); // saved ones count from one
            boat.boat().ride.edit().seats[0].player = alice;
            account.avatar->position = circuit::gameplay::detail::boats::player_seat(boat);
            account.saved_boat = {boat};
        } else {
            auto pearl = plain(EntityKind::ender_pearl, {x, 100., 0.5});
            pearl.ender_pearl().thrown.emplace(circuit::gameplay::SnowballThrow{alice, 0.f, 0.f, true});
            account.pearls = {circuit::gameplay::SavedPearl::save(pearl, surface)};
        }
        const auto back = account.avatar->position;
        trial.open(state);
        state = trial.advance(trial.admit({PlayerPresence{alice, back, false, true, 0}}));
        require(of_kind(trial.strict->trace(), TraceKind::command_rejected).empty(), "the login is accepted");
        const auto& list = state.level(surface).entities;
        require(list.size() == 1 && list.front().kind == (sails ? EntityKind::boat : EntityKind::ender_pearl), "one body is back");
        trial.open(state);
        for (int i = 0; i < 3; ++i) trial.open(trial.advance({}));
    }
}

CIRCUIT_TEST("a bed next to the world border gives way to the world spawn on the way back from the End") {
    constexpr circuit::contracts::PlayerKey alice{3, 9};
    const auto there = [](auto) { return destination; };
    for (auto game : games) for (int side : {29'999'990, -29'999'990}) for (bool forced : {false, true}) {
        Transit trial(game);
        trial.config.overworld_spawn = {40, 64, 24};
        put(trial, surface, {});
        trial.advance(trial.admit({SetGameRule{"spawnRadius", 0}}));
        trial.advance(trial.admit({ticket(2, {}, 1)}, there));
        trial.advance(trial.admit({place(gate, registry_block("end_portal"))}, there));
        auto state = trial.advance(trial.admit({circuit::contracts::PlayerPresence{alice, {4.5, 64., 0.5}, false, true, 0}}, there));
        auto& avatar = *std::ranges::find(state.players, alice, &circuit::gameplay::PlayerInventory::player)->avatar;
        avatar.seen_credits = true;
        avatar.respawn = circuit::gameplay::RespawnPoint{surface, {side, 64, 7}, 0.f, forced};
        avatar.position = state.level(destination).presences.front().position = {0.5, 64.2, 0.5};
        trial.open(state);
        for (int i = 0; i < 6 && state.level(surface).presences.empty(); ++i) trial.open(state = trial.advance({}));
        require(!state.level(surface).presences.empty(), "back");
        const auto at = state.level(surface).presences.front().position;
        require(at.x == 40.5 && at.z == 24.5, "at the world spawn");
    }
}

CIRCUIT_TEST("a seated player's effects, hunger, air and fire advance once in the tick of a trip") {
    // Recorded in a minecart and on foot on both official servers (seatB).
    constexpr circuit::contracts::PlayerKey alice{3, 9};
    constexpr std::uint8_t hunger = 16;
    for (auto game : games) for (bool nether : {true, false}) {
        Transit trial(game);
        const auto to = nether ? lower : destination;
        Vec3 start{512.9, 64.1, 0.5};
        if (nether) {
            ignite(trial, lower, across, 11);
            ignite(trial, surface, near, 12);
        } else {
            start = {0.5, 64.1, 0.5};
            trial.advance(trial.admit({ticket(2, {}, 1)}));
            trial.advance(trial.admit({place(gate, registry_block("end_portal"))}));
        }
        auto cart = plain(EntityKind::minecart, start);
        put(trial, surface, {});
        auto state = trial.advance(trial.admit({circuit::contracts::PlayerPresence{alice, {start.x, start.y, start.z + 2.}, false, true, 0},
                                                circuit::contracts::PlayerMode{alice, 0}}));
        cart.vehicle_ride().edit().seats[0].player = alice;
        cart.last_tick = state.time;
        state.next_entity_id = std::max<std::uint64_t>(state.next_entity_id, 51);
        const auto rider = [&]() -> circuit::gameplay::PlayerAvatar& {
            return *std::ranges::find(state.players, alice, &circuit::gameplay::PlayerInventory::player)->avatar;
        };
        auto& a = rider();
        a.vehicle = cart.id;
        a.position = circuit::gameplay::detail::boats::player_seat(cart);
        a.living.effects = {{hunger, {{3, 600}}}};
        a.living.air = 100;
        a.living.fire_ticks = 150;
        state.level(surface).presences.front().position = a.position;
        state.level(surface).entities.push_back(cart);
        trial.open(state);
        for (int i = 0; i < 6; ++i) {
            const auto before = rider();
            trial.open(state = trial.advance({}));
            const auto& now = rider();
            require(now.vehicle.value && now.living.effects.front().levels.front().duration ==
                        before.living.effects.front().levels.front().duration - 1, std::format("one tick of the effect in tick {}", i));
            require(std::abs(now.exhaustion - before.exhaustion - .02f) < 1.e-5f, std::format("one tick of hunger in tick {}", i));
            require(now.living.air == before.living.air + 4 && now.living.fire_ticks == before.living.fire_ticks - 1,
                    std::format("one tick of air and fire in tick {}", i));
        }
        require(rider().dimension == to, "the trip was among them");
    }
}

CIRCUIT_TEST("a gateway takes each travelling kind with its own cooldown and keeps its motion") {
    // Recorded with an exact exit on both official servers (endA).
    constexpr BlockPos cell{1, 64, 2}, exit{24, 74, 3};
    struct Case { EntityKind kind; bool at_once; std::uint16_t wait; double y; };
    const Case cases[]{
        {EntityKind::husk, false, 300, 74.}, {EntityKind::boat, false, 10, 73.92}, {EntityKind::minecart, false, 10, 73.922},
        {EntityKind::primed_tnt, false, 300, 73.9208}, {EntityKind::end_crystal, true, 300, 74.},
        {EntityKind::falling_block, true, 300, 74.}, {EntityKind::wither_skull, true, 2, 74.},
    };
    for (auto game : games) for (const auto& c : cases) {
        Transit trial(game);
        trial.advance(trial.admit({ticket(2, {}, 2)}));
        auto scene = trial.advance(trial.admit({place(cell, registry_block("end_gateway")), SetDifficulty{2}}));
        auto& gateway = scene.level(surface).block_entities.at(0).second.gateway.value();
        gateway.exit = exit;
        gateway.exact = true;
        gateway.age = 300;
        trial.open(scene);
        auto body = c.kind == EntityKind::husk ? still_husk({1.5, 64.2, 2.5}) : plain(c.kind, {1.5, 64.2, 2.5});
        if (c.kind == EntityKind::falling_block) body.falling().carried = registry_block("sand");
        put(trial, surface, {body});
        auto state = trial.advance({});
        if (!c.at_once) {
            require(at(state, surface).gateway_cell == cell && at(state, surface).position.x == 1.5, "one turn of contact");
            trial.open(state);
            state = trial.advance({});
        }
        const auto& moved = at(state, surface);
        same(moved.position, {24.5, c.y, 3.5}, "in the middle of the exit, after the rest of the turn");
        require(moved.gateway_wait == c.wait, "the cooldown of its kind");
        require(!moved.gateway_cell, "the contact is over");
    }
}

CIRCUIT_TEST("a body that a command moves out of a portal keeps the whole contact until it goes through") {
    // Recorded for a pig and a Nether portal on both official servers
    // (netherC, `moved`). The gateway and the End portal follow the same rule.
    constexpr BlockPos cell{512, 64, 0}, exit{536, 74, 3};
    for (auto game : games) for (const auto* gate : {"end_gateway", "end_portal", "nether_portal"}) {
        Transit trial(game);
        const std::string_view name = gate;
        if (name == "nether_portal") ignite(trial, lower, across, 11);
        ignite(trial, surface, near, 12);
        auto scene = trial.advance(trial.admit({SetDifficulty{2}}));
        if (name != "nether_portal") scene = trial.advance(trial.admit({place(cell, registry_block(gate))}));
        if (name == "end_gateway") {
            auto& gateway = scene.level(surface).block_entities.at(0).second.gateway.value();
            gateway.exit = exit;
            gateway.exact = true;
            gateway.age = 300;
            trial.open(scene);
        }
        put(trial, surface, {still_husk({512.5, 64.2, .5})});
        const auto touching = trial.advance({});
        const auto kind = at(touching, surface).contact_kind;
        require(at(touching, surface).gateway_cell == cell && kind != PortalContactKind::unrecorded, std::format("contact with {}", gate));
        // First to a loaded column where no entity ticks.
        const auto& husk = at(touching, surface);
        const auto uuid = husk.uuid;
        StoredPlacement go{cell, cell, 0, false, {}, {}};
        go.return_only = true;
        go.operation = MoveActors{Vec3{552.5, 70., 8.5}, {BoundActor{husk.id, husk.uuid.high, husk.uuid.low, surface}}};
        auto state = trial.advance(trial.admit({go}));
        for (int i = 0; i < 2; ++i) {
            const auto& moved = at(state, surface);
            require(moved.position.x == 552.5 && moved.gateway_cell == cell && moved.contact_kind == kind,
                    std::format("the whole contact with {}", gate));
            circuit::storage::Checkpoint point{std::string(game), std::string(portal_rules), 7, state, {}};
            const auto loaded = circuit::storage::decode_checkpoint(circuit::storage::encode_checkpoint(point)).value();
            require(loaded.state == state, "saved with it");
            trial.open(loaded.state);
            state = trial.advance({});
        }
        state = trial.advance(trial.admit({ticket(13, {34, 0}, 1)}));
        for (int i = 0; i < 2; ++i) state = trial.advance({});
        const auto to = name == "nether_portal" ? lower : name == "end_portal" ? DimensionId::the_end : surface;
        const auto& there = state.level(to).entities;
        // Another dimension gives it another id.
        const auto body = std::ranges::find(there, uuid, &Entity::uuid);
        require(body != there.end() && !body->gateway_cell && body->gateway_wait && body->position.x != 552.5,
                std::format("then through {}", gate));
        if (name == "end_gateway") require(body->position.x == exit.x + .5 && body->position.z == exit.z + .5, "at the exit");
    }
}

CIRCUIT_TEST("every kind of body comes back from an unloaded column as it left") {
    // Recorded on both official servers for 40 kinds (reloadA): 60 ticks
    // without the column change nothing, and the UUID stays.
    for (auto game : games) {
        Transit trial(game);
        trial.config.chunk_lifecycle = circuit::runtime::ChunkLifecycle::live;
        put(trial, surface, {});
        trial.advance(trial.admit({ticket(2, {4, 0}, 1)}));
        trial.advance(trial.admit({place({72, 63, 8}, blocks::stone())}));
        std::vector<Entity> list;
        std::uint64_t id = 50;
        const Vec3 spot{72.5, 64., 8.5};
        for (auto kind : {EntityKind::boat, EntityKind::minecart, EntityKind::primed_tnt, EntityKind::end_crystal,
                          EntityKind::marker, EntityKind::wither_skull}) {
            auto e = plain(kind, spot, id++);
            e.position.y += kind == EntityKind::wither_skull ? 20. : 0.;
            e.gateway_wait = kind == EntityKind::boat ? 9 : 0;
            list.push_back(std::move(e));
        }
        list.push_back(still_husk(spot, id++));
        put(trial, surface, list);
        const auto before = trial.advance({});
        trial.advance(trial.admit({RemoveTicket{2}}));
        for (int i = 0; i < 20; ++i) trial.advance({});
        auto gone = trial.advance({});
        require(std::ranges::none_of(gone.overworld().chunks, [](const auto& c) { return c.level != ChunkLevel::unloaded; }),
                "nothing holds the column");
        trial.open(gone);
        const auto back = trial.advance(trial.admit({ticket(3, {4, 0}, 1)}));
        for (const auto& old : before.overworld().entities) {
            const auto& all = back.overworld().entities;
            const auto it = std::ranges::find(all, old.uuid, &Entity::uuid);
            require(it != all.end() && it->kind == old.kind, "the same body");
        }
        const auto later = trial.advance({});
        const auto& all = later.overworld().entities;
        const auto tnt = std::ranges::find(all, EntityKind::primed_tnt, &Entity::kind);
        require(all.size() == before.overworld().entities.size() && tnt != all.end() && tnt->tnt().fuse > 70,
                "no time passed for them while the column was away");
    }
}

CIRCUIT_TEST("an unloaded body keeps its whole state until the column is back") {
    // The full data before and after was equal on both official servers
    // (reloadA) for each of these kinds.
    for (auto game : games)
        for (auto name : {"zombie", "villager", "blaze", "ghast", "warden", "armor_stand", "wither", "shulker", "oak_boat",
                          "minecart", "tnt", "small_fireball", "fireball", "wither_skull", "wind_charge", "shulker_bullet",
                          "end_crystal", "marker", "interaction", "sand", "arrow", "orb"}) {
            const std::string_view kind(name);
            Transit trial(game);
            trial.config.chunk_lifecycle = circuit::runtime::ChunkLifecycle::live;
            put(trial, surface, {});
            trial.advance(trial.admit({ticket(2, {4, 0}, 1)}));
            trial.advance(trial.admit({place({72, 63, 8}, blocks::stone())}));
            auto body = summoned(name).value_or(plain(
                kind == "sand" ? EntityKind::falling_block : kind == "arrow" ? EntityKind::arrow : EntityKind::experience_orb, {}));
            if (kind == "sand") body.falling().carried = registry_block("sand");
            body.position = {72.5, body.directional_projectile() || !summoned(name) ? 90. : 64., 8.5};
            if (kind == "orb") body.position.y = 64.;
            put(trial, surface, {body});
            const auto before = trial.advance({});
            auto kept = at(before, surface);
            trial.advance(trial.admit({RemoveTicket{2}}));
            for (int i = 0; i < 20; ++i) trial.advance({});
            trial.open(trial.advance({}));
            trial.advance(trial.admit({ticket(3, {4, 0}, 1)}));
            const auto back = trial.advance({}); // In the level again, before its first turn.
            const auto& all = back.level(surface).entities;
            require(all.size() == 1, std::string(name) + " is back");
            // A reload numbers the entity anew and drops what is not saved.
            circuit::gameplay::restart_entity_clock(kept, trial.bundle);
            kept.id = all.front().id;
            kept.last_tick = all.front().last_tick;
            kept.footsteps = all.front().footsteps;
            kept.tick_count = all.front().tick_count;
            if (kept.undead_family() || kept.has_ground_body()) kept.own_random = all.front().own_random;
            require(all.front() == kept, std::string(name) + " has the same state");
        }
}

// Recorded with a player on an oak boat, a minecart, a pig and a horse
// (.local recording riderA, the same on both official servers).
CIRCUIT_TEST("a seated player goes through every portal with the vehicle") {
    constexpr circuit::contracts::PlayerKey alice{3, 9};
    constexpr BlockPos gateway{8, 66, 8}, exit{520, 70, 20};
    for (auto game : games) for (auto kind : {EntityKind::boat, EntityKind::minecart})
        for (int route = 0; route < 4; ++route) {
            Transit trial(game);
            const auto from = route == 1 ? lower : surface;
            const auto to = route == 0 ? lower : route == 2 ? destination : surface;
            Vec3 start{512.9, 64.25, 0.4};
            if (route < 2) {
                ignite(trial, lower, across, 11);
                ignite(trial, surface, near, 12);
                if (route == 1) start.x = 65.4;
            } else {
                start = {0.5, 64.3, 0.5};
                trial.advance(trial.admit({ticket(2, {}, 1), ticket(4, chunk_of(exit), 1)}));
                if (route == 2) trial.advance(trial.admit({place(gate, registry_block("end_portal"))}));
                else {
                    start = {8.5, 66.2, 8.5};
                    auto scene = trial.advance(trial.admit({place(gateway, registry_block("end_gateway"))}));
                    auto& way = scene.level(surface).block_entities.at(0).second.gateway.value();
                    way.exit = exit;
                    way.exact = true;
                    way.age = 300;
                    trial.open(scene);
                }
            }
            auto hull = plain(kind, start);
            (kind == EntityKind::boat ? hull.boat().yaw : hull.minecart().yaw) = 33.f;
            put(trial, from, {hull});
            const auto where = [from](auto) { return from; };
            Vec3 near_hull{start.x, start.y, start.z + 1.5};
            auto state = trial.advance(trial.admit({circuit::contracts::PlayerPresence{alice, near_hull, false, true, 0}}, where));
            // Board by hand: the hull may leave before a click arrives.
            auto& live = state.level(from).entities;
            auto it = std::ranges::find(live, circuit::contracts::EntityId{50}, &Entity::id);
            require(it != live.end(), "still in front of the portal");
            it->position = start;
            it->velocity = {};
            it->gateway_cell.reset();
            it->contact_kind = {};
            it->gateway_wait = 0;
            it->vehicle_ride().edit().seats[0].player = alice;
            auto& body = *std::ranges::find(state.players, alice, &circuit::gameplay::PlayerInventory::player)->avatar;
            body.vehicle = it->id;
            body.position = circuit::gameplay::detail::boats::player_seat(*it);
            body.yaw = 10.f;
            std::ranges::find(state.level(from).presences, alice, &circuit::gameplay::Presence::player)->position = body.position;
            trial.open(state);
            const Entity* there{};
            for (int turn = 0; turn < 4 && !there; ++turn) {
                state = trial.advance({});
                there = find(state, to);
                if (there && to == from && there->position.x < 500.) there = nullptr;
            }
            require(there != nullptr, "the vehicle went through");
            const auto& owner = *std::ranges::find(state.players, alice, &circuit::gameplay::PlayerInventory::player);
            const auto& a = *owner.avatar;
            require(a.vehicle == there->id && there->vehicle_ride().read().seats[0].player == alice, "still seated");
            require(a.dimension == to && a.position == circuit::gameplay::detail::boats::player_seat(*there) &&
                    a.position.x == there->position.x, "on the seat in the other level");
            require(!a.portal.active() && there->gateway_wait > 0, "only the vehicle has a cooldown");
            if (route == 2) require(a.yaw == 67.f && a.position.x == 100.5, "turned by as much as the vehicle");
            else require(a.yaw == 10.f, "keeps the look");
            require(std::ranges::find(state.level(to).presences, alice, &circuit::gameplay::Presence::player) !=
                        state.level(to).presences.end() &&
                    (to == from || state.level(from).presences.empty()), "one presence");
            trial.open(state);
            for (int turn = 0; turn < 3; ++turn) state = trial.advance({});
            require(std::ranges::find(state.players, alice, &circuit::gameplay::PlayerInventory::player)->avatar->vehicle ==
                        at(state, to).id, "seated in the turns after");
        }
}
} // namespace
