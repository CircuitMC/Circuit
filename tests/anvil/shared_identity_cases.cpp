// SPDX-License-Identifier: AGPL-3.0-only
// Two records with one UUID, what players carry, and player files that are
// damaged in part. The official results are recorded for both releases.
#include "column_fixture.hpp"
#include "nested_fixture.hpp"
#include "../../src/gameplay/boat.hpp"
#include <circuit/contracts/uuid_text.hpp>
#include <circuit/server/anvil.hpp>

namespace {
using namespace circuit::test;
using circuit::test::nested_fixture::Items;
namespace anvil = circuit::server::anvil;
namespace fixture = circuit::test::column_fixture;
namespace fs = std::filesystem;
namespace nbt = circuit::protocol::nbt;
using circuit::entity::Uuid;
using fixture::Tag;
using fixture::TagType;
constexpr Uuid realm{42, 9};
constexpr PlayerKey key{0xffee01122aa77665ULL, 0x99bb000011223344ULL};
constexpr auto overworld = DimensionId::overworld;

anvil::ExportOptions output() {
    anvil::ExportOptions o;
    o.expected_entity_namespace = realm;
    o.write_dimensions = true;
    o.players.emplace();
    return o;
}
anvil::ImportOptions input(anvil::Unsupported mode = anvil::Unsupported::reject) {
    anvil::ImportOptions i;
    i.unsupported = mode;
    i.entity_namespace = realm;
    i.read_dimensions = true;
    i.players.emplace();
    return i;
}
constexpr auto loose = anvil::Unsupported::substitute;

struct Saved {
    Items items;
    WorldDump state;
    fixture::Directory temp;
    fs::path world{temp.root / "world"};
    std::string stem{uuid_text(key.hi, key.lo)};
    explicit Saved(const char* release) : items(release) {
        state.entity_namespace = realm;
        state.next_entity_id = 1;
        state.time = 42;
        state.level(overworld).chunks.push_back({.pos = {0, 0}});
    }
    EntityId put(EntityKind kind, Uuid uuid, Vec3 at) {
        auto& e = state.level(overworld).entities.emplace_back(kind);
        e.assign_spawn_id({state.next_entity_id++});
        e.uuid = uuid;
        e.position = at;
        e.last_tick = state.time;
        if (kind == EntityKind::cow) e.animal().no_gravity = e.animal().timers.no_ai = true;
        else e.seeded = true;
        if (kind == EntityKind::item) e.item().stack = items.parse("stone");
        return e.id;
    }
    PlayerInventory& player() {
        auto& p = state.players.emplace_back();
        p.player = key;
        p.avatar.emplace().position = {8.5, 78., 8.5};
        return p;
    }
    // The player logged out in a boat.
    void aboard(Uuid hull) {
        auto& p = player();
        auto& boat = p.saved_boat.emplace_back(EntityKind::boat);
        boat.assign_spawn_id({1});
        boat.uuid = hull;
        boat.position = {8.5, 78., 8.5};
        boat.seeded = true;
        boat.vehicle_ride().edit().seats[0].player = key;
        p.avatar->position = circuit::gameplay::detail::boats::player_seat(boat);
        p.avatar->on_ground = false;
    }
    void write() const {
        const auto done = anvil::export_world(state, items.bundle, world, output());
        require(done.has_value(), done ? "" : done.error());
    }
    anvil::ImportResult read(anvil::Unsupported mode = loose) const {
        auto result = anvil::import_world(world, items.bundle, input(mode));
        require(result.has_value(), result ? "" : result.error());
        return std::move(*result);
    }
    fs::path file() const { return world / "playerdata" / (stem + ".dat"); }
    // Replace UUIDs of entity records, by their old low half.
    void rename(std::initializer_list<std::pair<std::int32_t, Uuid>> names) const {
        fixture::Directory scratch;
        const auto region = scratch.root / "region/r.0.0.mca", target = world / "entities/r.0.0.mca";
        fs::create_directory(scratch.root / "region");
        fs::copy_file(target, region);
        auto root = fixture::read(scratch.root);
        const std::function<Tag(const Tag&)> change = [&](const Tag& record) {
            auto out = Tag::compound();
            for (std::size_t i = 0; i < record.keys().size(); ++i) {
                const auto& name = record.keys()[i];
                auto value = record.items()[i];
                if (name == "UUID")
                    for (const auto& [low, id] : names)
                        if (value.array()[3] == low) {
                            const auto word = [](std::uint64_t v) { return static_cast<std::int32_t>(static_cast<std::uint32_t>(v)); };
                            value = Tag::int_array({word(id.high >> 32), word(id.high), word(id.low >> 32), word(id.low)});
                            break;
                        }
                if (name == "Passengers") {
                    auto riders = Tag::list(TagType::compound);
                    for (const auto& rider : record.items()[i].items()) riders.push(change(rider));
                    value = std::move(riders);
                }
                out.set(name, std::move(value));
            }
            return out;
        };
        auto entities = Tag::list(TagType::compound);
        for (const auto& record : root.find("Entities")->items()) entities.push(change(record));
        root.set("Entities", std::move(entities));
        fixture::write(scratch.root, root);
        fs::copy_file(region, target, fs::copy_options::overwrite_existing);
    }
};

std::string all(const anvil::ImportResult& read) {
    std::string out;
    for (const auto& loss : read.report.losses) out += anvil::loss_text(loss) + '\n';
    return out;
}
void named(const anvil::ImportResult& read, std::string_view text) {
    require(all(read).contains(text), std::format("expected \"{}\" in:\n{}", text, all(read)));
}

CIRCUIT_TEST("a player who left on a mount keeps the other entities of the world") {
    for (const auto* release : {"java-1.21.4", "java-1.21.8"}) {
        Saved w(release);
        w.put(EntityKind::item, {5, 1}, {2.5, 70., 2.5});
        const auto cow = w.put(EntityKind::cow, {5, 2}, {5.5, 70., 5.5});
        const auto boat = w.put(EntityKind::boat, {5, 3}, {5.5, 70., 5.5});
        w.state.level(overworld).entities.back().vehicle_ride().edit().seats[0].creature = cow;
        require(boat.value == 3, "ids in order");
        w.aboard({5, 4});
        w.write();
        const auto read = w.read(anvil::Unsupported::reject);
        const auto& kept = read.state.level(overworld).entities;
        require(read.report.losses.empty() && kept.size() == 3 && read.state.players.size() == 1 &&
                read.state.players[0].saved_boat.size() == 1 && read.state.players[0].saved_boat[0].uuid == Uuid{5, 4},
                std::format("{} entities\n{}", kept.size(), all(read)));
        for (const auto& e : kept)
            if (e.kind == EntityKind::boat)
                require(e.vehicle_ride().read().seats[0].creature.value != 0, "the cow in its own boat");
    }
}

CIRCUIT_TEST("the second entity of a UUID is left out and its riders stand there") {
    for (const auto* release : {"java-1.21.4", "java-1.21.8"}) {
        Saved w(release);
        for (int i = 0; i < 2; ++i) {
            const auto cow = w.put(EntityKind::cow, {5, 10u + i}, {3.5 + 5 * i, 70., 5.5});
            w.put(EntityKind::boat, {5, 20u + i}, {3.5 + 5 * i, 70., 5.5});
            w.state.level(overworld).entities.back().vehicle_ride().edit().seats[0].creature = cow;
        }
        w.write();
        const auto seated = [](const anvil::ImportResult& read, EntityKind kind) {
            std::vector<std::pair<Uuid, Uuid>> out;
            const auto& entities = read.state.level(overworld).entities;
            for (const auto& e : entities) {
                if (e.kind != kind) continue;
                const auto rider = std::ranges::find(entities, e.vehicle_ride().read().seats[0].creature, &Entity::id);
                out.emplace_back(e.uuid, rider == entities.end() ? Uuid{} : rider->uuid);
            }
            std::ranges::sort(out);
            return out;
        };
        using Seats = std::vector<std::pair<Uuid, Uuid>>;
        require(seated(w.read(anvil::Unsupported::reject), EntityKind::boat) == Seats{{{5, 20}, {5, 10}}, {{5, 21}, {5, 11}}}, "as saved");

        w.rename({{21, {5, 20}}});
        const auto hull = w.read();
        require(hull.state.level(overworld).entities.size() == 3 && seated(hull, EntityKind::boat) == Seats{{{5, 20}, {5, 10}}}, all(hull));
        named(hull, "minecraft:oak_boat: entity identity (duplicate UUID in");
        named(hull, "minecraft:oak_boat: entity passengers (set down beside minecraft:oak_boat)");

        Saved other(release);
        for (int i = 0; i < 2; ++i) {
            const auto cow = other.put(EntityKind::cow, {5, 10u + i}, {3.5 + 5 * i, 70., 5.5});
            other.put(EntityKind::boat, {5, 20u + i}, {3.5 + 5 * i, 70., 5.5});
            other.state.level(overworld).entities.back().vehicle_ride().edit().seats[0].creature = cow;
        }
        other.write();
        other.rename({{11, {5, 10}}});
        const auto rider = other.read();
        require(rider.state.level(overworld).entities.size() == 3 &&
                seated(rider, EntityKind::boat) == Seats{{{5, 20}, {5, 10}}, {{5, 21}, {}}}, all(rider));
        named(rider, "minecraft:cow: entity identity (duplicate UUID in");
    }
}

CIRCUIT_TEST("the UUID of a player or of a carried bird does not end an import") {
    for (const auto* release : {"java-1.21.4", "java-1.21.8"}) {
        Saved w(release);
        w.put(EntityKind::item, {5, 1}, {2.5, 70., 2.5});
        w.put(EntityKind::item, {5, 2}, {5.5, 70., 5.5});
        auto& p = w.player();
        auto& bird = p.shoulders.emplace_back(EntityKind::parrot);
        p.shoulder_mask = 2;
        bird.uuid = {5, 3};
        bird.position = p.avatar->position;
        bird.assign_spawn_id({1});
        auto& body = bird.mob().edit_equipped().profile;
        body.attributes = {GearAttribute::speed};
        wildlife::as<wildlife::Parrot>(body).owner = key;
        w.write();
        w.rename({{1, {key.hi, key.lo}}, {2, {5, 3}}});
        const auto read = w.read();
        const auto& entities = read.state.level(overworld).entities;
        require(entities.size() == 2 && read.state.players.size() == 1 && read.state.players[0].shoulders.size() == 1, all(read));
        require(entities[0].uuid != Uuid{key.hi, key.lo} && read.state.players[0].shoulders[0].uuid != Uuid{5, 3}, "own identities");
        named(read, "minecraft:item: entity identity (chunk (0,0) entry 0: the UUID of a player; a new one was given)");
        named(read, "player " + w.stem + ": entity identity (a parrot on a shoulder with a UUID in use; a new one was given)");
    }
}

CIRCUIT_TEST("a vehicle survives unreadable advancements and an unreadable newest file") {
    for (const auto* release : {"java-1.21.4", "java-1.21.8"}) {
        Saved w(release);
        w.aboard({5, 4});
        w.write();
        const auto json = w.world / "advancements" / (w.stem + ".json");
        const std::string text = std::format(R"({{"minecraft:story/root":{{"criteria":{{"crafting_table":"now"}},"done":true}},"DataVersion":{}}})",
                                             w.items.bundle.data_version);
        std::ofstream(json, std::ios::binary | std::ios::trunc) << text;
        auto read = w.read();
        require(read.state.players.size() == 1 && read.state.players[0].saved_boat.size() == 1, all(read));
        named(read, "player " + w.stem + ": advancements of a player (minecraft:story/root: malformed)");
        require(!all(read).contains("vehicle"), all(read));

        // An empty JSON object, and a file whose player cannot be read.
        std::ofstream(json, std::ios::binary | std::ios::trunc) << "{}";
        read = w.read();
        require(read.state.players.size() == 1 && read.state.players[0].saved_boat.size() == 1, all(read));
        named(read, "advancements of a player (malformed");
        const auto old = w.file().string() + "_old";
        fs::copy_file(w.file(), old);
        fs::resize_file(w.file(), fs::file_size(w.file()) / 2);
        read = w.read();
        require(read.state.players.size() == 1 && read.state.players[0].saved_boat.size() == 1, all(read));
        named(read, "newest save of a player (");

        // What an official server leaves behind after it read the older file.
        fs::rename(w.file(), w.world / "playerdata" / (w.stem + "_corrupted_2026-12-24_15-45-01.dat"));
        read = w.read();
        require(read.state.players.size() == 1 && read.state.players[0].saved_boat.size() == 1, all(read));
        named(read, "newest save of a player (no such file; the save before it was read)");
        require(!all(read).contains("without a player"), all(read));
        std::ofstream(old, std::ios::binary | std::ios::trunc) << "broken";
        read = w.read();
        require(read.state.players.empty(), "nothing is left");
        named(read, "player " + w.stem + ": player (");
    }
}
} // namespace
