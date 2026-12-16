// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/storage/world_directory.hpp>
#include <limits>
#include <stdexcept>

namespace {
using namespace circuit::test;
namespace storage = circuit::storage;
using storage::Checkpoint;
using storage::WorldDirectory;
using circuit::protocol::Bytes;
constexpr auto ow = DimensionId::overworld;
constexpr auto releases = {"java-1.21.4", "java-1.21.8"};
constexpr circuit::entity::Uuid ns{17, 19};
constexpr ItemRotation angles{335.652008056640625f, -12.125f};
const Path root = "/rotation";

Checkpoint snapshot(const char* id, int base) {
    const auto& bundle = **BundleRegistry::select_for_simulation(id);
    const auto rules = base == 53 ? bundle.rules->id : base == 54 ? identity_rules : player_rules;
    Checkpoint c{id, std::string(rules), 7, {}, {}};
    if (base != 53) c.state.entity_namespace = ns;
    if (base == 55) {
        auto& player = c.state.players.emplace_back();
        player.player = {27, 4};
        player.avatar.emplace().pitch = 16.5f;
    }
    auto& l = c.state.level(ow);
    for (int i : {0, 1}) {
        l.chunks.push_back({{i, 0}, 1, ChunkLevel::unloaded, 34, 34});
        auto& e = l.entities.emplace_back();
        e.id = {++c.state.next_entity_id};
        if (base != 53) e.uuid = {9, e.id.value};
        e.position = {16.0 * i + 0.25, 10, 1};
        e.item().stack = {items::stone, 1};
    }
    ++c.state.next_entity_id;
    return c;
}

void check(const Checkpoint& expected, const Checkpoint& actual) {
    require(actual == expected && digest(actual.state) == digest(expected.state), "same snapshot and digest");
    for (std::size_t i = 0; i < expected.state.overworld().entities.size(); ++i)
        require(expected.state.overworld().entities[i].item().rotation.bits() == actual.state.overworld().entities[i].item().rotation.bits(),
                "exact rotation bits");
}

bool refused(const Checkpoint& c) {
    try {
        storage::encode_checkpoint(c);
        return false;
    } catch (const std::invalid_argument&) {
        return true;
    }
}

Bytes reseal(Bytes bytes) {
    bytes.resize(bytes.size() - 32);
    const auto hex = storage::sha256_hex(bytes);
    for (std::size_t i = 0; i < hex.size(); i += 2) bytes.push_back(std::byte(std::stoi(hex.substr(i, 2), nullptr, 16)));
    return bytes;
}

CIRCUIT_TEST("item rotation extends each checkpoint base only for nondefault bits") {
    for (auto id : releases) for (int base : {53, 54, 55}) {
        auto c = snapshot(id, base);
        const auto old = storage::encode_checkpoint(c);
        require(old[11] == std::byte(base), "original wire version");
        const auto& b = **BundleRegistry::select_for_replay(id, c.rules_id);
        std::vector<std::vector<storage::ColumnSections>> sections(1);
        sections.front().resize(2);
        auto& rotation = c.state.level(ow).entities.back().item().rotation;
        for (auto value : {angles, ItemRotation{-0.0f, 0.0f}, ItemRotation{0.0f, -0.0f}}) {
            rotation = value;
            const auto bytes = storage::encode_checkpoint(c);
            require(bytes[11] == std::byte{56} && bytes[15] == std::byte(base) &&
                    bytes == storage::encode_checkpoint(c, sections, b, nullptr), "same extended envelope on both encoding paths");
            const auto restored = storage::decode_checkpoint(bytes).value();
            check(c, restored);
            require(storage::encode_checkpoint(restored) == bytes, "byte-stable round trip");
            require(!storage::decode_checkpoint(bytes, {.expected_entity_namespace = circuit::entity::Uuid{5, 8}}), "wrong namespace");
            const auto migrated = storage::upgrade_format_53(bytes, storage::sha256_hex(bytes), {}, {}, ns);
            require(!migrated && migrated.error() == "expected format 53", "an extension is never a migration source");
            for (int other : {52, 53, 54, 55, 56, 57}) {
                if (other == base) continue;
                auto changed = bytes;
                changed[15] = std::byte(other);
                require(!storage::decode_checkpoint(reseal(changed)), "unknown, nested or mismatched base");
            }
        }
        rotation = {};
        require(storage::encode_checkpoint(c) == old, "last angle gone restores original bytes");
        rotation.pitch = std::numeric_limits<float>::infinity();
        require(refused(c), "nonfinite item rotation");
        rotation = angles;
        c.bundle_id = "unknown";
        require(refused(c), "unknown bundle");
    }
}

CIRCUIT_TEST("item rotation checks rules without narrowing historical UUID snapshots") {
    auto c = snapshot("java-1.21.4", 54);
    c.rules_id = BundleRegistry::select_for_simulation(c.bundle_id).value()->rules->id;
    const auto bytes = storage::encode_checkpoint(c);
    require(bytes[11] == std::byte{54} && storage::decode_checkpoint(bytes) == c, "v12 with the old explicit UUID layout");
    c.state.level(ow).entities[0].item().rotation = angles;
    require(refused(c), "extension requires the persistent rules for UUIDs");
    auto legacy = snapshot("java-1.21.8", 53);
    legacy.state.level(ow).entities[1].item().rotation = angles;
    legacy.rules_id = identity_rules;
    require(refused(legacy), "persistent rules require a namespace");
}

CIRCUIT_TEST("item rotation rejects corrupt enhanced records and redundant markers") {
    using namespace storage::detail;
    auto c = snapshot("java-1.21.8", 54);
    auto& level = c.state.level(ow);
    level.chunks.pop_back();
    level.entities.pop_back();
    const auto empty = encode_header(c, {54, true});
    require(decode_header(empty, {}) && !storage::decode_checkpoint(empty), "only a split header can defer validation");
    level.entities.front().item().rotation = angles;
    const auto saved = encode_column(level, 54);
    const ChunkKey key{ow, {}};
    require(decode_column(saved, key, 54) == level, "ordinary enhanced column");
    require(!decode_column(saved, key, 53), "different base layout");
    const auto pair = [](ItemRotation value) {
        return circuit::protocol::Writer{}.f32(value.yaw).f32(value.pitch).take();
    };
    for (auto bad : {ItemRotation{}, ItemRotation{0, std::numeric_limits<float>::infinity()},
                    ItemRotation{std::numeric_limits<float>::quiet_NaN(), 0}}) {
        auto bytes = saved;
        auto position = std::ranges::search(bytes, pair(angles));
        require(!position.empty(), "two adjacent floats");
        std::ranges::copy(pair(bad), position.begin());
        require(!decode_column(bytes, key, 54), "nonfinite or empty extended payload");
    }
}

CIRCUIT_TEST("item rotation survives direct and column recovery under the original namespace") {
    for (auto id : releases) for (int base : {53, 54, 55}) for (bool columns : {false, true}) {
        auto c = snapshot(id, base);
        const auto world = c.state.entity_namespace;
        MemoryFilesystem fs;
        WorldDirectory dir(fs, root, id, c.rules_id, world);
        const auto save = [&] { return columns ? dir.checkpoint_columns(c) : dir.checkpoint(c); };
        save().value();
        c.state.level(ow).entities.front().item().rotation.pitch = std::numeric_limits<float>::quiet_NaN();
        require(!save(), "refuse invalid state before publishing");
        c.state.level(ow).entities.front().item().rotation = angles;
        save().value();
        auto disk = fs.crashed();
        const auto recovered = WorldDirectory(disk, root, id, c.rules_id, world).recover().value().value();
        require(recovered.notes.empty() && recovered.inputs.empty(), "latest snapshot selected");
        check(c, recovered.checkpoint);
        if (world) require(!WorldDirectory(disk, root, id, c.rules_id, circuit::entity::Uuid{1, 4}).recover(), "namespace mismatch");
    }
}

CIRCUIT_TEST("item rotation transfers from the saved header to the first loaded column") {
    for (auto id : releases) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, identity_rules);
        WorldDump start;
        start.entity_namespace = ns;
        start.next_entity_id = 1;
        auto engine = restore_engine(bundle, 7, start);
        Admissions admit;
        engine->advance(admit({AddTicket{1, {}, 0, TicketType::unknown, 33}}));
        Checkpoint c{id, std::string(identity_rules), 7, engine->dump(), {}};
        auto& drop = c.state.level(ow).entities.emplace_back();
        drop.id = {c.state.next_entity_id++};
        drop.uuid = {31, 76};
        drop.position = {16.25, 10, 1};
        drop.item().stack = {items::stone, 1};
        drop.item().rotation = angles;
        MemoryFilesystem fs;
        WorldDirectory dir(fs, root, id, c.rules_id, ns);
        const auto save = [&](const Checkpoint& snapshot) {
            dir.checkpoint_columns(snapshot).value();
            auto copy = fs.crashed();
            const auto saved = WorldDirectory(copy, root, id, c.rules_id, ns).recover().value().value();
            require(saved.notes.empty() && saved.inputs.empty(), "latest generation");
            check(snapshot, saved.checkpoint);
            return restore_engine(bundle, 7, saved.checkpoint.state);
        };
        engine = save(c);
        require(!engine->entity(ow, drop.id), "waiting before generation");
        const auto commands = admit({AddTicket{2, {1, 0}, 0, TicketType::unknown, 33}});
        dir.append({engine->time() + 1, commands}, true).value();
        engine->advance(commands);
        dir.mark_dirty(engine->time(), engine->persistence().columns);
        engine = save({id, c.rules_id, 7, engine->dump(), {}});
        const auto attached = engine->entity(ow, drop.id);
        require(attached && attached->uuid == drop.uuid && attached->item().rotation.bits() == angles.bits(),
                "the first attachment retains both identity and angles");
    }
}

CIRCUIT_TEST("item rotation marks a generation before splitting out reused and waiting columns") {
    using namespace storage::detail;
    for (auto id : releases) for (int base : {53, 54, 55}) {
        auto c = snapshot(id, base);
        auto& l = c.state.level(ow);
        MemoryFilesystem fs;
        std::set<std::string> damaged;
        const auto stage = [&](const ColumnIndex& old, const std::set<ChunkKey>* dirty) {
            return stage_columns(fs, root, 1, c, old, dirty, damaged).value();
        };
        bool unsupported{};
        const auto read = [&](const Bytes& bytes) {
            ColumnIndex index;
            unsupported = false;
            return load_columns(fs, root, 1, bytes, base, index, unsupported, damaged);
        };
        const auto original = stage({}, nullptr);
        const ChunkKey first{ow, {}}, other{ow, {1, 0}};
        const std::set<ChunkKey> changed{other}, none;
        l.entities[1].item().rotation = angles;
        const auto extended = stage(original.columns, &changed);
        require(extended.columns.at(first) == original.columns.at(first) && extended.columns.at(other) != original.columns.at(other),
                "only the rotated column changes");
        require(extended.bytes[7] == std::byte{1}, "ordinary topology");
        check(c, read(extended.bytes).value());
        const auto writes = fs.writes().size();
        const auto reused = stage(extended.columns, &none);
        require(reused.bytes == extended.bytes && fs.writes().size() == writes, "clean column still needs enhanced header");
        check(c, read(reused.bytes).value());
        const auto mismatched = [&](const storage::detail::Generation& generation, const ColumnIndex& with) {
            auto bytes = generation.bytes;
            const auto value = circuit::protocol::as_bytes(generation.columns.at(other));
            const auto slot = std::ranges::search(bytes, value);
            require(!slot.empty(), "found column reference");
            std::ranges::copy(circuit::protocol::as_bytes(with.at(other)), slot.begin());
            require(!read(bytes) && !unsupported, "known but inconsistent generation marker");
        };
        mismatched(original, extended.columns);
        mismatched(extended, original.columns);
        auto unknown = extended.bytes;
        const auto header = std::ranges::search(unknown, circuit::protocol::as_bytes("CIRCKPT"));
        require(!header.empty() && header.begin()[11] == std::byte{56}, "old readers see the extension before reading columns");
        header.begin()[15] = std::byte{57};
        require(!read(unknown) && unsupported, "unsupported base prevents fallback");

        l.chunks.pop_back();
        const auto waiting = stage({}, nullptr);
        require(waiting.bytes[7] == std::byte{2} && waiting.columns.size() == 1, "no invented destination");
        check(c, read(waiting.bytes).value());
        l.entities[1].item().rotation = {};
        const auto plain = stage(waiting.columns, &none);
        require(plain.columns == waiting.columns && plain.bytes != waiting.bytes, "waiting payload only changes the header");
        check(c, read(plain.bytes).value());
    }
}
} // namespace
