// SPDX-License-Identifier: AGPL-3.0-only
#include "transit.hpp"
#include "../../src/gameplay/entity_travel.hpp"
#include <algorithm>
#include <format>
#include <fstream>
#include <map>
#include <sstream>

// The order in which entities take their turns. All of it was recorded on
// both official servers with chickens whose eggs were due in the same tick:
// the ids of the eggs follow the turns.
namespace {
using namespace circuit::test;
using namespace circuit::test::transit;
constexpr auto games = {"java-1.21.4", "java-1.21.8"};
constexpr std::int32_t later = 100000;

Entity chicken(std::uint64_t id, Vec3 at, std::int32_t egg = later) {
    Entity e{EntityKind::chicken};
    e.id = {id};
    e.uuid = {id, 7};
    e.position = at;
    e.seeded = true;
    auto& body = e.animal();
    body.no_gravity = body.timers.no_ai = true;
    body.timers.egg_lay_time = egg;
    return e;
}

Entity hull(std::uint64_t id, Vec3 at, std::vector<std::uint64_t> seats = {}) {
    Entity e{EntityKind::boat};
    e.id = {id};
    e.uuid = {id, 7};
    e.position = at;
    e.seeded = true;
    e.boat().fittings.no_gravity = true;
    for (std::size_t i = 0; i < seats.size(); ++i) e.boat().ride.edit().seats[i].creature = {seats[i]};
    return e;
}

constexpr Vec3 deck{72.5, 70., 8.5};
constexpr Vec3 seat{72.5, 70.1875, 8.5};

struct Yard : Transit {
    explicit Yard(std::string_view game, std::vector<Entity> list) : Transit(game) {
        config.chunk_lifecycle = circuit::runtime::ChunkLifecycle::live;
        advance(admit({SetDifficulty{2}, SetGameRule{"doMobSpawning", 0}, SetGameRule{"randomTickSpeed", 0}, ticket(2, {4, 0}, 1)}));
        for (int i = 0; i < 3; ++i) advance({});
        auto state = advance({});
        std::ranges::sort(list, {}, &Entity::id);
        for (auto& e : list) {
            e.last_tick = state.time;
            state.next_entity_id = std::max(state.next_entity_id, e.id.value + 1);
            state.level(surface).entities.push_back(std::move(e));
        }
        open(state);
    }
    void depart() {
        advance(admit({RemoveTicket{2}}));
        for (int i = 0; i < 20; ++i) advance({});
    }
};

// The bodies in the order of the eggs they laid in the last tick.
std::vector<std::uint64_t> layers(const WorldDump& state, std::uint64_t first) {
    std::vector<std::uint64_t> out;
    for (const auto& egg : state.overworld().entities) { // by id
        if (egg.kind != EntityKind::item || egg.id.value < first) continue;
        const Entity* nearest{};
        double least = 1e9;
        for (const auto& e : state.overworld().entities) {
            if (e.kind != EntityKind::chicken) continue;
            const auto x = e.position.x - egg.position.x, y = e.position.y - egg.position.y, z = e.position.z - egg.position.z;
            if (const auto d = x * x + y * y + z * z; d < least) least = d, nearest = &e;
        }
        require(nearest != nullptr, "a chicken that laid it");
        out.push_back(nearest->uuid.high);
    }
    return out;
}

const Entity& named(const WorldDump& state, std::uint64_t name, DimensionId where = surface) {
    const auto& list = state.level(where).entities;
    const auto it = std::ranges::find(list, circuit::entity::Uuid{name, 7}, &Entity::uuid);
    require(it != list.end(), std::format("body {} is there", name));
    return *it;
}

CIRCUIT_TEST("loaded entity lookup follows sparse ids through removal, unload and return") {
    for (auto game : games) {
        constexpr EntityId first{51}, other{51 + 65536};
        Yard yard(game, {chicken(first.value, deck), chicken(other.value, {66.5, 70., 8.5})});
        const auto check = [&](EntityId id) {
            const auto body = yard.strict->entity(surface, id);
            require(body == yard.oracle->entity(surface, id), "same visible entity by id");
            return body.has_value();
        };
        require(check(first) && check(other) && check(first), "the full id selects the body");
        yard.advance(yard.admit({RemoveEntity{first}}));
        require(!check(first) && check(other), "only the survivor is present");
        yard.depart();
        require(!check(other), "saved body is hidden");
        yard.advance(yard.admit({ticket(3, {4, 0}, 1)}));
        const auto back = yard.advance({});
        const auto id = named(back, other.value).id;
        require(id != other && !check(other) && check(id), "only the new id is visible");
    }
}

CIRCUIT_TEST("riders take their turns right after the vehicle in the order of the seats") {
    // Recorded: 101, 103 with 110 and 104, 106, 107, 108 with its two riders.
    // Two riders of a boat share a point, so their timers tell them apart.
    for (auto game : games) {
        for (const auto& [low, high] : {std::pair{51, 55}, std::pair{55, 51}}) {
            Yard yard(game, {chicken(51, seat, 1), hull(53, deck, {std::uint64_t(low), std::uint64_t(high)}),
                             chicken(54, {76.5, 70., 8.5}, 1), chicken(55, seat, 1), chicken(52, {66.5, 70., 8.5}, 1)});
            const auto first = yard.strict->dump().next_entity_id;
            const auto state = yard.advance({});
            const auto order = layers(state, first);
            require(order.size() == 4 && order[0] == 52 && order[3] == 54, "both riders between the bodies around the boat");
            // An egg's own stream does not tell which rider laid it, the change of
            // the timer it drew does: compare the ids of the turns in the trace.
            std::vector<std::uint64_t> roots;
            for (const auto& e : yard.strict->trace())
                if (e.key.phase == circuit::contracts::Phase::entities && e.kind == TraceKind::entity_spawned) roots.push_back(e.key.root);
            require(roots == std::vector<std::uint64_t>{52, std::uint64_t(low), std::uint64_t(high), 54}, "in the order of the seats");
        }
    }
}

CIRCUIT_TEST("a body that a boat takes aboard after its own turn has a second one") {
    // Recorded: the timer of a body summoned before the boat runs down by two
    // in the tick in which it sits down, that of one summoned after it by one.
    for (auto game : games) for (const bool before : {true, false}) {
        const std::uint64_t body = before ? 51 : 55;
        Yard yard(game, {hull(53, deck), chicken(body, deck), chicken(56, {66.5, 70., 8.5})});
        int extra = 0;
        for (int i = 0; i < 4; ++i) {
            const auto state = yard.advance({});
            const auto mine = *named(state, body).animal().timers.egg_lay_time, other = *named(state, 56).animal().timers.egg_lay_time;
            extra = other - mine;
            require(named(state, 53).boat().ride.read().seats[0].creature.value == body, std::format("aboard at once: {} on {}, {} {}, boat at {}", body, game, i, named(state, 53).boat().ride.read().seats[0].creature.value, named(state, 53).position.y));
        }
        require(extra == (before ? 1 : 0), std::format("{} extra turns on {}", extra, game));
    }
}

CIRCUIT_TEST("a column comes back in the order in which the official servers list it") {
    std::ifstream in(std::string(CIRCUIT_SOURCE_DIR) + "/tests/fixtures/behavior/column_order.txt");
    require(in.good(), "the recording");
    struct Move { std::uint64_t id; double y; };
    const auto pairs = [](std::istringstream& row) {
        std::vector<Move> out;
        for (std::string word; row >> word;) out.push_back({std::stoull(word), std::stod(word.substr(word.find(':') + 1))});
        return out;
    };
    std::string name;
    std::vector<Move> born;
    std::vector<std::vector<Move>> moves;
    std::size_t cases = 0;
    for (std::string line; std::getline(in, line);) {
        std::istringstream row(line);
        std::string key;
        row >> key;
        if (key == "case") { row >> name; moves.clear(); continue; }
        if (key == "summon") { born = pairs(row); continue; }
        if (key == "move") { moves.push_back(pairs(row)); continue; }
        if (key != "list") continue;
        std::vector<std::uint64_t> expected;
        for (std::uint64_t id; row >> id;) expected.push_back(id);
        const auto spot = [](std::uint64_t id, double y) {
            const auto i = static_cast<int>(id - 81);
            return Vec3{65.5 + i % 9 * 1.5, y, 1.5 + i / 9 * 4.};
        };
        for (auto game : games) {
            // Its place in the list is the id of a body here, its number the UUID.
            std::vector<Entity> list;
            std::map<std::uint64_t, std::uint64_t> ids;
            for (const auto& [id, y] : born) {
                list.push_back(chicken(50 + list.size(), spot(id, y)));
                list.back().uuid = {id, 7};
                ids[id] = list.back().id.value;
            }
            Yard yard(game, list);
            for (const auto& tick : moves) {
                std::vector<CommandBody> input;
                for (const auto& [id, y] : tick) {
                    StoredPlacement go{{65, 64, 1}, {65, 64, 1}, 0, false, {}, {}};
                    go.return_only = true;
                    go.operation = MoveActors{spot(id, y), {{{ids.at(id)}, id, 7}}};
                    input.push_back(std::move(go));
                }
                yard.advance(yard.admit(std::move(input)));
            }
            yard.depart();
            yard.open(yard.strict->dump());
            auto state = yard.advance(yard.admit({ticket(3, {4, 0}, 1)}));
            for (int i = 0; i < 3; ++i) state = yard.advance({});
            std::vector<std::uint64_t> order;
            for (const auto& e : state.overworld().entities) { // by their new ids
                require(!e.returns && !e.place.moved(), "a body that came back");
                order.push_back(e.uuid.high);
            }
            require(order == expected, std::format("{} on {}", name, game));
        }
        ++cases;
    }
    require(cases == 4, "all recorded columns");
}

CIRCUIT_TEST("riders come back right behind their vehicle") {
    // Recorded: the riders are saved inside the vehicle, which is listed by
    // its own section and age, and get the ids that follow its own.
    for (auto game : games) {
        Yard yard(game, {chicken(51, seat), chicken(52, {66.5, 70., 8.5}), hull(53, deck, {55, 51}),
                         chicken(54, {76.5, 70., 8.5}), chicken(55, seat)});
        yard.depart();
        yard.advance(yard.admit({ticket(3, {4, 0}, 1)}));
        const auto state = yard.advance({});
        std::vector<std::uint64_t> order;
        for (const auto& e : state.overworld().entities) order.push_back(e.uuid.high);
        require(order == std::vector<std::uint64_t>{52, 53, 55, 51, 54}, "the boat, then its riders");
        const auto& seats = named(state, 53).boat().ride.read().seats;
        require(seats[0].creature == named(state, 55).id && seats[1].creature == named(state, 51).id, "in their seats");
    }
}

constexpr Opening near{{512, 64, 0}, Direction::east, 2, 3};
constexpr Opening across{{64, 64, 0}, Direction::east, 3, 4};

CIRCUIT_TEST("bodies that change the level get new ids in the order of their turns, riders before the vehicle") {
    // Recorded with six chickens in a Nether portal, one with a rider, and with
    // boats: 55, 51, then the rider 56 before the ridden 53, 52, 54.
    for (auto game : games) {
        Transit trial(game);
        ignite(trial, lower, across, 11);
        ignite(trial, surface, near, 12);
        auto state = trial.advance(trial.admit({SetDifficulty{2}}));
        const Vec3 inside{512.9, 64.25, 0.4}, bench{512.9, 64.4375, 0.4};
        std::vector<Entity> list{chicken(50, inside), hull(51, inside, {55, 52}), chicken(52, bench), chicken(53, inside),
                                 chicken(54, {520.5, 64., 8.5}), chicken(55, bench)};
        for (auto& e : list) {
            e.last_tick = state.time;
            e.tick_count = 40;
            state.next_entity_id = std::max(state.next_entity_id, e.id.value + 1);
            state.level(surface).entities.push_back(std::move(e));
        }
        trial.open(state);
        const auto first = trial.strict->dump().next_entity_id;
        for (int i = 0; i < 4 && state.level(lower).entities.size() < 5; ++i) state = trial.advance({});
        const auto& there = state.level(lower).entities;
        std::vector<std::uint64_t> order;
        for (const auto& e : there) {
            require(e.id.value >= first && e.tick_count < 4, "a new id and a new clock");
            order.push_back(e.uuid.high);
        }
        require(order == std::vector<std::uint64_t>{50, 55, 52, 51, 53}, "the order of the ids");
        const auto& seats = named(state, 51, lower).boat().ride.read().seats;
        require(seats[0].creature == named(state, 55, lower).id && seats[1].creature == named(state, 52, lower).id, "in their seats");
        require(named(state, 54).id.value == 54, "the others keep theirs");
        trial.open(state);
        trial.advance({});
    }
}
} // namespace
