// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/storage/world_directory.hpp>
#include <limits>
#include <set>
#include <stdexcept>

namespace {
using namespace circuit::test;
namespace storage = circuit::storage;
namespace protocol = circuit::protocol;
using namespace storage::detail;
using storage::Checkpoint;
constexpr auto ow = DimensionId::overworld;
constexpr auto releases = {"java-1.21.4", "java-1.21.8"};
constexpr circuit::entity::Uuid ns{72, 35};
constexpr ChunkKey left{ow, {}}, right{ow, {1, 0}};
const Path root = "/gravity";

Checkpoint drops(const char* id) {
    Checkpoint c{id, std::string(portal_rules), 7, {}, {}};
    c.state.entity_namespace = ns;
    c.state.next_entity_id = 1;
    auto& level = c.state.level(ow);
    for (auto pos : {left.pos, right.pos}) level.chunks.push_back({pos, 1, ChunkLevel::unloaded, 34, 34});
    for (double x : {0.5, 2.5, 16.25}) {
        auto& e = level.entities.emplace_back();
        e.position = {x, 10, 1};
        e.id = {c.state.next_entity_id++};
        e.uuid = {31, e.id.value};
        e.item().stack = {items::stone, 2};
        e.item().pickup_delay = 15;
    }
    return c;
}

protocol::Bytes reseal(protocol::Bytes bytes) {
    bytes.resize(bytes.size() - 32);
    const auto hex = storage::sha256_hex(bytes);
    for (std::size_t i = 0; i < hex.size(); i += 2) bytes.push_back(std::byte(std::stoi(hex.substr(i, 2), nullptr, 16)));
    return bytes;
}

CIRCUIT_TEST("item gravity is optional and independently changes identity-aware snapshots on both releases") {
    for (const auto id : releases) {
        auto c = drops(id);
        auto& e = c.state.level(ow).entities.front();
        const auto prior = digest(c.state);
        const auto original = storage::encode_checkpoint(c);
        require(original[11] == std::byte{55} && original == encode_header(c, {55}), "old writer layout");
        auto unnecessary = saving_format(c).value();
        unnecessary.item_no_gravity = true;
        require(!storage::decode_checkpoint(encode_header(c, unnecessary)), "no redundant extension");
        e.item().no_gravity = true;
        const auto bytes = storage::encode_checkpoint(c);
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        std::vector<std::vector<storage::ColumnSections>> sections(1);
        sections.front().resize(2);
        require(bytes[11] == std::byte{64} && bytes[15] == std::byte{55} &&
                bytes == storage::encode_checkpoint(c, sections, bundle, nullptr), "no implied summon or portal marker");
        const auto saved = storage::decode_checkpoint(bytes).value();
        require(c == saved && storage::encode_checkpoint(saved) == bytes &&
                digest(c.state) != prior && digest(saved.state) == digest(c.state), "gravity bit and identity survive");
        bool refused{};
        try { (void)encode_header(c, {55}); }
        catch (const std::invalid_argument&) { refused = true; }
        require(refused, "cannot write a gravity bit without the marker");
        auto foreign = bytes;
        auto rules = std::ranges::search(foreign, protocol::as_bytes(portal_rules));
        require(!rules.empty(), "rule ID");
        rules.end()[-1] = std::byte{'4'};
        require(!storage::decode_checkpoint(reseal(foreign)), "v14 cannot read the extension");
        c.rules_id = player_rules;
        require(!saving_format(c), "v14 cannot write the extension");
        e.item().no_gravity = false;
        require(storage::encode_checkpoint(c) == encode_header(c, {55}), "v14 still writes 55");
        c.rules_id = portal_rules;
        require(storage::encode_checkpoint(c) == original && digest(c.state) == prior, "original bytes and digest return");
    }
}

CIRCUIT_TEST("item gravity wraps earlier markers and keeps portal and summon provenance") {
    for (const auto id : releases) {
        auto c = drops(id);
        auto& l = c.state.level(ow);
        auto& cow = l.entities.emplace_back(EntityKind::cow);
        cow.id = {c.state.next_entity_id++};
        cow.uuid = {31, cow.id.value};
        cow.seeded = true;
        cow.animal().activity.origin = circuit::gameplay::animal::CowOrigin::controlled;
        cow.animal().no_gravity = true;
        cow.animal().forced_age = 7;
        const BlockPos p{2, 4, 5};
        l.blocks.emplace_back(p, blocks::hopper().raw());
        l.block_entities.emplace_back(p, BlockEntity{BlockType::hopper, l.next_block_entity_order++, std::vector<ItemStack>(5), -1});
        c.state.level(DimensionId::the_nether).sequences.emplace_back("minecraft:blocks/stone", RandomSequence{17, 42});
        auto& item = c.state.level(ow).entities.front().item();
        item.rotation.pitch = -0.0f;
        item.command_summon = true;
        item.health = c.bundle_id == "java-1.21.4" ? 0 : 5;
        item.portal.pending = true;
        const auto old = storage::encode_checkpoint(c);
        item.no_gravity = true;
        for (const auto portal : {ItemPortalState{true, 0}, {false, 299}}) {
            item.portal = portal;
            const auto bytes = storage::encode_checkpoint(c);
            for (int i = 0; i < 10; ++i) require(bytes.at(11 + i * 4) == std::byte(64 - i), "canonical order");
            const auto back = storage::decode_checkpoint(bytes).value();
            require(back == c && storage::encode_checkpoint(back) == bytes, "mixed flags and signed zero");
            for (int marker : {62, 63, 64, 65}) {
                auto changed = bytes;
                changed.insert(changed.begin() + 8, bytes.begin() + 8, bytes.begin() + 12);
                changed[11] = std::byte(marker);
                require(!storage::decode_checkpoint(reseal(changed)), "out of order, duplicate or unknown");
            }
        }
        item.portal = {true, 0};
        item.no_gravity = false;
        require(storage::encode_checkpoint(c) == old && old[11] == std::byte{63}, "no change to earlier markers");
    }
}

CIRCUIT_TEST("each marked column carries one strict gravity flag per item") {
    for (const auto id : releases) {
        auto c = drops(id);
        auto& level = c.state.level(ow);
        level.chunks.pop_back();
        level.entities.pop_back();
        const auto old = encode_column(level, 55);
        level.entities.back().item().no_gravity = true;
        const auto bytes = encode_column(level, 55);
        require(bytes.at(11) == std::byte{64} && bytes.at(15) == std::byte{55} && bytes.size() == old.size() + 6 &&
                decode_column(bytes, left, 55) == level && !decode_column(bytes, left, 54), "two peers, one marked");
        const auto ticks = std::ranges::search(bytes, protocol::as_bytes("ticks"));
        require(!ticks.empty() && ticks.begin()[-2] == std::byte{1}, "gravity ends the item record");
        for (int flag : {0, 2, 255}) {
            auto changed = bytes;
            changed.at(static_cast<std::size_t>(ticks.begin() - bytes.begin() - 2)) = std::byte(flag);
            require(!decode_column(changed, left, 55), "redundant or invalid flag");
        }
        auto hidden = bytes;
        hidden.erase(hidden.begin() + 8, hidden.begin() + 12);
        require(!decode_column(hidden, left, 55), "hidden flag");
        level.entities.back().item().no_gravity = false;
        require(encode_column(level, 55) == old, "default bytes");
    }
}

CIRCUIT_TEST("gravity survives first-load waiting and column reuse without changing adjacent files") {
    for (const auto id : releases) {
        auto c = drops(id);
        auto& entities = c.state.level(ow).entities;
        auto neighbor = entities.back();
        auto& waiting = entities.emplace_back(std::move(neighbor));
        waiting.id = {c.state.next_entity_id++};
        waiting.uuid = {31, waiting.id.value};
        waiting.position.x = 32.25;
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
            if (stale) require(!saved && unsupported && saved.error().contains("item gravity marker"), "no stale column");
            else require(saved && !unsupported && index == g.columns && c == *saved, "all identities and payloads");
        };
        const auto original = stage({}, nullptr);
        check(original);
        entities.front().item().no_gravity = true;
        check(stage(original.columns, &none), true);
        const auto marked = stage(original.columns, &touched);
        check(marked);
        require(marked.columns.at(left) != original.columns.at(left) && marked.columns.at(right) == original.columns.at(right),
                "unaffected column files reused");
        entities.front().item().no_gravity = false;
        check(stage(marked.columns, &none), true);
        waiting.item().no_gravity = true;
        const auto header_only = stage(marked.columns, &touched);
        check(header_only);
        require(header_only.columns == original.columns, "a waiting item's flag stays in the header");
        const auto reject = [&] {
            require(!stage_columns(fs, root, 2, c, {}, nullptr, damaged), "still enforce ownership and state constraints");
        };
        waiting.item().portal = {true, 0};
        reject();
        waiting.item().portal = {};
        waiting.item().command_summon = true;
        reject();
        waiting.item().command_summon = false;
        waiting.velocity.x = std::numeric_limits<double>::infinity();
        reject();
        waiting.velocity.x = 0;
        waiting.position.x = 33.25;
        reject();
        waiting.position.x = 32.25;
        waiting.item().no_gravity = false;
        require(stage(header_only.columns, &none).bytes == original.bytes, "restoring defaults restores header bytes");
    }
}

CIRCUIT_TEST("gravity requires a valid drop with a stable identity before publication") {
    for (const auto id : releases) {
        const auto reject = [&](auto edit) {
            auto c = drops(id);
            auto& drop = c.state.level(ow).entities.front();
            drop.item().no_gravity = true;
            edit(c, drop);
            MemoryFilesystem fs;
            storage::WorldDirectory dir(fs, root, id, std::string(portal_rules), ns);
            require(!saving_format(c) && !dir.checkpoint_columns(c) && !fs.exists(root / "manifest"), "reject before publish");
        };
        reject([](auto& c, auto&) { c.state.entity_namespace.reset(); });
        reject([](auto&, auto& e) { e.uuid = {}; });
        reject([](auto&, auto& e) { e.id = {}; });
        reject([](auto&, auto& e) { e.velocity.x = 65.0; });
        reject([](auto&, auto& e) { e.item().stack.count = 0; });
        reject([](auto&, auto& e) { e.item().portal = {true, 9}; });
        reject([](auto&, auto& e) { e.item().command_summon = true; e.item().stack.damage = 1; });
    }
}

CIRCUIT_TEST("sealed gravity metadata cannot authorize rollback over a newer save") {
    for (const auto id : releases) for (bool columns : {false, true}) {
        auto c = drops(id);
        if (columns) c.state.level(ow).entities.pop_back();
        const auto previous = c;
        const auto directory = [&](MemoryFilesystem& fs) { return storage::WorldDirectory(fs, root, id, c.rules_id, ns); };
        MemoryFilesystem fs;
        {
            auto writer = directory(fs);
            const auto save = [&] {
                return columns ? writer.checkpoint_columns(c, nullptr, storage::FlatColumns{}) : writer.checkpoint(c);
            };
            save().value();
            writer.append({1, {}}, true).value();
            c.state.time = 1;
            c.state.level(ow).entities.front().item().no_gravity = true;
            save().value();
            writer.append({2, {}}, true).value();
        }
        auto first = fs.crashed();
        const auto restored = directory(first).recover().value().value();
        require(restored.checkpoint == c && restored.inputs == std::vector<TickInput>{{2, {}}} && restored.notes.empty(),
                "current generation and appended input");
        const auto name = columns ? "gen-00000000000000000001-0000000002.bin" : "ckpt-00000000000000000001-0000000002.bin";
        auto tampered = fs.crashed();
        require(tampered.bytes(root / name) && tampered.bytes(root / "manifest"), "latest files");
        auto& payload = *tampered.bytes(root / name);
        auto& manifest = *tampered.bytes(root / "manifest");
        const auto original = storage::sha256_hex(payload);
        const auto field = std::ranges::search(manifest, protocol::as_bytes(original));
        require(!field.empty(), "sealed generation");
        protocol::Reader outer(payload);
        if (columns) {
            require(payload.at(7) == std::byte{14}, "compact generation with an inline marked resident");
            (void)outer.raw(16).value();
        }
        const auto length = columns ? outer.length(payload.size()).value() : payload.size();
        const auto offset = outer.position_in_input();
        auto header = outer.raw(length).value();
        protocol::Bytes changed(header.begin(), header.end());
        const auto rules = std::ranges::search(changed, protocol::as_bytes(portal_rules));
        require(!rules.empty(), "v15 world header");
        rules.end()[-1] = std::byte{'4'};
        std::ranges::copy(reseal(std::move(changed)), payload.begin() + static_cast<std::ptrdiff_t>(offset));
        std::ranges::copy(protocol::as_bytes(storage::sha256_hex(payload)), field.begin());
        auto reader = directory(tampered);
        const auto bad = reader.recover();
        require(!bad && bad.error().contains("item gravity") && !reader.append({3, {}}, true) && tampered.writes().empty(),
                "no fallback or appends after a sealed unsupported extension");
        auto damaged = fs.crashed();
        damaged.bytes(root / name)->back() ^= std::byte{1};
        const auto fallback = directory(damaged).recover().value().value();
        require(fallback.checkpoint == previous && !fallback.notes.empty(), "ordinary integrity errors still recover");
    }
}

CIRCUIT_TEST("gravity-free items cannot fall through older entity and checkpoint paths") {
    for (auto id : releases) {
        auto c = drops(id);
        auto& l = c.state.level(ow);
        l.chunks.pop_back();
        l.entities.pop_back();
        auto& e = l.entities.front();
        e.item().no_gravity = true;
        require(!e.has_active_kind() && !e.has_active_kind(player_rules) && e.has_active_kind(portal_rules),
                "only matching histories can move this record or consume its gravity state");
        c.rules_id = player_rules;
        require(!saving_format(c), "older player histories cannot save the flag");
        bool refused{};
        try { (void)encode_column(l, 54); }
        catch (const std::invalid_argument&) { refused = true; }
        require(refused, "older column encodings cannot lose the flag");
        require(decode_column(encode_column(l, 55), left, 55) == l, "the extended column preserves the flag");
    }
}
} // namespace
