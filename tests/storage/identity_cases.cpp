// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/entity/identity.hpp>
#include <circuit/entity/identity_index.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/engine.hpp>
#include <circuit/storage/world_directory.hpp>
#include <algorithm>
#include <array>

namespace {
using namespace circuit::test;
using namespace circuit::entity;
namespace storage = circuit::storage;
constexpr Uuid world_namespace{11, 29};
constexpr std::uint64_t prefix = 0x0043697263756974ULL;

// The old dump at tick four has one saved, one returning and one live
// entity. Use external assignments to exercise real collisions on birth.
void check_birth_and_return(const VersionBundle& bundle, const WorldDump& world, const IdentityPlan& plan) {
    constexpr std::array candidates{
        Uuid{0xd7247cc049c18669ULL, 0xb7746374940f7bd2ULL}, Uuid{0x92644c8b0cf68e1bULL, 0xb2f9e735b669b31fULL},
        Uuid{0xd9fc97270fd2858dULL, 0xb4b4db84dd12a91cULL}, Uuid{0x2898fa0188ed80b2ULL, 0x82d0f5c9f57d9ffdULL}};
    const auto ns = plan.world_namespace;
    const EntityId next{world.next_entity_id};
    auto ids = plan.identities;
    auto occupied = restore_occupied_uuids(world, ns, ids).value();
    const auto birth = [&] { return birth_identity(ns, next, [&](Uuid u) { return occupied.contains(u); }); };
    const auto newborn = birth().value();
    require(newborn == Identity{next, candidates[0]}, "birth after migration");
    const auto returning = ids.at(1);
    require(returning.id == EntityId{2}, "saved identity before return");

    // A command spawns an item before the return phase takes the next id.
    circuit::oracle::Oracle restored(bundle, 7, world);
    restored.advance({{11, SpawnItem{{2.5, 30, 2.5}, {}, {items::stone, 1}}}});
    const auto after = restored.dump();
    const auto* returned = entity_in(after, {5});
    require(after.next_entity_id == 6 && entity_in(after, next) && returned && !returned->returns &&
            !entity_in(after, returning.id), "birth and return share the global counter");
    ids.at(1) = returning.rekey({5}).value();
    require(ids.at(1).uuid == returning.uuid, "return preserves the migration UUID");
    ids.push_back(newborn);
    occupied.insert(newborn.uuid);
    require(restore_occupied_uuids(after, ns, ids) == occupied, "only birth adds a reservation");
    require(!restore_occupied_uuids(after, ns, plan.identities), "old logical ids cannot be restored");
    require(!restore_occupied_uuids(after, {}, ids), "missing namespace");

    ids = plan.identities;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        ids[i].uuid = candidates[i];
        occupied = restore_occupied_uuids(world, ns, ids).value();
        require(birth() == Identity{next, candidates[i + 1]}, "first free candidate in order");
    }
    std::ranges::reverse(ids);
    require(restore_occupied_uuids(world, ns, ids) == occupied, "reservation order independent");
    const std::array players{PlayerKey{candidates.back().high, candidates.back().low}};
    occupied = restore_occupied_uuids(world, ns, ids, players).value();
    const auto before = occupied;
    require(!birth() && !birth() && occupied == before, "four collisions have no side effects");
    require(ids.front().rekey(next).value().uuid == candidates[2], "external UUID preserved even when all candidates are taken");
}

template <class F>
bool invalid_state(F&& check) {
    try {
        check();
    } catch (const std::invalid_argument&) {
        return true;
    }
    return false;
}

void check_upgrade(const VersionBundle& bundle, const WorldDump& world, const IdentityPlan& plan, const CommittedTail& tail) {
    const auto& source = plan.source;
    const storage::Checkpoint old{source.bundle_id, source.rules_id, 7, world, {{"players", {std::byte{42}}}}};
    const auto bytes = storage::encode_checkpoint(old);
    const auto hash = storage::sha256_hex(bytes);
    const storage::CheckpointLimits expected{.expected_entity_namespace = world_namespace};
    require(storage::encode_checkpoint(storage::decode_checkpoint(bytes).value()) == bytes, "legacy bytes unchanged");
    require(!storage::decode_checkpoint(bytes, expected), "an old checkpoint cannot replace an upgraded one");
    require(!storage::upgrade_format_53(bytes, source.checkpoint_sha256, source, tail, world_namespace),
            "replay base hash does not certify tail bytes");
    auto other = old;
    ++other.seed;
    require(!storage::upgrade_format_53(storage::encode_checkpoint(other), hash, source, tail, world_namespace),
            "same tick and ids in another world");
    other = old;
    other.bundle_id = old.bundle_id == "java-1.21.4" ? "java-1.21.8" : "java-1.21.4";
    const auto wrong = storage::encode_checkpoint(other);
    require(!storage::upgrade_format_53(wrong, storage::sha256_hex(wrong), source, tail, world_namespace),
            "tail and source bundles differ");
    const std::array reserved{PlayerKey{prefix, 2}};
    require(!storage::upgrade_format_53(bytes, hash, source, tail, world_namespace, reserved), "reserved player outside dump");
    require(!storage::upgrade_format_53(bytes, hash, source, std::nullopt, world_namespace), "no tail commitment");
    const auto upgraded = storage::upgrade_format_53(bytes, hash, source, tail, world_namespace).value();
    auto wanted = old;
    wanted.state.entity_namespace = world_namespace;
    for (auto& level : wanted.state.levels)
        for (auto& e : level.entities) e.uuid = {prefix, e.id.value};
    require(upgraded == wanted && restore_occupied_uuids(upgraded.state).value().size() == 3,
            "saved, returning and live entities upgraded without altering seed or extras");
    const auto file = storage::encode_checkpoint(upgraded);
    require(file.at(11) == std::byte{54} && storage::decode_checkpoint(file, expected) == upgraded, "identity round trip");
    require(!storage::decode_checkpoint(file, {.expected_entity_namespace = Uuid{1, 2}}), "wrong world namespace");
    require(!storage::upgrade_format_53(file, storage::sha256_hex(file), source, tail, world_namespace) &&
            !plan_format_53(upgraded.state, source, tail, world_namespace), "no second upgrade");
    require(invalid_state([&] { circuit::oracle::Oracle oracle(bundle, upgraded.seed, upgraded.state); }),
            "legacy rules cannot run an identity snapshot");
    std::vector<std::vector<storage::ColumnSections>> sections;
    for (const auto& level : world.levels) sections.emplace_back(level.chunks.size());
    storage::SectionCache cache;
    require(storage::encode_checkpoint(upgraded, sections, bundle, &cache) == file, "section cache preserves identities");

    auto changed = upgraded;
    auto& state = changed.state;
    state.entity_namespace = Uuid{1, 2};
    require(digest(state) != digest(upgraded.state) && first_difference(state, upgraded.state).contains("entity_namespace") &&
            circuit::runtime::persistence_between(upgraded.state, state) == circuit::runtime::PersistenceChanges{true, {}, {}},
            "namespace changes the world header alone");
    state.entity_namespace = world_namespace;
    auto& returning = state.level(DimensionId::overworld).entities.at(0);
    returning.uuid = {5, 6};
    require(digest(state) != digest(upgraded.state) && first_difference(state, upgraded.state).contains("uuid=") &&
            circuit::runtime::persistence_between(upgraded.state, state) ==
                circuit::runtime::PersistenceChanges{false, {}, {{DimensionId::overworld, {}}}},
            "UUID changes the owning column");
    require(!restore_occupied_uuids(state, world_namespace, plan.identities), "stored UUIDs override stale plans");
    returning.id = {state.next_entity_id++};
    returning.returns = 0;
    const auto rekeyed = storage::decode_checkpoint(storage::encode_checkpoint(changed), expected).value();
    require(rekeyed == changed && restore_occupied_uuids(rekeyed.state).value().contains({5, 6}),
            "return under a new logical id preserves the external UUID");

    returning.uuid = {prefix, 1};
    require(invalid_state([&] { storage::encode_checkpoint(changed); }), "duplicate UUID across levels");
    returning.uuid = {};
    require(invalid_state([&] { storage::encode_checkpoint(changed, sections, bundle, &cache); }), "missing UUID");
    state.entity_namespace.reset();
    require(invalid_state([&] { storage::encode_checkpoint(changed); }), "no downgrade by clearing only the namespace");
}

CIRCUIT_TEST("entity identity: legacy inactive zeros and empty stack metadata survive both checkpoint envelopes") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        circuit::oracle::Oracle oracle(bundle, 7);
        Admissions admit;
        oracle.advance(admit({ticket(1, {}, 0)}));
        oracle.advance(admit({SummonEntity{"minecraft:snowball", {3.5, 12.0, 3.5}, {}}}));
        storage::Checkpoint cp{version, std::string(bundle.rules->id), 7, oracle.dump(), {}};
        auto& record = cp.state.level(DimensionId::overworld).entities.at(0);
        EntityFields fields;
        fields.stack = {items::stone, 0, 4};
        fields.last_dy = -0.0;
        fields.yaw = -0.0f;
        require(record.restore_fields(record.kind, fields) && !entity_payload_fault(record), "old valid inactive fields");
        require(entity_payload(record) == pack_stack(fields.stack), "legacy trace payload");
        for (bool persistent : {false, true}) {
            if (persistent) {
                cp.state.entity_namespace = world_namespace;
                record.uuid = {5, 7};
            }
            const auto bytes = storage::encode_checkpoint(cp);
            const auto restored = storage::decode_checkpoint(bytes).value();
            const auto saved = restored.state.overworld().entities.at(0).fields();
            require(saved.stack == fields.stack && std::signbit(saved.last_dy) && std::signbit(saved.yaw),
                    "preserved empty stack and sign bits");
            require(cp == restored && digest(cp.state) == digest(restored.state) &&
                    storage::encode_checkpoint(restored) == bytes, "re-encoding preserves the bytes");
        }
        fields.stack.count = 1;
        require(!record.restore_fields(record.kind, fields), "nonempty foreign stack refused");
    }
}

CIRCUIT_TEST("entity identity: an empty upgraded checkpoint cannot enter a legacy directory") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        const storage::Checkpoint old{version, std::string(bundle.rules->id), 7, circuit::oracle::Oracle(bundle, 7).dump(), {}};
        auto upgraded = old;
        upgraded.state.entity_namespace = Uuid{};
        require(invalid_state([&] { storage::encode_checkpoint(upgraded); }), "empty namespace");
        upgraded.state.entity_namespace = world_namespace;
        const auto file = storage::encode_checkpoint(upgraded);
        require(storage::decode_checkpoint(file) == upgraded, "empty world keeps its namespace");
        MemoryFilesystem fs;
        const Path root = "/world";
        {
            storage::WorldDirectory dir(fs, root, version, old.rules_id);
            require(!dir.checkpoint(upgraded) && !dir.logging(), "cannot create a legacy world with UUIDs");
            dir.checkpoint(old).value();
            dir.checkpoint(old).value();
            const auto pending = dir.begin_checkpoint(0).value();
            require(!dir.finish_checkpoint(pending, file), "encoded snapshot cannot bypass the directory check");
        }
        const auto current = root / storage::checkpoint_name(0, 2);
        auto damaged = fs.crashed();
        damaged.bytes(current)->at(11) = std::byte{55};
        const auto fallback = storage::WorldDirectory(damaged, root, version, old.rules_id).recover().value().value();
        require(fallback.checkpoint == old && !fallback.notes.empty(), "a damaged legacy version byte still allows fallback");

        // Bind the current entry to a complete format 54 file, retaining
        // the previous format 53 checkpoint as a tempting fallback.
        auto& manifest = *fs.bytes(root / "manifest");
        const auto old_hash = storage::sha256_hex(*fs.bytes(current));
        const auto at = std::ranges::search(manifest, std::as_bytes(std::span(old_hash)));
        require(!at.empty(), "old manifest entry");
        const auto new_hash = storage::sha256_hex(file);
        std::ranges::copy(std::as_bytes(std::span(new_hash)), at.begin());
        *fs.bytes(current) = file;
        storage::WorldDirectory dir(fs, root, version, old.rules_id);
        const auto result = dir.recover();
        require(!result && result.error().contains("newer checkpoint"), "no fallback across an upgrade boundary");
    }
}

CIRCUIT_TEST("entity identity: require the committed tail even after a clean format 53 recovery") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        circuit::oracle::Oracle oracle(bundle, 7);
        Admissions admit;
        const auto levels = [](auto i) { return i == 1 ? DimensionId::overworld : DimensionId::the_nether; };
        oracle.advance(admit({ticket(1, {}, 0), ticket(2, {}, 0), ticket(3, {5, 0}, 0)}, levels));
        const SpawnItem item{{4.5, 12, 4.5}, {}, {items::stone, 3}};
        oracle.advance(admit({item, item, SpawnItem{{84.5, 12, 4.5}, {}, {items::stone, 1}}}, levels));
        oracle.advance(admit({RemoveTicket{1}, RemoveTicket{2}}, levels));
        const storage::Checkpoint base{version, std::string(bundle.rules->id), 7, oracle.dump(), {}};
        MemoryFilesystem fs;
        const Path root = "/world";
        const auto segment = root / storage::segment_name(3, 1);
        std::size_t header;
        {
            storage::WorldDirectory dir(fs, root, version, base.rules_id);
            dir.checkpoint(base).value();
            header = fs.bytes(segment)->size();
            dir.append({4, admit({ticket(4, {}, 0)})}, true).value();
        }
        const auto& bytes = *fs.bytes(root / storage::checkpoint_name(3, 1));
        require(bytes.at(8) == std::byte{} && bytes.at(9) == std::byte{} && bytes.at(10) == std::byte{} &&
                bytes.at(11) == std::byte{53}, "format 53 fixture");
        const LegacySource source{53, version, base.rules_id, storage::sha256_hex(*fs.bytes(root / "manifest")),
                                  storage::sha256_hex(bytes)};
        const CommittedTail tail{source.manifest_sha256, 4};
        const auto replay = [&] {
            storage::WorldDirectory dir(fs, root, version, base.rules_id);
            const auto recovery = dir.recover().value().value();
            require(recovery.notes.empty(), "neither history reports a torn record");
            circuit::oracle::Oracle restored(bundle, 7, recovery.checkpoint.state);
            for (const auto& input : recovery.inputs) restored.advance(input.commands);
            return restored.dump();
        };
        auto world = replay();
        const auto* waiting = entity_in(world, {2});
        require(world.time == 4 && waiting && waiting->returns == 5, "overworld item awaits return");
        const auto& nether = world.level(DimensionId::the_nether);
        const auto saved = std::ranges::find(nether.chunks, ChunkPos{}, &WorldDump::Chunk::pos);
        const auto live = std::ranges::find(nether.chunks, ChunkPos{5, 0}, &WorldDump::Chunk::pos);
        require(nether.entities.size() == 2 && saved != nether.chunks.end() && saved->level == ChunkLevel::unloaded &&
                live != nether.chunks.end() && live->level == ChunkLevel::entity_ticking,
                "one saved item and one active item");
        const auto plan = plan_format_53(world, source, tail, world_namespace).value();
        const std::vector<Identity> expected{{{1}, {prefix, 1}}, {{2}, {prefix, 2}}, {{3}, {prefix, 3}}};
        require(plan == IdentityPlan{source, 4, world_namespace, expected}, "all levels in logical order");
        check_birth_and_return(bundle, world, plan);
        check_upgrade(bundle, world, plan, tail);
        const std::array reserved{PlayerKey{prefix, 1}};
        require(!plan_format_53(world, source, tail, world_namespace, reserved), "saved entity conflicts with player");
        std::ranges::reverse(world.levels);
        for (auto& level : world.levels) std::ranges::reverse(level.entities);
        require(plan_format_53(world, source, tail, world_namespace) == plan, "storage order independent");

        fs.bytes(segment)->resize(header);
        const auto short_world = replay();
        require(short_world.time == 3 && !plan_format_53(short_world, source, tail, world_namespace),
                "a missing whole record must block the plan");
    }
}

CIRCUIT_TEST("entity identity: reject absent, mismatched or unsupported migration evidence") {
    WorldDump world;
    world.next_entity_id = 1;
    const LegacySource source{53, "java-1.21.4", "circuit-reference-rules-v12", std::string(64, 'a'), std::string(64, 'b')};
    const CommittedTail tail{source.manifest_sha256, 0};
    const auto plan = [&](const auto& from) { return plan_format_53(world, from, tail, world_namespace); };
    require(plan(source).value().identities.empty(), "tick zero with a commitment is valid");
    require(!plan_format_53(world, source, std::nullopt, world_namespace), "missing independent commitment");
    require(!plan_format_53(world, source, tail, {}), "unspecified namespace");
    auto changed = source;
    changed.manifest_sha256 = source.checkpoint_sha256;
    require(!plan(changed), "another manifest at the same tick");
    changed = source;
    changed.checkpoint_sha256.clear();
    require(!plan(changed), "missing base digest");
    changed = source;
    changed.checkpoint_sha256.back() = 'g';
    require(!plan(changed), "invalid base digest");
    changed = source;
    changed.format = 52;
    require(!plan(changed), "another format");
    changed = source;
    changed.rules_id += "-unknown";
    require(!plan(changed), "unavailable rules");
    changed = source;
    changed.bundle_id = "unknown";
    require(!plan(changed), "unavailable bundle");
    world.time = 1;
    require(!plan(source), "replayed past the committed tick");
}

CIRCUIT_TEST("entity identity: check full width ids, mapping coverage and global occupancy") {
    WorldDump world;
    constexpr std::uint64_t high = (1ULL << 32) + 1;
    world.next_entity_id = high + 1;
    world.level(DimensionId::overworld).entities.emplace_back().id = {1};
    world.level(DimensionId::the_nether).entities.emplace_back().id = {high};
    const std::array identities{Identity{{1}, {prefix, 1}}, Identity{{high}, {prefix, high}}};
    const auto valid = [&](const auto& entries) { return validate_identities(world, entries).has_value(); };
    require(valid(identities), "full logical ids");
    const Identity imported{{high}, {42, 5}};
    require(valid(std::array{identities.front(), imported}), "a distinct external UUID");
    require(!valid(std::array{imported}), "missing entity");
    require(!valid(std::array{identities.front(), imported, imported}), "repeated assignment");
    require(!valid(std::array{identities.front(), imported, Identity{{2}, {8, 9}}}), "orphan assignment");
    require(!valid(std::array{identities.front(), Identity{{high}, {}}}), "nil UUID");
    require(!valid(std::array{identities.front(), Identity{{high}, {prefix, 1}}}), "duplicate UUID");
    const PlayerKey player{prefix, high};
    require(!validate_identities(world, identities, std::array{player}), "reserved player");
    world.players.emplace_back().player = player;
    require(!valid(identities), "inventory");
    world.players.clear();
    world.maps.emplace_back().holders.push_back({player});
    require(!valid(identities), "map holder");
    world.maps.clear();
    auto& level = world.levels.front();
    level.block_entities.emplace_back().second.viewers.push_back(player);
    require(!valid(identities), "container viewer");
    level.block_entities.clear();
    level.presences.emplace_back().player = player;
    require(!valid(identities), "presence in another level");
    level.presences.clear();
    level.entities.front().id = {high};
    require(!valid(identities), "duplicate logical id across levels");
    level.entities.front().id = {0};
    require(!valid(std::array{Identity{{0}, {prefix, 1}}, imported}), "zero logical id");
    level.entities.front().id = {1};
    world.next_entity_id = high;
    require(!valid(identities), "logical id not allocated");
    world.next_entity_id = 0;
    require(!valid(identities), "wrapped allocator");
}
CIRCUIT_TEST("entity identity: full width birth vectors and bounded retries") {
    constexpr Uuid ns{0x8000000000000001ULL, 0xf23456789abcdef0ULL};
    constexpr EntityId first{0xfedcba9876543210ULL};
    const auto free = [](Uuid) { return false; };
    const Identity expected{first, {0xfa1e81c54b758721ULL, 0xb2af954930788ba5ULL}};
    require(birth_identity(ns, first, free) == expected, "big-endian namespace halves and first id");
    require(birth_identity(world_namespace, first, free).value().uuid != expected.uuid, "world namespace separates births");
    require(birth_identity(ns, {UINT64_MAX - 1}, free).value().uuid == Uuid{0x355222e5a50d876bULL, 0xb53a87995de69dd4ULL},
            "last id with a representable successor");
    std::vector<Uuid> attempts;
    const auto full = [&](Uuid candidate) {
        attempts.push_back(candidate);
        return true;
    };
    require(!birth_identity({}, first, full) && !birth_identity(ns, {}, full) &&
            !birth_identity(ns, {UINT64_MAX}, full) && !birth_identity(ns, first, {}), "invalid birth inputs");
    require(attempts.empty(), "reject invalid inputs before querying occupancy");
    require(!birth_identity(ns, first, full) && attempts.size() == 4 && attempts.front() == expected.uuid,
            "stop after four attempts");
    for (const auto uuid : attempts)
        require((uuid.high & 0xf000) == 0x8000 && (uuid.low >> 62) == 2, "version 8 and RFC variant");
}

CIRCUIT_TEST("a trident cannot change its owner between a distant player and a mob") {
    WorldDump w;
    w.entity_namespace = world_namespace;
    w.next_entity_id = 3;
    constexpr Uuid identity{51, 77};
    constexpr PlayerKey player{identity.high, identity.low};
    auto& projectile = w.level(DimensionId::overworld).entities.emplace_back(EntityKind::trident);
    projectile.id = {1};
    projectile.uuid = {12, 9};
    auto& shot = projectile.trident();
    shot.projectile = {items::trident, 1, 2};
    shot.mob_owner = identity;
    auto& away = w.level(DimensionId::the_nether);
    auto& mob = away.entities.emplace_back(EntityKind::drowned);
    mob.id = {2};
    mob.uuid = identity;
    require(restore_occupied_uuids(w).has_value(), "the matching mob can be in another dimension");
    shot.mob_owner = {};
    shot.owner = player;
    shot.pickup = 1;
    require(!restore_occupied_uuids(w), "an absent player cannot share a UUID with the mob");
    away.entities.clear();
    require(restore_occupied_uuids(w).value().contains(identity), "the projectile retains a player reservation");
    shot.owner = {};
    shot.mob_owner = identity;
    shot.pickup = 0;
    require(!restore_occupied_uuids(w, std::array{player}), "externally reserved offline player");
    w.players.emplace_back().player = player;
    require(!restore_occupied_uuids(w), "persisted inventory owner");
    w.players.clear();
    away.presences.emplace_back().player = player;
    require(!restore_occupied_uuids(w), "online in another level");
    away.presences.front().player = {51, 78};
    require(restore_occupied_uuids(w).has_value(), "an unrelated player and departed mob do not conflict");
}

CIRCUIT_TEST("mob arrow references survive removal, rejoin and cross-level reservations") {
    WorldDump w;
    w.entity_namespace = world_namespace;
    w.next_entity_id = 5;
    const auto owner = birth_identity(world_namespace, {5}, [](Uuid) { return false; }).value().uuid;
    const PlayerKey player{owner.high, owner.low};
    // Establish both levels before retaining a reference to either one.
    w.level(DimensionId::overworld);
    auto& away = w.level(DimensionId::the_nether);
    auto& arrows = w.level(DimensionId::overworld).entities;
    for (std::uint64_t i = 1; i <= 2; ++i) {
        auto& e = arrows.emplace_back(EntityKind::arrow);
        e.id = {i};
        e.uuid = {21, i};
        auto& shot = e.arrow().shot.emplace();
        shot.set_mob_owner(owner);
        shot.has_origin = shot.pickup_disabled = true;
        shot.weapon = {items::bow, 1};
    }
    auto& other = away.entities.emplace_back(EntityKind::trident);
    other.id = {3};
    other.uuid = {22, 3};
    other.trident().mob_owner = owner;
    other.trident().projectile = {items::trident, 1};
    auto& shooter = away.entities.emplace_back(EntityKind::skeleton);
    shooter.id = {4};
    shooter.uuid = owner;
    require(restore_occupied_uuids(w).value().size() == 4, "multiple references to one live mob are valid");
    IdentityIndex warm(w);
    warm.remove(owner);
    away.entities.pop_back();
    require(restore_occupied_uuids(w).value().size() == 4, "the missing shooter still reserves its identity");
    IdentityIndex cold(w);
    const PlayerPresence join{player, {}};
    for (auto* index : {&cold, &warm}) {
        index->begin(w);
        require(index->entity_occupied(owner) && !index->admit(join), "reconnect cannot steal an absent shooter");
        require(index->admit(PlayerPresence{{owner.high, owner.low + 1}, {}}), "distinct player admitted");
        require(index->birth({5}) != owner, "the first birth candidate is still referenced");
    }
    require(!restore_occupied_uuids(w, std::array{player}), "offline player collides with a mob reference");
    away.entities.clear();
    away.presences.emplace_back().player = player;
    require(!restore_occupied_uuids(w), "an away player cannot be an arrow mob owner");
    away.presences.clear();
    w.players.emplace_back().player = player;
    require(!restore_occupied_uuids(w), "inventory after logout still prevents aliasing");
    auto& inventory = w.players.front();
    inventory.player = {77, 88};
    inventory.profile.contact.attacker = owner;
    require(restore_occupied_uuids(w).has_value(), "a living attacker can share the shooter's identity");
    inventory.profile.contact.player = player;
    require(!restore_occupied_uuids(w), "detached player credit cannot alias a mob reference");
    inventory.profile.contact.player = {};
    require(restore_occupied_uuids(w).has_value(), "a released credit no longer blocks the owner");
    w.players.clear();
    arrows.front().arrow().shot->mob = false;
    arrows.front().arrow().shot->pickup_disabled = false;
    require(!restore_occupied_uuids(w), "projectiles cannot name a UUID as both player and mob");
    arrows.pop_back();
    cold.begin(w);
    require(!cold.entity_occupied(owner) && cold.admit(join), "last mob reference gone, matching player can rejoin");
    require(restore_occupied_uuids(w).value().contains(owner), "a lone player's arrow reserves that player for births");
    IdentityIndex rejoined(w);
    require(rejoined.admit(join) && rejoined.birth({5}) != owner, "player reservation is independent of entity admission");
}

CIRCUIT_TEST("entity identity: returning a newborn preserves both halves and requires a fresh id") {
    const Identity born = birth_identity(world_namespace, {22}, [](Uuid) { return false; }).value();
    const auto reloaded = born.rekey({30}).value();
    require(reloaded.id == EntityId{30} && reloaded.uuid == born.uuid, "first return");
    require(reloaded.rekey({UINT64_MAX - 1}).value().uuid == born.uuid, "full-width return");
    require(!reloaded.rekey({}) && !reloaded.rekey({22}) && !reloaded.rekey({30}) && !reloaded.rekey({UINT64_MAX}),
            "no zero, backwards, repeated or exhausted id");
    require(!Identity{{}, born.uuid}.rekey({1}) && !Identity{{1}, {}}.rekey({2}), "no invalid saved identity");
    require(born == Identity{{22}, {0x68fe5d9627ab88caULL, 0xb20eea5b25e4914cULL}}, "original identity unchanged");
}
} // namespace
