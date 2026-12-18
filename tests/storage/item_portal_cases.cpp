// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/framing.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/world_directory.hpp>
#include <array>
#include <limits>
#include <set>
#include <stdexcept>

namespace {
using namespace circuit::test;
namespace storage = circuit::storage;
namespace protocol = circuit::protocol;
using namespace storage::detail;
using storage::Checkpoint;
using storage::WorldDirectory;
using protocol::Bytes;
constexpr auto ow = DimensionId::overworld;
constexpr auto releases = {"java-1.21.4", "java-1.21.8"};
constexpr circuit::entity::Uuid ns{72, 35};
constexpr ChunkKey left{ow, {}}, right{ow, {1, 0}};
const Path root = "/portal";

Checkpoint sample(const char* id, DimensionId dim = ow) {
    Checkpoint c{id, std::string(player_rules), 7, {}, {}};
    c.state.entity_namespace = ns;
    c.state.next_entity_id = 1;
    auto& level = c.state.level(dim);
    for (auto pos : {left.pos, right.pos}) level.chunks.push_back({pos, 1, ChunkLevel::unloaded, 34, 34});
    for (double x : {0.5, 2.5, 16.25}) {
        auto& drop = level.entities.emplace_back();
        drop.position = {x, 10, 1};
        drop.id = {c.state.next_entity_id++};
        drop.uuid = {31, drop.id.value};
        drop.item().stack = {items::stone, 2};
        drop.item().pickup_delay = 15;
    }
    return c;
}

Bytes seal(Bytes bytes) {
    const auto hex = storage::sha256_hex(bytes);
    for (std::size_t i = 0; i < hex.size(); i += 2) bytes.push_back(std::byte(std::stoi(hex.substr(i, 2), nullptr, 16)));
    return bytes;
}

Bytes reseal(Bytes bytes) {
    bytes.resize(bytes.size() - 32);
    return seal(std::move(bytes));
}

void same(const Checkpoint& a, const Checkpoint& b) {
    require(a == b && digest(a.state) == digest(b.state), "full payload, identity and digest");
}

CIRCUIT_TEST("portal state is optional and round trips independently of item counters") {
    for (auto id : releases) {
        auto c = sample(id);
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        std::vector<std::vector<storage::ColumnSections>> sections(1);
        sections.front().resize(2);
        auto& item = c.state.level(ow).entities.front();
        item.returns = 4;
        const auto old = storage::encode_checkpoint(c);
        const auto prior = digest(c.state);
        require(old[11] == std::byte{55} && old == encode_header(c, {55}), "no marker by default");
        auto unnecessary = saving_format(c).value();
        unnecessary.item_portals = true;
        require(!storage::decode_checkpoint(encode_header(c, unnecessary)), "unused marker refused");
        std::set<std::uint64_t> digests;
        for (const auto state : {ItemPortalState{true, 0}, {false, 1}, {false, 299}, {false, 300}, {false, INT32_MAX}}) {
            item.item().portal = state;
            const auto bytes = storage::encode_checkpoint(c);
            require(bytes[11] == std::byte{62} && bytes[15] == std::byte{55} &&
                    bytes == storage::encode_checkpoint(c, sections, bundle, nullptr), "flat and section writers agree");
            const auto saved = storage::decode_checkpoint(bytes).value();
            same(c, saved);
            require(storage::encode_checkpoint(saved) == bytes && digest(saved.state) != prior &&
                    digests.insert(digest(saved.state)).second, "distinct portal state affects the replay digest");
            require(!storage::decode_checkpoint(bytes, {.expected_entity_namespace = circuit::entity::Uuid{2, 1}}), "wrong namespace");
            require(!storage::upgrade_format_53(bytes, storage::sha256_hex(bytes), {}, {}, ns), "not a migration source");
        }
        item.item().portal = {};
        require(storage::encode_checkpoint(c) == old && digest(c.state) == prior, "return to original bytes and digest");
    }
}

CIRCUIT_TEST("portal marker wraps earlier extensions without changing peer item data") {
    for (auto id : releases) {
        auto c = sample(id);
        auto& level = c.state.level(ow);
        auto& item = level.entities.front().item();
        item.rotation.pitch = -0.0f;
        item.health = c.bundle_id == "java-1.21.4" ? 0 : 5;
        item.command_summon = true;
        auto& animal = level.entities.emplace_back(EntityKind::cow);
        animal.id = {c.state.next_entity_id++};
        animal.uuid = {31, animal.id.value};
        animal.seeded = true;
        animal.animal().timers.no_ai = animal.animal().no_gravity = true;
        animal.animal().forced_age = 7;
        const BlockPos pos{2, 4, 5};
        level.blocks.emplace_back(pos, blocks::hopper().raw());
        level.block_entities.emplace_back(pos, BlockEntity{BlockType::hopper, level.next_block_entity_order++,
                                                           std::vector<ItemStack>(5), -1});
        c.state.level(DimensionId::the_nether).sequences.emplace_back("minecraft:blocks/stone", RandomSequence{17, 42});
        const auto old = storage::encode_checkpoint(c);
        auto& portal = c.state.level(ow).entities.front().item().portal;
        portal.pending = true;
        const auto bytes = storage::encode_checkpoint(c);
        for (int i = 0; i < 8; ++i) require(bytes.at(11 + i * 4) == std::byte(62 - i), "canonical ordering");
        const auto restored = storage::decode_checkpoint(bytes).value();
        same(c, restored);
        require(restored.state.overworld().entities.front().item().rotation.bits() == ItemRotation{0, -0.0f}.bits(),
                "exact angle bits");
        auto stripped = bytes;
        stripped.erase(stripped.begin() + 8, stripped.begin() + 12);
        require(!storage::decode_checkpoint(reseal(stripped)), "hidden mandatory fields");
        for (int marker : {61, 62, 63}) {
            auto duplicate = bytes;
            duplicate.insert(duplicate.begin() + 8, bytes.begin() + 8, bytes.begin() + 12);
            duplicate[11] = std::byte(marker);
            require(!storage::decode_checkpoint(reseal(duplicate)), "invalid marker order or repetition");
        }
        bool rejected{};
        try { (void)encode_header(c, {55, true, true, true, true, true, true}); }
        catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "the writer cannot strip a live field");
        portal = {};
        require(storage::encode_checkpoint(c) == old, "same earlier marker bytes");
    }
}

CIRCUIT_TEST("portal records require a hosted item with an identity in a supported world") {
    for (auto id : releases) {
        const auto reject = [&](auto mutate) {
            auto c = sample(id);
            auto& drop = c.state.level(ow).entities.front();
            drop.item().portal.pending = true;
            mutate(c, drop);
            MemoryFilesystem fs;
            WorldDirectory dir(fs, root, id, std::string(player_rules), ns);
            require(!saving_format(c) && !dir.checkpoint_columns(c) && !fs.exists(root / "manifest"), "invalid portal snapshot");
        };
        reject([](auto& c, auto&) { c.rules_id = identity_rules; });
        reject([](auto& c, auto&) { c.bundle_id = "missing"; });
        reject([](auto& c, auto&) { c.state.entity_namespace.reset(); });
        reject([](auto& c, auto&) { c.state.entity_namespace = circuit::entity::Uuid{}; });
        reject([](auto&, auto& e) { e.uuid = {}; });
        reject([](auto&, auto& e) { e.id = {}; });
        reject([](auto& c, auto& e) { e.uuid = c.state.overworld().entities.back().uuid; });
        reject([](auto&, auto& e) { e.position.x = -0.25; });
        reject([](auto&, auto& e) { e.velocity.z = std::numeric_limits<double>::infinity(); });
        reject([](auto&, auto& e) { e.item().portal.cooldown = 1; });
        reject([](auto&, auto& e) { e.item().portal = {false, -1}; });
        reject([](auto& c, auto&) { c.state.level(ow).dimension = DimensionId::the_end; });
        reject([](auto& c, auto& e) {
            e.item().portal = {false, 300};
            c.state.level(ow).dimension = DimensionId::the_nether;
        });
        auto end = sample(id, DimensionId::the_end);
        end.state.level(DimensionId::the_end).entities.front().item().portal.cooldown = 299;
        same(end, storage::decode_checkpoint(storage::encode_checkpoint(end)).value());
    }
}

CIRCUIT_TEST("portal column fields use a strict flag and a signed cooldown for each item") {
    for (auto id : releases) {
        auto c = sample(id);
        auto& level = c.state.level(ow);
        level.chunks.pop_back();
        level.entities.pop_back();
        const auto old = encode_column(level, 55);
        level.entities.back().item().portal = {true, 0};
        const auto bytes = encode_column(level, 55);
        require(bytes.at(11) == std::byte{62} && bytes.at(15) == std::byte{55} &&
                decode_column(bytes, left, 55) == level, "a default peer and a pending item");
        require(bytes.size() == old.size() + 4 + 2 * 5, "one marker and two pairs, no generation flag");
        const auto ticks = std::ranges::search(bytes, protocol::as_bytes("ticks"));
        require(!ticks.empty() && ticks.begin()[-6] == std::byte{1}, "portal pair ends the entities field");
        const auto at = static_cast<std::size_t>(ticks.begin() - bytes.begin() - 6);
        const auto change = [&](int flag, int cooldown) {
            auto changed = bytes;
            const auto pair = protocol::Writer{}.u8(static_cast<std::uint8_t>(flag)).i32(cooldown).take();
            std::ranges::copy(pair, changed.begin() + static_cast<std::ptrdiff_t>(at));
            return decode_column(changed, left, 55);
        };
        require(!change(2, 0) && !change(255, 0) && !change(1, 1) && !change(0, -1) && !change(0, 0),
                "invalid flag, conflicting pair, negative or unused marker");
        require(change(0, INT32_MAX).value().entities.back().item().portal.cooldown == INT32_MAX, "no invented 300 cap");
        auto hidden = bytes;
        hidden.erase(hidden.begin() + 8, hidden.begin() + 12);
        require(!decode_column(hidden, left, 55), "unmarked trailer");
        level.entities.back().item().portal = {};
        require(encode_column(level, 55) == old, "unmarked column bytes unchanged");
    }
}

CIRCUIT_TEST("portal generation assembly preserves clean columns and rejects both stale marker directions") {
    for (auto id : releases) {
        auto c = sample(id);
        c.state.level(ow).entities.back().position.x = 32.25;
        MemoryFilesystem fs;
        std::set<std::string> damaged;
        const std::set<ChunkKey> none, touched{left};
        const auto stage = [&](const ColumnIndex& old, const std::set<ChunkKey>* dirty) {
            return stage_columns(fs, root, 1, c, old, dirty, damaged).value();
        };
        const auto check = [&](const storage::detail::Generation& g, bool stale = false) {
            ColumnIndex index;
            bool unsupported{};
            const auto saved = load_columns(fs, root, 1, g.bytes, 55, index, unsupported, damaged);
            if (stale) {
                require(!saved && unsupported && saved.error().contains("item portal marker"), "no silent stale column");
            } else {
                require(saved && !unsupported && index == g.columns, "assembled column references");
                same(c, *saved);
            }
        };
        const auto original = stage({}, nullptr);
        check(original);
        auto& portal = c.state.level(ow).entities.front().item().portal;
        portal.pending = true;
        check(stage(original.columns, &none), true);
        const auto updated = stage(original.columns, &touched);
        check(updated);
        require(updated.columns.at(left) != original.columns.at(left) && updated.columns.at(right) == original.columns.at(right),
                "only the affected column changes");
        const auto writes = fs.writes().size();
        const auto cold = stage(updated.columns, &none);
        check(cold);
        require(cold.bytes == updated.bytes && fs.writes().size() == writes, "generation marker survives full reuse");
        portal = {};
        check(stage(updated.columns, &none), true);
        const auto cleared = stage(updated.columns, &touched);
        check(cleared);
        require(cleared.bytes == original.bytes && cleared.columns == original.columns, "last pair removed");
    }
}

// The fixture uses exactly [62] 55. Replace the reserved generation flag and
// recompute the body sizes, compressed stream and checkpoint hash.
Bytes with_restart(const Bytes& original, bool columns, std::byte flag) {
    protocol::Reader generation(original);
    protocol::Writer result;
    if (columns) result.raw(generation.raw(16).value()); // CIRCGEN, version, serial
    const auto bytes = columns ? generation.prefixed_bytes(original.size()).value() : original;
    protocol::Reader r(bytes);
    (void)r.raw(8).value();
    require(r.i32() == 62 && r.i32() == 55, "plain portal checkpoint");
    (void)r.string(64).value();
    (void)r.string(128).value();
    (void)r.string(64).value();
    (void)r.raw(16).value(); // seed, tick
    protocol::Writer header;
    header.raw(std::span(bytes).first(r.position_in_input()));
    const auto size = static_cast<std::size_t>(r.i64().value());
    const auto compressed = static_cast<std::size_t>(r.i64().value());
    auto body = protocol::inflate_exact(r.raw(compressed).value(), size).value();
    protocol::Reader in(body);
    (void)in.varlong().value();
    (void)in.varlong().value();
    (void)in.uuid().value();
    (void)in.varlong().value();
    auto& value = body.at(in.position_in_input());
    require(value == std::byte{}, "generation flag initially zero");
    value = flag;
    const auto updated = protocol::deflate_bytes(body);
    header.i64(static_cast<std::int64_t>(size)).i64(static_cast<std::int64_t>(updated.size())).raw(updated);
    const auto sealed = seal(header.take());
    if (!columns) return sealed;
    return result.prefixed_bytes(sealed).raw(generation.rest()).take();
}

CIRCUIT_TEST("a sealed portal checkpoint cannot be rolled back by an unsupported restart or inactive engine") {
    for (auto id : releases) for (int layout : {0, 1, 3}) {
        const bool columns = layout != 0;
        const auto policy = layout == 3 ? std::optional{storage::FlatColumns{}} : std::nullopt;
        auto c = sample(id);
        if (policy) c.state.level(ow).entities.pop_back(); // Keep the second column in the flat header.
        const auto previous = c;
        const auto directory = [&](MemoryFilesystem& fs) { return WorldDirectory(fs, root, id, c.rules_id, ns); };
        MemoryFilesystem fs;
        {
            auto writer = directory(fs);
            const auto save = [&] { return columns ? writer.checkpoint_columns(c, nullptr, policy) : writer.checkpoint(c); };
            save().value();
            writer.append({1, {}}, true).value();
            c.state.time = 1;
            c.state.level(ow).entities.front().item().portal.pending = true;
            save().value();
            writer.append({2, {}}, true).value();
        }
        auto disk = fs.crashed();
        const auto before = disk.read_file(root / "manifest").value();
        const auto current = directory(disk).recover().value().value();
        same(c, current.checkpoint);
        require(current.inputs == std::vector<TickInput>{{2, {}}} && current.notes.empty(), "current generation before engine restore");
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        const auto inactive = [&](auto factory) {
            try { (void)factory(bundle, c.seed, {}, &current.checkpoint.state); }
            catch (const std::invalid_argument& error) {
                return std::string_view(error.what()).contains("item portal state is not active");
            }
            return false;
        };
        require(inactive(circuit::runtime::strict_engine_factory()) && inactive(circuit::oracle::oracle_engine_factory()),
                "neither engine may tick an unsupported portal record");
        require(disk.read_file(root / "manifest") == before && disk.writes().empty(), "no publication on engine rejection");
        const auto name = columns ? "gen-00000000000000000001-0000000002.bin" : "ckpt-00000000000000000001-0000000002.bin";
        for (auto flag : {std::byte{1}, std::byte{2}}) {
            auto changed = fs.crashed();
            auto* payload = changed.bytes(root / name);
            auto* manifest = changed.bytes(root / "manifest");
            require(payload && manifest, "current generation present");
            if (columns) require(payload->at(7) == std::byte(layout), "selected generation format");
            const auto original = storage::sha256_hex(*payload);
            const auto field = std::ranges::search(*manifest, protocol::as_bytes(original));
            require(!field.empty(), "sealed generation in manifest");
            *payload = with_restart(*payload, columns, flag);
            std::ranges::copy(protocol::as_bytes(storage::sha256_hex(*payload)), field.begin());
            auto reader = directory(changed);
            const auto saved = reader.recover();
            require(!saved && saved.error().contains("checkpoint body") && !reader.append({3, {}}, true) &&
                    changed.writes().empty(), "sealed unsupported semantics forbid fallback and appends");
        }
        auto damaged = fs.crashed();
        damaged.bytes(root / name)->back() ^= std::byte{1};
        const auto fallback = directory(damaged).recover().value().value();
        same(previous, fallback.checkpoint);
        require(fallback.inputs == std::vector<TickInput>{{1, {}}, {2, {}}} && !fallback.notes.empty(),
                "ordinary physical damage still recovers the previous checkpoint and log");
    }
}

CIRCUIT_TEST("a checkpoint projection supersedes saved and staged columns without changing the live log") {
    enum class Source { reused, prepared, untracked };
    for (auto id : releases) for (const auto source : {Source::reused, Source::prepared, Source::untracked}) {
        auto base = sample(id);
        auto& level = base.state.level(ow);
        level.entities.front().item().portal.pending = true;
        level.entities.back().item().portal.cooldown = 300;
        level.chunks.push_back({{2, 0}, 1, ChunkLevel::unloaded, 34, 34});
        level.entities.at(1).position.x = 32.25;
        LevelDump untouched;
        untouched.dimension = ow;
        untouched.chunks.push_back(level.chunks.back());
        untouched.entities.push_back(level.entities.at(1));
        const auto unchanged = root / column_name(storage::sha256_hex(encode_column(untouched, 55)));
        MemoryFilesystem fs;
        WorldDirectory writer(fs, root, id, base.rules_id, ns);
        writer.checkpoint_columns(base).value();
        require(fs.exists(unchanged), "unrelated physical file exists");
        const TickInput input{1, {{1, SetDayTime{17}}}};
        writer.append(input, true).value();

        auto live = base;
        live.state.time = input.tick;
        live.state.day_time = 17;
        auto& entities = live.state.level(ow).entities;
        entities.back().item().portal.cooldown = 299;
        if (source == Source::prepared) {
            entities.front().item().pickup_delay = 16;
            writer.mark_dirty(input.tick, std::array{left, right});
        } else if (source == Source::reused) {
            writer.mark_dirty(input.tick, std::array{right});
        } else {
            writer.mark_dirty(input.tick + 1, {}); // Broken tracking must still force full comparison.
        }
        const auto before = fs.writes().size();
        writer.prepare_columns(live).value();
        require(fs.writes().size() == before + (source == Source::prepared ? 2 : 1),
                "preparation staged all and only the changed live content");

        // Only the checkpoint copy loses the pending contact. A peer's
        // nonzero cooldown keeps marker 62 in both snapshots.
        auto projected = live;
        projected.state.level(ow).entities.front().item().portal.pending = false;
        if (source != Source::untracked) fs.fail_read_once(unchanged);
        const auto operations = fs.operations();
        writer.mark_projected(std::array{left, left});
        writer.mark_projected({});
        require(fs.operations() == operations && writer.last_tick() == input.tick && writer.logging(),
                "marking a projection has no I/O and does not advance the log");
        auto interrupted = fs.crashed();
        const auto prior = WorldDirectory(interrupted, root, id, base.rules_id, ns).recover().value().value();
        same(prior.checkpoint, base);
        require(prior.inputs == std::vector{input} && prior.notes.empty(), "interruption retains the unprojected log");

        std::string warning;
        writer.checkpoint_columns(projected, &warning).value();
        require(warning.empty() && live.state.overworld().entities.front().item().portal.pending,
                "the earlier hint and live state stay independent");
        if (source != Source::untracked)
            require(!fs.read_file(unchanged) && fs.read_file(unchanged).has_value(), "unrelated tracked column was reused");
        auto saved = fs.crashed();
        const auto current = WorldDirectory(saved, root, id, base.rules_id, ns).recover().value().value();
        same(current.checkpoint, projected);
        require(current.inputs.empty() && current.notes.empty(), "exact projected cut");

        // A second publication of that same cut retires the last generation
        // with pending contact. Corrupting the newest must still recover it cleanly.
        writer.checkpoint_columns(projected).value();
        auto fallback = fs.crashed();
        auto* latest = fallback.bytes(root / "gen-00000000000000000001-0000000003.bin");
        require(latest && !latest->empty(), "second projection published");
        latest->back() ^= std::byte{1};
        const auto recovered = WorldDirectory(fallback, root, id, base.rules_id, ns).recover().value().value();
        same(recovered.checkpoint, projected);
        require(recovered.inputs.empty() && !recovered.notes.empty(), "fallback is also clean");
    }
}
} // namespace
