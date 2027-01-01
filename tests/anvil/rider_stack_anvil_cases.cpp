// SPDX-License-Identifier: AGPL-3.0-only
// Riders beyond the seats of a kind in saves: nested `Passengers`, their
// order, and the whole stack in the `RootVehicle` of its only player.
#include "column_fixture.hpp"
#include "nested_fixture.hpp"
#include "../../src/gameplay/boat.hpp"
#include "../../src/gameplay/mount.hpp"
#include "../../src/gameplay/rider_stack.hpp"
#include <circuit/contracts/uuid_text.hpp>
#include <circuit/server/anvil.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <format>

namespace {
using namespace circuit::test;
using circuit::test::nested_fixture::Items;
namespace anvil = circuit::server::anvil;
namespace fixture = circuit::test::column_fixture;
namespace boats = circuit::gameplay::detail::boats;
namespace fs = std::filesystem;
using circuit::entity::Uuid;
constexpr Uuid realm{42, 9};
constexpr PlayerKey key{0xffee01122aa77665ULL, 0x99bb000011223344ULL};
constexpr auto overworld = DimensionId::overworld;

struct Saved {
    Items items;
    WorldDump state;
    fixture::Directory temp;
    explicit Saved(const char* release) : items(release) {
        state.entity_namespace = realm;
        state.next_entity_id = 1;
        state.time = 42;
        state.level(overworld).chunks.push_back({.pos = {0, 0}});
    }
    EntityId put(EntityKind kind, double y) {
        auto& e = state.level(overworld).entities.emplace_back(kind);
        e.assign_spawn_id({state.next_entity_id++});
        e.uuid = {5, e.id.value};
        e.position = {8.5, y, 8.5};
        e.last_tick = state.time;
        if (kind == EntityKind::cow || kind == EntityKind::pig || kind == EntityKind::chicken)
            e.animal().no_gravity = e.animal().timers.no_ai = true;
        if (kind == EntityKind::chicken) e.animal().timers.egg_lay_time = 6000;
        e.seeded = true;
        if (kind == EntityKind::item) e.item().stack = items.parse("stone");
        return e.id;
    }
    Entity& at(EntityId id) { return state.level(overworld).entities[id.value - 1]; }
    void seat(EntityId rider, EntityId carrier) { at(carrier).aboard.edit().seats.push_back({.creature = rider}); }
    // A player in the world knows of the seat and is one of those present.
    void aboard(PlayerInventory& p, EntityId carrier) {
        p.avatar->vehicle = carrier;
        state.level(overworld).presences.push_back({p.player, p.avatar->position});
    }
    anvil::ImportResult again(const char* name = "world") const {
        anvil::ExportOptions out;
        out.expected_entity_namespace = realm;
        out.write_dimensions = true;
        out.players.emplace();
        const auto done = anvil::export_world(state, items.bundle, temp.root / name, out);
        require(done.has_value(), done ? "" : done.error());
        return read(name);
    }
    anvil::ImportResult read(const char* name = "world", anvil::Unsupported mode = anvil::Unsupported::reject) const {
        anvil::ImportOptions in;
        in.unsupported = mode;
        in.entity_namespace = realm;
        in.read_dimensions = true;
        in.players.emplace();
        auto result = anvil::import_world(temp.root / name, items.bundle, in);
        require(result.has_value(), result ? "" : result.error());
        return std::move(*result);
    }
};

// Each body with the numbers of its riders, by the last half of their UUIDs.
std::string seats(std::span<const Entity> bodies) {
    std::string out;
    for (const auto& e : bodies) {
        out += std::format("{}:", e.uuid.low);
        for (const auto& seat : e.aboard.read().seats) {
            const auto it = std::ranges::find(bodies, seat.creature, &Entity::id);
            out += seat.player != PlayerKey{} ? " player" : std::format(" {}", it == bodies.end() ? 0 : it->uuid.low);
        }
        out += "; ";
    }
    return out;
}
} // namespace

CIRCUIT_TEST("nested riders keep their order, places and motion in a save") {
    for (const char* release : {"java-1.21.4", "java-1.21.8"}) {
        Saved w(release);
        const auto cow = w.put(EntityKind::cow, 70.), stone = w.put(EntityKind::item, 71.3), pig = w.put(EntityKind::pig, 71.4),
                   chicken = w.put(EntityKind::chicken, 72.2), block = w.put(EntityKind::item, 73.);
        w.seat(stone, cow);
        w.seat(pig, cow);
        w.seat(chicken, pig);
        w.seat(block, chicken);
        w.at(pig).velocity = {.125, -.25, .5};
        const auto read = w.again();
        const auto& bodies = read.state.level(overworld).entities;
        auto sorted = bodies;
        std::ranges::sort(sorted, {}, [](const Entity& e) { return e.uuid.low; });
        require(seats(sorted) == "1: 2 3; 2:; 3: 4; 4: 5; 5:; ", seats(sorted));
        for (const auto& e : sorted)
            require(e.position == w.at({e.uuid.low}).position && e.velocity == w.at({e.uuid.low}).velocity, "nothing is worked out again");
        // The file holds the cow alone at the top.
        const auto file = fixture::read(w.temp.root / "world", "entities");
        require(file.find("Entities")->items().size() == 1, "riders are written inside what carries them");
        const circuit::storage::Checkpoint cp{release, std::string(portal_rules), 42, read.state, {}};
        require(circuit::storage::decode_checkpoint(circuit::storage::encode_checkpoint(cp)) == cp, "and in a checkpoint");
    }
}

CIRCUIT_TEST("the only player of a stack takes all of it into the player file") {
    for (const char* release : {"java-1.21.4", "java-1.21.8"}) for (const bool parked : {false, true}) {
        Saved w(release);
        const auto pig = w.put(EntityKind::pig, 70.), cow = w.put(EntityKind::cow, 70.86875), chicken = w.put(EntityKind::chicken, 72.2375);
        w.seat(cow, pig);
        w.at(cow).aboard.edit().seats.push_back({.player = key});
        w.seat(chicken, cow);
        auto& p = w.state.players.emplace_back();
        p.player = key;
        p.avatar.emplace().position = boats::player_seat(w.at(cow));
        p.avatar->on_ground = false;
        if (parked) {
            p.saved_boat = std::exchange(w.state.level(overworld).entities, {});
            require(boats::valid_parked(p), "a parked stack");
        } else w.aboard(p, cow);
        const auto read = w.again();
        const auto& owner = read.state.players.front();
        require(read.state.level(overworld).entities.empty() && seats(owner.saved_boat) == "1: 2; 2: player 3; 3:; ", seats(owner.saved_boat));
        require(boats::valid_parked(owner), "ready for the return");
        const circuit::storage::Checkpoint cp{release, std::string(portal_rules), 42, read.state, {}};
        require(circuit::storage::decode_checkpoint(circuit::storage::encode_checkpoint(cp)) == cp, "and in a checkpoint");
    }
}

CIRCUIT_TEST("a stack too large for the player file stays in the world") {
    for (const char* release : {"java-1.21.4", "java-1.21.8"}) for (const int stones : {61, 62}) {
        Saved w(release);
        const auto pig = w.put(EntityKind::pig, 70.), cow = w.put(EntityKind::cow, 70.86875), chicken = w.put(EntityKind::chicken, 72.2375);
        w.seat(cow, pig);
        w.at(cow).aboard.edit().seats.push_back({.player = key});
        w.seat(chicken, cow);
        for (int i = 0; i < stones; ++i) w.seat(w.put(EntityKind::item, 71.), pig);
        auto& p = w.state.players.emplace_back();
        p.player = key;
        p.avatar.emplace().position = boats::player_seat(w.at(cow));
        p.avatar->on_ground = false;
        w.aboard(p, cow);
        const auto read = w.again();
        const auto& owner = read.state.players.front();
        const auto& bodies = read.state.level(overworld).entities;
        const bool fits = stones + 3 <= static_cast<int>(RiderList::most);
        require(bodies.size() == (fits ? 0u : 65u) && owner.saved_boat.size() == (fits ? 64u : 0u) && !owner.avatar->vehicle.value,
                std::format("{} in the world, {} with the player", bodies.size(), owner.saved_boat.size()));
        if (fits) continue;
        const auto root = std::ranges::find(bodies, EntityKind::pig, &Entity::kind), middle = std::ranges::find(bodies, EntityKind::cow, &Entity::kind);
        require(root->aboard.read().seats.size() == 63 && middle->aboard.read().seats.size() == 1, "without the player, otherwise as it was");
    }
}

CIRCUIT_TEST("riders of a boat's own passenger and of a jockey are saved with them") {
    for (const char* release : {"java-1.21.4", "java-1.21.8"}) {
        Saved w(release);
        const auto boat = w.put(EntityKind::boat, 70.), cow = w.put(EntityKind::cow, 70.1875), chicken = w.put(EntityKind::chicken, 71.5),
                   horse = w.put(EntityKind::skeleton_horse, 70.), archer = w.put(EntityKind::skeleton, 70.), stone = w.put(EntityKind::item, 72.);
        w.at(boat).vehicle_ride().edit().seats[0].creature = cow;
        w.seat(chicken, cow);
        std::get<MountData>(w.at(horse).mob().edit_equipped().profile.data).tame = true;
        w.at(horse).mob().edit_equipped().jockey = archer;
        w.at(archer).position = circuit::gameplay::detail::mounts::jockey_seat(w.at(horse));
        w.seat(stone, archer);
        const auto read = w.again();
        auto bodies = read.state.level(overworld).entities;
        std::ranges::sort(bodies, {}, [](const Entity& e) { return e.uuid.low; });
        require(seats(bodies) == "1:; 2: 3; 3:; 4:; 5: 6; 6:; ", seats(bodies));
        require(bodies[0].vehicle_ride().read().seats[0].creature == bodies[1].id && bodies[3].jockey() == bodies[4].id, "both in the seat of the kind");
        const auto file = fixture::read(w.temp.root / "world", "entities");
        require(file.find("Entities")->items().size() == 2, "two at the top");
        const circuit::storage::Checkpoint cp{release, std::string(portal_rules), 42, read.state, {}};
        require(circuit::storage::decode_checkpoint(circuit::storage::encode_checkpoint(cp)) == cp, "and in a checkpoint");
    }
}

CIRCUIT_TEST("a stack beyond the limits is set down and named") {
    Saved w("java-1.21.8");
    // One item on another, one more than the limit allows.
    auto body = [&](int n) {
        auto e = fixture::Tag::compound();
        e.set("id", fixture::Tag::string("minecraft:item"));
        e.set("UUID", fixture::Tag::int_array({0, 7, 0, n}));
        auto pos = fixture::Tag::list(fixture::TagType::double_);
        for (const double v : {8.5, 70., 8.5}) pos.push(fixture::Tag::double_(v));
        e.set("Pos", std::move(pos));
        auto stack = fixture::Tag::compound();
        stack.set("id", fixture::Tag::string("minecraft:stone"));
        stack.set("count", fixture::Tag::int_(1));
        e.set("Item", std::move(stack));
        return e;
    };
    constexpr int levels = static_cast<int>(RiderList::deepest) + 1;
    auto tower = body(levels);
    for (int n = levels - 1; n >= 0; --n) {
        auto below = body(n);
        auto riders = fixture::Tag::list(fixture::TagType::compound);
        riders.push(std::move(tower));
        below.set("Passengers", std::move(riders));
        tower = std::move(below);
    }
    (void)w.again();
    auto column = fixture::Tag::compound();
    column.set("DataVersion", fixture::Tag::int_(w.items.bundle.data_version));
    column.set("Position", fixture::Tag::int_array({0, 0}));
    auto entities = fixture::Tag::list(fixture::TagType::compound);
    entities.push(std::move(tower));
    column.set("Entities", std::move(entities));
    fs::create_directories(w.temp.root / "raw/region");
    fixture::write(w.temp.root / "raw", column);
    fs::create_directories(w.temp.root / "world/entities");
    fs::copy_file(w.temp.root / "raw/region/r.0.0.mca", w.temp.root / "world/entities/r.0.0.mca", fs::copy_options::overwrite_existing);
    const auto read = w.read("world", anvil::Unsupported::substitute);
    const auto& bodies = read.state.level(overworld).entities;
    const auto seated = std::ranges::count_if(bodies, [](const Entity& e) { return !e.aboard.read().seats.empty(); });
    require(bodies.size() == RiderList::deepest + 2 && seated == RiderList::deepest, std::format("{} of {} carry", seated, bodies.size()));
    require(std::ranges::any_of(read.report.losses, [](const auto& loss) { return loss.kind == "entity passengers"; }), "the top one is named");
}
