// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/framing.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/world_directory.hpp>
#include <limits>
#include <set>
#include <stdexcept>

namespace {
using namespace circuit::test;
namespace storage = circuit::storage;
namespace protocol = circuit::protocol;
using storage::Checkpoint;
using storage::WorldDirectory;
using protocol::Bytes;
constexpr auto ow = DimensionId::overworld;
constexpr auto nether = DimensionId::the_nether;
constexpr auto releases = {"java-1.21.4", "java-1.21.8"};
constexpr circuit::entity::Uuid ns{17, 19};
const Path root = "/animals";

Checkpoint initial(const char* id, EntityKind kind = EntityKind::chicken) {
    Checkpoint c{id, std::string(player_rules), 7, {}, {}};
    c.state.entity_namespace = ns;
    c.state.next_entity_id = 3;
    auto& level = c.state.level(ow);
    level.chunks.push_back({{-1, 0}, 1, ChunkLevel::unloaded, 34, 34});
    level.chunks.push_back({{0, 0}, 1, ChunkLevel::unloaded, 34, 34});
    auto& e = level.entities.emplace_back(kind);
    e.position = {-0.25, -64, 1};
    e.id = {1};
    e.uuid = {31, 41};
    e.seeded = true;
    e.own_random = (std::uint64_t{1} << 48) - 1;
    e.returns = 3;
    e.animal() = {{INT32_MIN, INT32_MAX, {}, true}, true};
    if (kind == EntityKind::chicken) e.animal().timers.egg_lay_time = -123456;
    auto& item = level.entities.emplace_back();
    item.position = {1, 0, 1};
    item.id = {2};
    item.uuid = {37, 43};
    item.item().stack = {items::stone, 1};
    return c;
}

void same(const Checkpoint& expected, const Checkpoint& actual) {
    require(expected == actual && digest(expected.state) == digest(actual.state), "all fields including persistent identities");
}

Bytes reseal(Bytes bytes) {
    bytes.resize(bytes.size() - 32);
    const auto hex = storage::sha256_hex(bytes);
    for (std::size_t i = 0; i < hex.size(); i += 2) bytes.push_back(std::byte(std::stoi(hex.substr(i, 2), nullptr, 16)));
    return bytes;
}

// Format 13 introduced the first explicit entity kind. A raw checkpoint
// can reach finish_checkpoint without going through the current writer.
Bytes legacy_entity(const char* id, std::string_view rules, EntityKind kind) {
    protocol::Writer body;
    body.varlong(0).varlong(2).varlong(0).varint(0).varlong(0); // tick, IDs, rules, day time
    body.varint(0).varint(0).varint(0).u8(0).i32(0).i32(0); // weather
    body.varint(1).u8(0).varlong(0).varlong(0).varlong(0).varlong(5).varint(0); // one level
    body.varint(1).i32(0).i32(0).varint(1).u8(0).u8(34).u8(34).varlong(0).varlong(0).varint(0); // column
    body.varint(0).varint(1).varlong(1).u8(static_cast<std::uint8_t>(kind)); // one entity
    body.f64(0.25).f64(4).f64(1).f64(0).f64(0).f64(0);
    Bytes empty;
    write_patch(empty, {});
    body.u16(items::stone).u8(1).u16(0).raw(empty).varint(0).varlong(0).boolean(false).u16(0);
    body.varint(0).varint(0).varint(0).varint(0).varint(0); // ticks, events, tickets, players, extras
    const auto data = protocol::deflate_bytes(body.bytes());
    protocol::Writer header;
    header.raw(protocol::as_bytes(std::string_view{"CIRCKPT\0", 8})).i32(13).string(id, 64).string(rules, 128).string(registry::id(), 64);
    header.i64(7).i64(0).i64(static_cast<std::int64_t>(body.bytes().size())).i64(static_cast<std::int64_t>(data.size())).raw(data);
    auto bytes = header.take();
    bytes.resize(bytes.size() + 32);
    return reseal(std::move(bytes));
}

CIRCUIT_TEST("stationary animal tags cannot enter a raw legacy checkpoint") {
    for (auto id : releases) {
        const std::string rules((**BundleRegistry::select_for_simulation(id)).rules->id);
        MemoryFilesystem fs;
        WorldDirectory dir(fs, root, id, rules);
        for (auto kind : {EntityKind::chicken, EntityKind::cow, EntityKind::sheep}) {
            const auto invalid = legacy_entity(id, rules, kind);
            require(!storage::decode_checkpoint(invalid) && !dir.finish_checkpoint(dir.begin_checkpoint(0).value(), invalid) &&
                    !fs.exists(root / "manifest"), "reject unsupported tags before publication");
        }
        const auto bytes = legacy_entity(id, rules, EntityKind::item);
        dir.finish_checkpoint(dir.begin_checkpoint(0).value(), bytes).value();
        auto disk = fs.crashed();
        const auto saved = WorldDirectory(disk, root, id, rules).recover().value().value();
        same(storage::decode_checkpoint(bytes).value(), saved.checkpoint);
    }
}

CIRCUIT_TEST("stationary animal checkpoints wrap only player snapshots and preserve independent markers") {
    using namespace storage::detail;
    for (auto id : releases) for (auto kind : {EntityKind::chicken, EntityKind::cow, EntityKind::sheep})
        for (bool sparse : {false, true}) for (bool rotated : {false, true}) {
            const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
            auto c = initial(id, kind);
            if (rotated) c.state.level(ow).entities.back().item().rotation.yaw = -0.0f;
            if (sparse) c.state.level(nether).sequences.emplace_back("minecraft:blocks/stone", RandomSequence{17, 42});
            const auto bytes = storage::encode_checkpoint(c);
            std::size_t offset = 11;
            require(bytes.at(offset) == std::byte{58}, "animal marker is outermost");
            if (sparse) require(bytes.at(offset += 4) == std::byte{57}, "sparse sequence marker");
            if (rotated) require(bytes.at(offset += 4) == std::byte{56}, "rotation marker");
            require(bytes.at(offset + 4) == std::byte{55}, "v14 base");
            same(c, storage::decode_checkpoint(bytes).value());

            std::vector<std::vector<storage::ColumnSections>> sections(c.state.levels.size());
            sections[0].resize(2);
            storage::SectionCache cache;
            require(storage::encode_checkpoint(c, sections, bundle, &cache) == bytes, "section snapshots use the same layout");
            auto stripped = bytes;
            stripped.erase(stripped.begin() + 8, stripped.begin() + 12);
            require(!storage::decode_checkpoint(reseal(stripped)), "older layouts never accept these kinds");
            auto duplicate = bytes;
            duplicate.insert(duplicate.begin() + 8, bytes.begin() + 8, bytes.begin() + 12);
            require(!storage::decode_checkpoint(reseal(duplicate)), "duplicate marker");
            for (auto wrong : {53, 54}) {
                auto invalid = bytes;
                invalid[offset + 4] = std::byte(wrong);
                require(!storage::decode_checkpoint(reseal(invalid)), "invalid base");
            }
            auto& saved = c.state.level(ow).entities;
            const auto uuid = saved.front().uuid;
            const auto stream = saved.front().own_random;
            saved.front().id = {c.state.next_entity_id++};
            saved.front().returns = 0;
            std::ranges::reverse(saved);
            const auto again = storage::decode_checkpoint(storage::encode_checkpoint(c)).value();
            same(c, again);
            const auto& returned = again.state.overworld().entities.back();
            require(returned.uuid == uuid && returned.own_random == stream, "a logical rekey never reseeds the animal");
            saved.pop_back();
            require(storage::encode_checkpoint(c) == encode_header(c, {55, rotated, sparse}), "last animal removes only 58");
            require(!storage::decode_checkpoint(encode_header(c, {55, rotated, sparse, true})), "superfluous animal marker");
        }
}

CIRCUIT_TEST("animal feeding uses marker 61 only with signed growth or an explicit cause") {
    using namespace storage::detail;
    for (auto id : releases) for (auto kind : {EntityKind::chicken, EntityKind::cow, EntityKind::sheep}) {
        auto c = initial(id, kind);
        auto& level = c.state.level(ow);
        auto& p = level.entities.front().animal();
        const auto original = storage::encode_checkpoint(c);
        const auto prior = saving_format(c).value();
        require(prior.wire() == 58 && !prior.feeding, "v1 animal payload");
        auto extra = prior;
        extra.feeding = true;
        require(!storage::decode_checkpoint(encode_header(c, extra)), "unused marker");
        p.forced_age = -35;
        auto forced = storage::encode_checkpoint(c);
        require(forced[11] == std::byte{61} && forced[15] == std::byte{58} && forced[19] == std::byte{55}, "nested markers");
        same(c, storage::decode_checkpoint(forced).value());
        bool refused{};
        try { (void)encode_header(c, prior); }
        catch (const std::invalid_argument&) { refused = true; }
        require(refused, "cannot strip growth at write time");
        for (int i : {8, 12}) {
            auto stripped = forced;
            stripped.erase(stripped.begin() + i, stripped.begin() + i + 4);
            require(!storage::decode_checkpoint(reseal(stripped)), "feeding needs both markers");
        }
        auto duplicate = forced;
        duplicate.insert(duplicate.begin() + 8, forced.begin() + 8, forced.begin() + 12);
        require(!storage::decode_checkpoint(reseal(duplicate)), "duplicate feeding marker");
        for (int version : {53, 54}) {
            auto wrong = forced;
            wrong[19] = std::byte(version);
            require(!storage::decode_checkpoint(reseal(wrong)), "player history required");
        }
        p.forced_age = 0;
        p.love_cause.emplace();
        const auto zero = storage::encode_checkpoint(c);
        require(zero != original && zero[11] == std::byte{61}, "explicit zero cause");
        same(c, storage::decode_checkpoint(zero).value());
        p.love_cause.reset();
        require(storage::encode_checkpoint(c) == original, "last feeding field removed");
        p.forced_age = INT32_MIN;
        p.love_cause = PlayerKey{UINT64_MAX, 1};
        level.entities.back().item().rotation.yaw = -0.0f;
        level.entities.back().item().command_summon = true;
        c.state.level(nether).sequences.emplace_back("minecraft:blocks/stone", RandomSequence{17, 42});
        const auto all = storage::encode_checkpoint(c);
        require(all[11] == std::byte{61} && all[15] == std::byte{59} && all[19] == std::byte{58} &&
                all[23] == std::byte{57} && all[27] == std::byte{56} && all[31] == std::byte{55}, "mixed layout");
        same(c, storage::decode_checkpoint(all).value());
    }
}

CIRCUIT_TEST("animal feeding columns validate presence and the complete causal UUID") {
    using namespace storage::detail;
    for (auto id : releases) {
        auto c = initial(id, EntityKind::cow);
        auto& level = c.state.level(ow);
        level.entities.pop_back();
        level.chunks.pop_back();
        auto& p = level.entities.front().animal();
        const ChunkKey key{ow, {-1, 0}};
        p.forced_age = INT32_MAX;
        p.love_cause = PlayerKey{1, UINT64_MAX};
        const auto bytes = encode_column(level, 55);
        require(bytes[11] == std::byte{61} && decode_column(bytes, key, 55) == level, "signed counter and cause");
        const auto expected = protocol::Writer{}.i32(INT32_MAX).boolean(true).uuid({1, UINT64_MAX}).take();
        const auto found = std::ranges::search(bytes, expected);
        require(!found.empty(), "feeding fields in the entity record");
        const auto at = static_cast<std::size_t>(found.begin() - bytes.begin());
        for (int flag : {0, 2}) {
            auto broken = bytes;
            broken[at + 4] = std::byte(flag);
            require(!decode_column(broken, key, 55), "trailing UUID or invalid boolean");
        }
        for (std::size_t n = 0; n < expected.size(); ++n)
            require(!decode_column(std::span{bytes}.first(at + n), key, 55), "truncated growth, flag or cause");
        p.love_cause.reset();
        auto redundant = encode_column(level, 55);
        require(decode_column(redundant, key, 55) == level, "growth only");
        std::fill_n(redundant.begin() + at, 4, std::byte{});
        require(!decode_column(redundant, key, 55), "last field disappeared but marker remains");
    }
}

CIRCUIT_TEST("stationary animal checkpoints reject invalid records before directory publication") {
    for (auto id : releases) {
        const auto reject = [&](auto mutate) {
            auto c = initial(id);
            mutate(c, c.state.level(ow).entities.front());
            bool refused = false;
            try { storage::encode_checkpoint(c); }
            catch (const std::invalid_argument&) { refused = true; }
            require(refused, "direct writer rejects invalid animal");
            MemoryFilesystem fs;
            WorldDirectory dir(fs, root, id, c.rules_id, c.state.entity_namespace);
            require(!dir.checkpoint(c) && !dir.checkpoint_columns(c) && !fs.exists(root / "manifest"),
                    "no invalid state in a manifest");
        };
        reject([](auto& c, auto&) { c.rules_id = identity_rules; });
        reject([](auto& c, auto&) { c.rules_id = BundleRegistry::select_for_simulation(c.bundle_id).value()->rules->id; });
        reject([](auto& c, auto&) { c.state.entity_namespace.reset(); });
        reject([](auto& c, auto&) { c.bundle_id = "missing"; });
        reject([](auto&, auto& e) { e.uuid = {}; });
        reject([](auto&, auto& e) { e.kind = EntityKind::cow; });
        reject([](auto&, auto& e) { e.returns = 0; e.position.x = 16.25; }); // adjacent waiting slot
        reject([](auto&, auto& e) { e.position.x = std::numeric_limits<double>::quiet_NaN(); });
        reject([](auto&, auto& e) { e.position.y = 320; });
        reject([](auto&, auto& e) { e.last_tick = 1; });
        reject([](auto& c, auto& e) { c.state.time = e.returns; });
        reject([](auto&, auto& e) { e.animal().timers.egg_lay_time.reset(); });
        reject([](auto&, auto& e) { e.animal().no_gravity = false; });
        reject([](auto&, auto& e) { e.velocity.z = 1; });
        reject([](auto&, auto& e) { e.seeded = false; e.own_random = 0; });
        auto c = initial(id);
        c.state.level(ow).dimension = nether;
        require(!storage::detail::saving_format(c), "the Nether rejects overworld-only heights");
        c.state.level(nether).entities.front().position.y = 255.75;
        same(c, storage::decode_checkpoint(storage::encode_checkpoint(c)).value());
    }
}

CIRCUIT_TEST("command item markers nest with earlier extensions and disappear with the last commanded item") {
    using namespace storage::detail;
    for (bool animals : {false, true}) for (bool rotations : {false, true}) for (bool sparse : {false, true}) {
        auto c = initial("java-1.21.4");
        auto& level = c.state.level(ow);
        if (!animals) level.entities.erase(level.entities.begin());
        if (rotations) level.entities.back().item().rotation.pitch = -0.0f;
        if (sparse) c.state.level(nether).sequences.emplace_back("minecraft:blocks/stone", RandomSequence{9, 5});
        auto& drop = c.state.level(ow).entities.emplace_back();
        drop.position = {2.5, 0, 1};
        drop.id = {c.state.next_entity_id++};
        drop.uuid = {39, 45};
        drop.item().stack = {items::stone, 1};
        drop.item().health = 0;
        drop.item().command_summon = true;
        const auto bytes = storage::encode_checkpoint(c);
        std::size_t at = 11;
        require(bytes.at(at) == std::byte{59}, "the generation advertises command items");
        if (animals) require(bytes.at(at += 4) == std::byte{58}, "animal marker");
        if (sparse) require(bytes.at(at += 4) == std::byte{57}, "sparse marker");
        if (rotations) require(bytes.at(at += 4) == std::byte{56}, "angle marker");
        require(bytes.at(at + 4) == std::byte{55}, "player base");
        same(c, storage::decode_checkpoint(bytes).value());
        auto stripped = bytes;
        stripped.erase(stripped.begin() + 8, stripped.begin() + 12);
        require(!storage::decode_checkpoint(reseal(stripped)), "hidden mandatory flag");
        auto duplicate = bytes;
        duplicate.insert(duplicate.begin() + 8, bytes.begin() + 8, bytes.begin() + 12);
        require(!storage::decode_checkpoint(reseal(duplicate)), "duplicate marker");
        auto wrong = bytes;
        wrong[at + 4] = std::byte{54};
        require(!storage::decode_checkpoint(reseal(wrong)), "older base");
        auto other = c;
        other.bundle_id = "java-1.21.8";
        other.state.level(ow).entities.back().item().health = 5;
        same(other, storage::decode_checkpoint(storage::encode_checkpoint(other)).value());
        other.rules_id = std::string(identity_rules);
        require(!saving_format(other), "v13 cannot use the origin marker");
        drop.item().command_summon = false;
        require(storage::encode_checkpoint(c) == encode_header(c, {55, rotations, sparse, animals}), "old bytes without the command origin");
        require(!storage::decode_checkpoint(encode_header(c, {55, rotations, sparse, animals, true})), "unused marker");
    }
}

CIRCUIT_TEST("command item columns validate the boolean and the owner") {
    using namespace storage::detail;
    auto c = initial("java-1.21.4");
    auto& level = c.state.level(ow);
    level.entities.erase(level.entities.begin());
    level.chunks.erase(level.chunks.begin());
    auto& e = level.entities.front();
    e.item().health = 0;
    e.item().command_summon = true;
    const ChunkKey key{ow, {0, 0}};
    const auto saved = encode_column(level, 55);
    require(saved[11] == std::byte{59} && decode_column(saved, key, 55) == level, "column marker round trip");
    auto marker = std::ranges::search(saved, protocol::as_bytes("ticks"));
    require(!marker.empty() && marker.begin()[-2] == std::byte{1}, "flag ends the entity field");
    const auto offset = static_cast<std::size_t>(marker.begin() - saved.begin() - 2);
    for (int flag : {0, 2, 255}) {
        auto changed = saved;
        changed.at(offset) = std::byte(flag);
        require(!decode_column(changed, key, 55), "noncanonical command flag");
    }
    auto short_record = saved;
    short_record.resize(offset);
    require(!decode_column(short_record, key, 55), "truncated field");
    level.chunks.clear();
    require(!saving_format(c), "a command cannot create a command item without terrain");
}

CIRCUIT_TEST("stationary animal columns validate their own marker and all timer flags") {
    using namespace storage::detail;
    for (auto id : releases) {
        auto c = initial(id);
        auto& l = c.state.level(ow);
        l.chunks.pop_back();
        l.entities.back().position.x = -1;
        l.entities.back().item().rotation.pitch = 1.5f;
        const auto saved = encode_column(l, 55);
        const ChunkKey key{ow, {-1, 0}};
        require(saved[11] == std::byte{58} && saved[15] == std::byte{56} && saved[19] == std::byte{55} &&
                decode_column(saved, key, 55) == l, "mixed typed column");
        auto wrong = saved;
        wrong[15] = std::byte{57};
        require(!decode_column(wrong, key, 55), "no sparse marker on a column");
        auto stripped = saved;
        stripped.erase(stripped.begin() + 8, stripped.begin() + 12);
        require(!decode_column(stripped, key, 55), "reject an unmarked column");
        const auto record = protocol::Writer{}.i32(INT32_MIN).i32(INT32_MAX).u8(1).u8(1).u8(1).i32(-123456).take();
        for (int field : {8, 9, 10}) for (int bad : {0, 2}) {
            auto invalid = saved;
            const auto at = std::ranges::search(invalid, record);
            require(!at.empty(), "complete animal record");
            at.begin()[field] = std::byte(bad);
            require(!decode_column(invalid, key, 55), "invalid flag or wrong egg presence");
        }
    }
}

CIRCUIT_TEST("stationary animal generations retain the marker when every column is reused") {
    using namespace storage::detail;
    for (auto id : releases) {
        auto c = initial(id);
        c.state.level(ow).entities.back().item().rotation.pitch = -0.0f;
        c.state.level(nether).sequences.emplace_back("minecraft:blocks/stone", RandomSequence{17, 42});
        MemoryFilesystem fs;
        std::set<std::string> damaged;
        const std::set<ChunkKey> none, first{{ow, {-1, 0}}};
        const auto stage = [&](const ColumnIndex& old, const std::set<ChunkKey>* dirty) {
            return stage_columns(fs, root, 1, c, old, dirty, damaged).value();
        };
        const auto check = [&](const storage::detail::Generation& g, int marker) {
            const auto header = std::ranges::search(g.bytes, protocol::as_bytes("CIRCKPT"));
            require(!header.empty() && header.begin()[11] == std::byte(marker), "marker visible before reading columns");
            ColumnIndex index;
            bool unsupported{};
            same(c, load_columns(fs, root, 1, g.bytes, 55, index, unsupported, damaged).value());
        };
        const auto original = stage({}, nullptr);
        check(original, 58);
        const auto writes = fs.writes().size();
        const auto reused = stage(original.columns, &none);
        require(reused.bytes == original.bytes && fs.writes().size() == writes, "unchanged immutable slots");
        check(reused, 58);
        auto& saved = c.state.level(ow).entities;
        saved.front().animal().timers.egg_lay_time = 0;
        const auto updated = stage(reused.columns, &first);
        require(updated.columns.at({ow, {}}) == original.columns.at({ow, {}}) &&
                updated.columns.at({ow, {-1, 0}}) != original.columns.at({ow, {-1, 0}}), "only the timer's column changes");
        check(updated, 58);
        auto& animal = saved.front().animal();
        animal.love_cause.emplace();
        const auto extended = stage(updated.columns, &first);
        check(extended, 61);
        const auto count = fs.writes().size();
        const auto retained = stage(extended.columns, &none);
        require(retained.bytes == extended.bytes && fs.writes().size() == count, "reuse an extended column exactly");
        check(retained, 61);
        animal.love_cause.reset();
        const auto restored = stage(retained.columns, &first);
        require(restored.bytes == updated.bytes, "drop marker 61 without touching unrelated columns");
        check(restored, 58);
        saved.erase(saved.begin());
        check(stage(updated.columns, &first), 57);
    }
}

CIRCUIT_TEST("stationary animal recovery keeps the v14 WAL and falls back on ordinary damage") {
    for (auto id : releases) for (bool columns : {false, true}) {
        auto c = initial(id, EntityKind::sheep);
        const auto older = c;
        const auto directory = [&](MemoryFilesystem& fs) { return WorldDirectory(fs, root, id, c.rules_id, ns); };
        MemoryFilesystem fs;
        {
            auto dir = directory(fs);
            const auto save = [&] { return columns ? dir.checkpoint_columns(c) : dir.checkpoint(c); };
            save().value();
            dir.append({1, {}}, true).value();
            c.state.time = 1;
            save().value();
            dir.append({2, {}}, true).value();
        }
        auto fresh = fs.crashed();
        const auto current = directory(fresh).recover().value().value();
        same(c, current.checkpoint);
        require(current.inputs == std::vector<TickInput>{{2, {}}} && current.notes.empty(), "only the tail follows the snapshot");
        const auto name = columns ? "gen-00000000000000000001-0000000002.bin" : "ckpt-00000000000000000001-0000000002.bin";
        auto damaged = fs.crashed();
        auto* bytes = damaged.bytes(root / name);
        require(bytes && !bytes->empty(), "current generation present");
        bytes->back() ^= std::byte{1};
        const auto earlier = directory(damaged).recover().value().value();
        same(older, earlier.checkpoint);
        require(earlier.inputs == std::vector<TickInput>{{1, {}}, {2, {}}} && !earlier.notes.empty(), "restore the older WAL prefix");
    }
}

CIRCUIT_TEST("summoned item counters advance only on active steps after WAL replay and checkpoint reload") {
    for (auto id : releases) for (bool columns : {false, true}) for (bool summoned : {false, true}) {
        Checkpoint c{id, std::string(player_rules), 7, {}, {}};
        c.state.entity_namespace = ns;
        c.state.next_entity_id = 1;
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        const bool legacy = summoned && bundle.protocol == 769;
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, c.seed, {}, &c.state);
        MemoryFilesystem fs;
        WorldDirectory dir(fs, root, id, c.rules_id, ns);
        const auto save = [&] {
            if (columns) dir.checkpoint_columns(c).value();
            else dir.checkpoint(c).value();
        };
        save();
        Admissions admit;
        circuit::entity::Uuid uuid;
        for (Tick tick = 1; tick <= 8; ++tick) {
            TickInput input{tick, {}};
            if (tick == 1) input.commands = admit({AddTicket{1, {0, 0}, 0, TicketType::unknown, 33}});
            if (tick == 2) input.commands = admit({SpawnItem{{5.5, 20, 9.5}, {}, {items::stone, 1}, 10000, 0, summoned}});
            if (tick == 6) input.commands = admit({RemoveTicket{1}, ticket(2, {0, 0}, 0)});
            dir.append(input, true).value();
            auto crash = fs.crashed();
            const auto interrupted = WorldDirectory(crash, root, id, c.rules_id, ns).recover().value().value();
            same(c, interrupted.checkpoint);
            require(interrupted.inputs == std::vector{input}, "durable input survived the crash");
            auto strict = circuit::runtime::strict_engine_factory()(bundle, c.seed, {}, &interrupted.checkpoint.state);
            strict->advance(interrupted.inputs.front().commands);
            oracle->advance(input.commands);
            c.state = strict->dump();
            require(c.state == oracle->dump() && strict->trace() == oracle->trace() &&
                    strict->persistence() == oracle->persistence(), "ordered replay and uninterrupted simulation");
            if (tick >= 2) {
                const auto& entries = c.state.overworld().entities;
                require(entries.size() == 1, "one durable item");
                const auto& e = entries.front();
                if (tick == 2) uuid = e.uuid;
                const int age = tick >= 6 ? static_cast<int>(tick - 5) : 0;
                require(e.uuid == uuid && e.item().age == age && e.item().pickup_delay == 10000 - age,
                        "no delay or age lost during suspension");
                require(e.item().health == (legacy ? 0 : 5) && e.item().fire == (legacy && age ? -1 : 0) &&
                        e.command_summoned_item() == summoned, "origin and first actual item step");
                const auto marker = storage::encode_checkpoint(c).at(11);
                require(marker == (summoned ? std::byte{59} : std::byte{55}), "only command summons require 59");
                if (!age) require(e.position == Vec3{5.5, 20, 9.5} && e.velocity == Vec3{}, "inactive exact launch");
                if (age == 1) require(e.position.y == 20.0 - 0.04 && e.velocity.y == -0.04 * 0.98, "first active motion");
            }
            dir.mark_dirty(tick, strict->persistence().columns);
            save();
            auto saved = fs.crashed();
            const auto durable = WorldDirectory(saved, root, id, c.rules_id, ns).recover().value().value();
            same(c, durable.checkpoint);
            require(durable.inputs.empty(), "no input consumed twice");
        }
    }
}

CIRCUIT_TEST("stationary animal WAL replays pending return, renewal and the first cross-column item move") {
    for (auto id : releases) for (bool columns : {false, true}) {
        auto c = initial(id);
        auto& entities = c.state.level(ow).entities;
        entities.pop_back();
        auto& first = entities.front();
        first.position = {-0.000001, 72, 3.5};
        first.returns = 0;
        first.own_random = 99;
        first.animal().timers = {-1, 7, 1, true};
        const auto uuid = first.uuid;
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, c.seed, {}, &c.state);
        MemoryFilesystem fs;
        WorldDirectory dir(fs, root, id, c.rules_id, ns);
        const auto save = [&] {
            if (columns) dir.checkpoint_columns(c).value();
            else dir.checkpoint(c).value();
        };
        save();
        Admissions admit;
        for (Tick tick = 1; tick <= 5; ++tick) {
            TickInput input{tick, {}};
            if (tick == 1) input.commands = admit({ticket(1, {-1, 0}, 1), SetGameRule{"doMobLoot", 0}, SetGameRule{"doEntityDrops", 0}});
            dir.append(input, true).value();
            auto crash = fs.crashed();
            const auto interrupted = WorldDirectory(crash, root, id, c.rules_id, ns).recover().value().value();
            same(c, interrupted.checkpoint);
            require(interrupted.inputs == std::vector{input}, "one durable tick past the checkpoint");
            auto strict = circuit::runtime::strict_engine_factory()(bundle, c.seed, {}, &interrupted.checkpoint.state);
            strict->advance(interrupted.inputs.front().commands);
            oracle->advance(input.commands);
            c.state = strict->dump();
            require(c.state == oracle->dump() && digest(c.state) == digest(oracle->dump()) &&
                    strict->trace() == oracle->trace() && strict->persistence() == oracle->persistence(),
                    "replayed output equals uninterrupted simulation");
            const auto& active = c.state.overworld().entities;
            require(active.front().uuid == uuid && active.size() == (tick < 3 ? 1u : 2u), "stable parent, one egg only");
            if (tick == 1) require(active.front().returns == 2, "save during pending return");
            if (tick == 2) require(!active.front().returns && active.front().id.value == 3, "reassigned once");
            if (tick >= 3) {
                const auto& egg = active.back();
                require(egg.id.value == 4 && egg.item().stack == ItemStack{items::egg, 1} && egg.item().age == int(tick) - 3 &&
                        egg.item().rotation.yaw > 0 && egg.item().rotation.yaw < 360, "restored item, age and rotation");
                require((egg.position.x < 0) == (tick == 3), "moves across the edge only after birth");
                if (tick == 4) {
                    const auto& changed = strict->persistence().columns;
                    require(std::ranges::find(changed, ChunkKey{ow, {0, 0}}) != changed.end() &&
                            std::ranges::find(changed, ChunkKey{ow, {-1, 0}}) != changed.end(), "both owning columns are dirty");
                }
            }
            dir.mark_dirty(tick, strict->persistence().columns);
            save();
            auto saved = fs.crashed();
            const auto durable = WorldDirectory(saved, root, id, c.rules_id, ns).recover().value().value();
            same(c, durable.checkpoint);
            require(durable.inputs.empty(), "recovered tail consumed exactly once");
        }
    }
}
} // namespace
