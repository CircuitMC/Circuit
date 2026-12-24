// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/storage/world_directory.hpp>
#include <set>
#include <stdexcept>

namespace {
using namespace circuit::test;
namespace storage = circuit::storage;
namespace protocol = circuit::protocol;
using namespace storage::detail;
using storage::Checkpoint;
constexpr auto ow = DimensionId::overworld;
constexpr auto end_level = DimensionId::the_end;
constexpr auto releases = {"java-1.21.4", "java-1.21.8"};
constexpr circuit::entity::Uuid ns{13, 75};
constexpr ChunkKey left{end_level, {}}, right{end_level, {1, 0}};
const Path root = "/return";

Checkpoint sample(const char* id) {
    Checkpoint c{id, std::string(portal_rules), 29, {}, {}};
    c.state.entity_namespace = ns;
    c.state.next_entity_id = 1;
    auto& l = c.state.level(end_level);
    for (auto pos : {left.pos, right.pos}) l.chunks.push_back({pos, 1, ChunkLevel::unloaded, 34, 34});
    for (double x : {1.25, 3.5, 16.25}) {
        auto& e = l.entities.emplace_back();
        e.position = {x, 42, 1};
        e.id = {c.state.next_entity_id++};
        e.uuid = {11, e.id.value};
        e.item().stack = {items::stone, 3};
    }
    l.entities.back().item().portal.cooldown = 299;
    return c;
}

protocol::Bytes reseal(protocol::Bytes bytes) {
    bytes.resize(bytes.size() - 32);
    const auto hex = storage::sha256_hex(bytes);
    for (std::size_t i = 0; i < hex.size(); i += 2)
        bytes.push_back(std::byte(std::stoi(hex.substr(i, 2), nullptr, 16)));
    return bytes;
}

CIRCUIT_TEST("item return is separate from entry and cooldown in checkpoints with or without gravity") {
    for (auto id : releases) {
        auto c = sample(id);
        auto& item = c.state.level(end_level).entities.front().item();
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        std::vector<std::vector<storage::ColumnSections>> sections(1);
        sections.front().resize(2);
        for (bool gravity_free : {false, true}) {
            item.no_gravity = gravity_free;
            const auto old = storage::encode_checkpoint(c);
            const auto prior = digest(c.state);
            require(old.at(11) == (gravity_free ? std::byte{64} : std::byte{62}), "unchanged older marker");
            auto original = saving_format(c).value();
            auto unused = original;
            unused.item_return = true;
            require(!storage::decode_checkpoint(encode_header(c, unused)), "no unused return marker");
            item.portal.returning = true;
            const auto bytes = storage::encode_checkpoint(c);
            require(bytes.at(11) == std::byte{65} && bytes.at(15) == old.at(11) &&
                    bytes == storage::encode_checkpoint(c, sections, bundle, nullptr), "same packed and listed layout");
            auto got = storage::decode_checkpoint(bytes).value();
            require(got == c && storage::encode_checkpoint(got) == bytes && digest(c.state) != prior &&
                    digest(got.state) == digest(c.state), "identity, return and cooldown survive together");
            bool refused{};
            try { (void)encode_header(c, original); }
            catch (const std::invalid_argument&) { refused = true; }
            require(refused, "a marked return cannot disappear from the older item layout");
            item.portal.returning = false;
            require(storage::encode_checkpoint(c) == old && digest(c.state) == prior, "canonical old bytes restored");
        }
        auto& home = c.state.level(ow);
        home.chunks.push_back({{}, 1, ChunkLevel::unloaded, 34, 34});
        auto& cow = home.entities.emplace_back(EntityKind::cow);
        cow.id = {c.state.next_entity_id++};
        cow.uuid = {21, cow.id.value};
        cow.seeded = true;
        cow.animal().activity.origin = circuit::gameplay::animal::CowOrigin::controlled;
        cow.animal().no_gravity = true;
        auto& entry = home.entities.emplace_back();
        entry.id = {c.state.next_entity_id++};
        entry.uuid = {21, entry.id.value};
        entry.item().stack = {items::stone, 1};
        entry.item().portal.pending = true;
        c.state.level(end_level).entities.front().item().portal.returning = true;
        const auto mixed = storage::encode_checkpoint(c);
        require(mixed.at(11) == std::byte{65} && mixed.at(15) == std::byte{64} &&
                mixed.at(19) == std::byte{63} && mixed.at(23) == std::byte{62} &&
                storage::decode_checkpoint(mixed) == c, "both directions, a cooldown and an active cow");
    }
}

CIRCUIT_TEST("item return requires a valid portal state in a generated End column of a v15 world") {
    for (auto id : releases) {
        auto c = sample(id);
        c.state.level(end_level).entities.front().item().portal.returning = true;
        const auto bytes = storage::encode_checkpoint(c);
        const auto reject = [&](auto mutate) {
            auto changed = c;
            mutate(changed, changed.state.level(end_level));
            require(!saving_format(changed), "illegal source cannot be saved");
        };
        reject([](auto& w, auto&) { w.rules_id = player_rules; });
        reject([](auto& w, auto&) { w.state.entity_namespace.reset(); });
        reject([](auto&, auto& l) { l.dimension = ow; });
        reject([](auto&, auto& l) { l.dimension = DimensionId::the_nether; });
        reject([](auto&, auto& l) { l.entities.front().item().portal.pending = true; });
        reject([](auto&, auto& l) { l.entities.front().item().portal.cooldown = 1; });
        reject([](auto&, auto& l) { l.entities.front().item().portal.cooldown = -1; });
        reject([](auto&, auto& l) { l.entities.front().position.x = -0.25; });
        reject([](auto&, auto& l) { l.entities.front().uuid = {}; });
        const auto sealed_error = [&](protocol::Bytes changed) {
            bool unsupported{};
            require(!decode_header(reseal(std::move(changed)), {}, true, &unsupported) && unsupported,
                    "a sealed but unsupported return cannot fall back to an earlier generation");
        };
        auto legacy = bytes;
        auto version = std::ranges::search(legacy, protocol::as_bytes(portal_rules));
        require(!version.empty(), "v15 rule ID");
        version.end()[-1] = std::byte{'4'};
        sealed_error(legacy);
        auto no_portal = bytes;
        no_portal.erase(no_portal.begin() + 12, no_portal.begin() + 16);
        sealed_error(no_portal);
        auto duplicate = bytes;
        duplicate.insert(duplicate.begin() + 8, bytes.begin() + 8, bytes.begin() + 12);
        sealed_error(duplicate);
    }
}

CIRCUIT_TEST("item return appends one strict flag per drop without reinterpreting historical pending bits") {
    for (auto id : releases) {
        auto c = sample(id);
        auto& l = c.state.level(end_level);
        l.chunks.pop_back();
        l.entities.pop_back();
        l.entities.front().item().portal.cooldown = 1;
        auto& item = l.entities.back().item();
        const auto old = encode_column(l, 55);
        require(old.at(11) == std::byte{62} && decode_column(old, left, 55) == l, "unmodified cooldown column");
        auto wrong_entry = old;
        const auto ticks = std::ranges::search(wrong_entry, protocol::as_bytes("ticks"));
        require(ticks.begin() - wrong_entry.begin() >= 6 && !ticks.empty(), "field after the old item list");
        ticks.begin()[-6] = std::byte{1};
        require(!decode_column(wrong_entry, left, 55), "an older pending bit in the End remains invalid");
        item.portal.returning = true;
        const auto bytes = encode_column(l, 55);
        require(bytes.size() == old.size() + 6 && bytes.at(11) == std::byte{65} && bytes.at(15) == std::byte{62} &&
                bytes.at(19) == std::byte{55} && decode_column(bytes, left, 55) == l, "two extra flags and one marker");
        const auto after = std::ranges::search(bytes, protocol::as_bytes("ticks"));
        require(!after.empty() && after.begin() - bytes.begin() >= 7 && after.begin()[-2] == std::byte{1},
                "one return flag after cooldown");
        const auto change = [&](std::ptrdiff_t back, int value) {
            auto altered = bytes;
            altered.at(static_cast<std::size_t>(after.begin() - bytes.begin() - back)) = std::byte(value);
            return decode_column(altered, left, 55);
        };
        require(!change(2, 0) && !change(2, 2) && !change(2, 255) && !change(7, 1) &&
                !change(3, 1) && !change(6, 128), "unused, nonboolean, two contacts, positive or negative cooldown");
        auto misplaced = bytes;
        misplaced.at(20) = static_cast<std::byte>(ow);
        require(!decode_column(misplaced, {ow, {}}, 55), "return at the wrong source");
        auto hidden = bytes;
        hidden.erase(hidden.begin() + 8, hidden.begin() + 12);
        require(!decode_column(hidden, left, 55), "unmarked payload");
        item.portal.returning = false;
        require(encode_column(l, 55) == old, "unchanged old column");
    }
}

CIRCUIT_TEST("a cold item return affects only its own column and survives generation assembly") {
    for (auto id : releases) {
        auto c = sample(id);
        MemoryFilesystem fs;
        std::set<std::string> damaged;
        const std::set<ChunkKey> none, touched{left};
        const auto stage = [&](const ColumnIndex& old, const std::set<ChunkKey>* dirty) {
            return stage_columns(fs, root, 1, c, old, dirty, damaged).value();
        };
        const auto check = [&](const storage::detail::Generation& generation, bool stale = false) {
            bool unsupported{};
            ColumnIndex index;
            const auto got = load_columns(fs, root, 1, generation.bytes, 55, index, unsupported, damaged);
            if (stale) {
                require(!got && unsupported && got.error().contains("item return marker"), "sealed stale generation");
            } else {
                require(got && !unsupported && index == generation.columns && *got == c, "all item fields and identities");
            }
        };
        const auto first = stage({}, nullptr);
        check(first);
        auto& item = c.state.level(end_level).entities.front().item();
        item.portal.returning = true;
        check(stage(first.columns, &none), true);
        const auto current = stage(first.columns, &touched);
        check(current);
        require(first.columns.at(left) != current.columns.at(left) && first.columns.at(right) == current.columns.at(right),
                "the other cooldown is unchanged");
        check(stage(current.columns, &none));
        item.portal.returning = false;
        check(stage(current.columns, &none), true);
        const auto final = stage(current.columns, &touched);
        check(final);
        require(final.columns == first.columns && final.bytes == first.bytes, "old layout after the last return");
    }
}

CIRCUIT_TEST("a pending Nether crossing saves the contacted cell in either source dimension") {
    for (auto id : releases) for (auto dim : {ow, DimensionId::the_nether}) {
        auto c = sample(id);
        auto& l = c.state.level(end_level);
        l.dimension = dim;
        l.chunks.pop_back();
        l.entities.pop_back();
        const ChunkKey key{dim, {}};
        auto& p = l.entities.front().item().portal;
        const auto plain = storage::encode_checkpoint(c);
        const auto original = saving_format(c).value();
        const auto old_column = encode_column(l, 55);
        const auto before = digest(c.state);
        p.nether_entry = BlockPos{1, 42, 1};
        const auto bytes = storage::encode_checkpoint(c);
        const auto encoded = encode_column(l, 55);
        require(bytes.at(11) == std::byte{73} && bytes.at(15) == std::byte{62} &&
                encoded.at(11) == std::byte{73} && encoded.at(15) == std::byte{62},
                "both storage paths require portal state and the new extension");
        require(storage::decode_checkpoint(bytes) == c && decode_column(encoded, key, 55) == l &&
                before != digest(c.state), "a pending crossing keeps the original block");
        const auto active = digest(c.state);
        ++p.nether_entry->x;
        require(active != digest(c.state), "a different entry changes the deterministic digest");
        --p.nether_entry->x;
        bool refused = false;
        try { (void)encode_header(c, original); }
        catch (const std::invalid_argument&) { refused = true; }
        require(refused, "cannot discard an entry using the older layout");
        // A command can move the item away before its next turn; both official
        // servers still let it go through (netherC, `moved`).
        p.nether_entry->x = 1000;
        require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c &&
                decode_column(encode_column(l, 55), key, 55) == l, "a contact far from the item is kept");
        p.nether_entry->x = 1;
        for (auto first : {8, 12}) {
            auto altered = encoded;
            altered.erase(altered.begin() + first, altered.begin() + first + 4);
            require(!decode_column(altered, key, 55), "neither extension can be removed");
        }
        auto duplicated = bytes;
        duplicated.insert(duplicated.begin() + 8, bytes.begin() + 8, bytes.begin() + 12);
        require(!storage::decode_checkpoint(reseal(duplicated)), "cannot repeat the Nether marker");
        const auto reject = [&](auto change) {
            auto bad = c;
            change(bad, bad.state.level(dim).entities.front().item().portal);
            require(!saving_format(bad), "reject an impossible contact");
        };
        reject([](auto& w, auto&) { w.rules_id = player_rules; });
        reject([](auto&, auto& state) { state.cooldown = 300; });
        reject([](auto&, auto& state) { state.pending = true; });
        reject([](auto&, auto& state) { state.returning = true; });
        reject([](auto&, auto& state) { state.nether_entry->x = 30'000'000; });
        // A command can move the item away from the cell it touched, and it
        // still goes through (recorded on both official servers).
        auto apart = c;
        apart.state.level(dim).entities.front().item().portal.nether_entry->x = 1000;
        require(storage::decode_checkpoint(storage::encode_checkpoint(apart)) == apart, "a contact far from its body");
        reject([](auto&, auto& state) { state.nether_entry->z = 30'000'000; });
        reject([](auto&, auto& state) { state.nether_entry->y = -65; });
        p = {};
        require(storage::encode_checkpoint(c) == plain && encode_column(l, 55) == old_column &&
                digest(c.state) == before, "without a crossing both byte streams are unchanged");
        p.cooldown = 300;
        const auto cooled = storage::encode_checkpoint(c);
        require(cooled.at(11) == (dim == ow ? std::byte{62} : std::byte{73}) &&
                storage::decode_checkpoint(cooled) == c, "only the Nether needs new cooldown semantics");
        if (dim != ow) reject([](auto& w, auto&) { w.rules_id = player_rules; });
    }
}

CIRCUIT_TEST("Nether markers agree with the assembled generation including cold columns") {
    for (auto id : releases) {
        auto c = sample(id);
        auto& l = c.state.level(end_level);
        l.dimension = DimensionId::the_nether;
        l.entities.back().item().portal = {};
        const ChunkKey key{l.dimension, {}};
        MemoryFilesystem fs;
        std::set<std::string> damaged;
        const auto stage = [&](const ColumnIndex& old, const std::set<ChunkKey>* dirty) {
            return stage_columns(fs, root, 1, c, old, dirty, damaged).value();
        };
        const auto first = stage({}, nullptr);
        l.entities.front().item().portal.nether_entry = BlockPos{1, 42, 1};
        const std::set<ChunkKey> dirty{key};
        const auto next = stage(first.columns, &dirty);
        ColumnIndex index;
        bool unsupported{};
        const auto loaded = load_columns(fs, root, 1, next.bytes, 55, index, unsupported, damaged);
        require(loaded && *loaded == c && !unsupported && damaged.empty() &&
                index.at(key) != first.columns.at(key) &&
                index.at({l.dimension, {1, 0}}) == first.columns.at({l.dimension, {1, 0}}),
                "only the crossing column must acquire new bytes");
    }
}

CIRCUIT_TEST("an item pickup recipient is canonical, private and independent of travel in v15 checkpoints") {
    for (auto id : releases) {
        auto c = sample(id);
        auto& l = c.state.level(end_level);
        l.chunks.pop_back();
        l.entities.pop_back();
        auto& drop = l.entities.front();
        const auto prior = encode_column(l, 55);
        const auto old = storage::encode_checkpoint(c);
        const auto original = saving_format(c).value();
        auto forced = original;
        forced.item_owners = true;
        require(!storage::decode_checkpoint(encode_header(c, forced)), "no unused recipient marker");
        const circuit::contracts::PlayerKey owner{0xcdef123456789abcULL, 0x1234fa98765432feULL};
        require(drop.set_item_owner(owner), "offline recipient");
        const auto bytes = storage::encode_checkpoint(c);
        const auto raw = encode_column(l, 55);
        require(bytes.at(11) == std::byte{96} && bytes.at(15) == std::byte{55} &&
                raw.size() == prior.size() + 4 + l.entities.size() + 16 && decode_column(raw, left, 55) == l,
                "one UUID, no portal data");
        const auto restored = storage::decode_checkpoint(bytes).value();
        require(restored == c && storage::encode_checkpoint(restored) == bytes, "canonical owner and public peers");
        auto legacy = encode_header(c, saving_format(c).value());
        auto rules = std::ranges::search(legacy, protocol::as_bytes(portal_rules));
        require(!rules.empty(), "rule version");
        rules.end()[-1] = std::byte{'4'};
        require(!decode_header(reseal(legacy), {}, true), "no recipients on a v14 world");
        protocol::Writer key;
        key.uuid({owner.hi, owner.lo});
        auto zero = raw;
        auto uuid = std::ranges::search(zero, key.bytes());
        require(!uuid.empty(), "full UUID in wire order");
        std::ranges::fill(uuid, std::byte{});
        require(!decode_column(zero, left, 55), "no null recipient");
        bool refused{};
        try { (void)encode_header(c, original); }
        catch (const std::invalid_argument&) { refused = true; }
        require(refused, "older layout cannot strip ownership");
        require(drop.set_item_owner({}) && storage::encode_checkpoint(c) == old, "public layout unchanged");
    }
}

CIRCUIT_TEST("item throwers use marker 156 independently of pickup rights in native and split checkpoints") {
    for (auto id : releases) {
        auto c = sample(id);
        auto& l = c.state.level(end_level);
        auto& drop = l.entities.front();
        const auto old = storage::encode_checkpoint(c);
        const auto original = saving_format(c).value();
        auto forced = original;
        forced.item_throwers = true;
        require(!storage::decode_checkpoint(encode_header(c, forced)), "no unused origin marker");
        const circuit::entity::Uuid source{0x89abcdef01234567ULL, 0x8123abcd563210ffULL};
        const circuit::contracts::PlayerKey owner{44, 5};
        const auto prior = digest(c.state);
        MemoryFilesystem fs;
        std::set<std::string> damaged;
        const std::set<ChunkKey> none, dirty{left};
        const auto stage = [&](const ColumnIndex& previous, const std::set<ChunkKey>* changes) {
            return stage_columns(fs, root, 1, c, previous, changes, damaged).value();
        };
        const auto initial = stage({}, nullptr);
        require(drop.set_item_thrower(source) && !drop.item_owner() && digest(c.state) != prior, "origin is not ownership");
        const auto bytes = storage::encode_checkpoint(c);
        require(bytes.at(11) == std::byte{156} && bytes.at(15) == old.at(11) &&
                storage::decode_checkpoint(bytes) == c, "thrower without owner");
        bool refused{};
        try { (void)encode_header(c, original); }
        catch (const std::invalid_argument&) { refused = true; }
        require(refused, "writer must not discard a thrower");
        auto legacy = encode_header(c, saving_format(c).value());
        auto rules = std::ranges::search(legacy, protocol::as_bytes(portal_rules));
        require(!rules.empty(), "rules");
        rules.end()[-1] = std::byte{'4'};
        require(!decode_header(reseal(legacy), {}, true), "reject pre-v15 origin");
        const auto content = [&](const storage::detail::Generation& generation, bool stale = false) {
            bool unsupported{};
            ColumnIndex index;
            auto got = load_columns(fs, root, 1, generation.bytes, 55, index, unsupported, damaged);
            if (stale) require(!got && unsupported && got.error().contains("item thrower marker"), "stale column rejected");
            else require(got && !unsupported && *got == c && index == generation.columns, "canonical cold restore");
        };
        content(stage(initial.columns, &none), true);
        auto first = stage(initial.columns, &dirty);
        content(first);
        require(drop.set_item_owner(owner) && drop.item_thrower() == source, "assign distinct owner later");
        const auto both = stage(first.columns, &dirty);
        content(both);
        content(stage(both.columns, &none));
        require(both.columns.at(right) == initial.columns.at(right) && both.columns.at(left) != first.columns.at(left),
                "the unchanged column keeps its old layout");
        const auto packed = storage::encode_checkpoint(c);
        require(packed.at(11) == std::byte{156} && packed.at(15) == std::byte{96} &&
                storage::decode_checkpoint(packed) == c, "independent marker order");
        protocol::Writer key;
        key.uuid({owner.hi, owner.lo}).boolean(true).uuid({source.high, source.low});
        // The body of a checkpoint is compressed; its column form shows the fields.
        auto alone = c.state.level(end_level);
        std::erase_if(alone.chunks, [&](const auto& chunk) { return chunk.pos != left.pos; });
        std::erase_if(alone.entities, [&](const auto& e) { return chunk_of(block_of(e.position)) != left.pos; });
        auto raw = encode_column(alone, 55);
        require(decode_column(raw, left, 55) == alone, "recipient and thrower in one column");
        auto where = std::ranges::search(raw, key.bytes());
        require(!where.empty(), "pickup UUID precedes optional thrower UUID");
        auto bad = raw;
        bad[static_cast<std::size_t>(where.begin() - raw.begin()) + 16] = std::byte{2};
        require(!decode_column(bad, left, 55), "strict thrower presence bit");
        std::fill(where.end() - 16, where.end(), std::byte{});
        require(!decode_column(raw, left, 55), "nonempty thrower required");
        require(drop.set_item_thrower({}) && drop.item_owner() == owner && drop.set_item_owner({}), "clear independently");
        content(stage(both.columns, &none), true);
        const auto final = stage(both.columns, &dirty);
        content(final);
        require(final.columns == initial.columns && final.bytes == initial.bytes &&
                storage::encode_checkpoint(c) == old && digest(c.state) == prior, "old bytes and digest restored");
    }
}

CIRCUIT_TEST("an item pickup recipient survives selective cold saves with an unchanged neighbouring column") {
    for (auto id : releases) {
        auto c = sample(id);
        MemoryFilesystem fs;
        std::set<std::string> damaged;
        const std::set<ChunkKey> none, touched{left};
        const auto stage = [&](const ColumnIndex& old, const std::set<ChunkKey>* dirty) {
            return stage_columns(fs, root, 1, c, old, dirty, damaged).value();
        };
        const auto check = [&](const storage::detail::Generation& generation, bool stale = false) {
            bool unsupported{};
            ColumnIndex index;
            const auto got = load_columns(fs, root, 1, generation.bytes, 55, index, unsupported, damaged);
            if (stale) {
                require(!got && unsupported && got.error().contains("item recipient marker"), "stale ownership refused");
            } else {
                require(got && !unsupported && index == generation.columns && *got == c, "recovered all recipients");
            }
        };
        const auto initial = stage({}, nullptr);
        auto& drop = c.state.level(end_level).entities.front();
        require(drop.set_item_owner(circuit::contracts::PlayerKey{55, 66}), "assign");
        check(stage(initial.columns, &none), true);
        const auto first = stage(initial.columns, &touched);
        check(first);
        require(first.columns.at(right) == initial.columns.at(right) && first.columns.at(left) != initial.columns.at(left),
                "only dirty recipient column rewritten");
        check(stage(first.columns, &none));
        require(drop.set_item_owner(circuit::contracts::PlayerKey{55, 99}), "change");
        const auto changed = stage(first.columns, &touched);
        check(changed);
        require(drop.set_item_owner({}), "clear");
        check(stage(changed.columns, &none), true);
        const auto last = stage(changed.columns, &touched);
        check(last);
        require(last.columns == initial.columns && last.bytes == initial.bytes, "public layout restored");
    }
}
} // namespace
