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
constexpr ChunkKey left{ow, {}}, right{ow, {1, 0}};
const PlayerArrow shot{{0x1122334455667788ULL, 0x99aabbccddeeff00ULL}, true, true, 7, -0.0F, -90.F, true, 5, 2};

Checkpoint arrows(const char* release) {
    Checkpoint c{release, std::string(portal_rules), 7, {}, {}};
    c.state.entity_namespace = circuit::entity::Uuid{82, 71};
    c.state.next_entity_id = 1;
    auto& level = c.state.level(ow);
    for (auto pos : {left.pos, right.pos}) level.chunks.push_back({pos, 1, ChunkLevel::unloaded, 34, 34});
    for (double x : {0.25, 2.5, 16.25}) {
        auto& arrow = level.entities.emplace_back(EntityKind::arrow);
        arrow.id = {c.state.next_entity_id++};
        arrow.uuid = {31, arrow.id.value};
        arrow.position = {x, 72, 1};
        arrow.velocity = {1.25, -0.05, 0};
        arrow.arrow().fire = 4;
        arrow.seeded = true;
        arrow.own_random = 47291;
    }
    return c;
}

CIRCUIT_TEST("player arrows carry owners and orientation without changing unmarked arrows") {
    for (const auto id : releases) {
        auto c = arrows(id);
        auto& e = c.state.level(ow).entities.at(1);
        const auto old = storage::encode_checkpoint(c);
        require(old[11] == std::byte{55} && old == encode_header(c, {55}), "plain arrows use the original body");
        auto empty = saving_format(c).value();
        empty.player_arrows = true;
        require(!storage::decode_checkpoint(encode_header(c, empty)), "unnecessary player arrow marker");
        e.arrow().shot = shot;
        c.state.default_game_mode = 2;
        const auto bytes = storage::encode_checkpoint(c);
        require(bytes[11] == std::byte{90} && bytes[15] == std::byte{89} && bytes[19] == std::byte{55},
                "nested in descending order");
        auto restored = storage::decode_checkpoint(bytes).value();
        require(restored == c && storage::encode_checkpoint(restored) == bytes &&
                digest(c.state) == digest(restored.state), "owner, signed zero, enchantments and local RNG");
        c.state.default_game_mode.reset();
        bool refused{};
        try { (void)encode_header(c, {55}); }
        catch (const std::invalid_argument&) { refused = true; }
        require(refused, "legacy layouts cannot store a player shot");
        auto bad = storage::encode_checkpoint(c);
        const auto rules = std::ranges::search(bad, protocol::as_bytes(portal_rules));
        require(!rules.empty(), "rules id");
        rules.end()[-1] = std::byte{'4'};
        bad.resize(bad.size() - 32);
        const auto hash = storage::sha256_hex(bad);
        for (std::size_t i = 0; i < hash.size(); i += 2)
            bad.push_back(std::byte(std::stoi(hash.substr(i, 2), nullptr, 16)));
        require(!storage::decode_checkpoint(bad), "v14 cannot read marker 90");
        c.rules_id = player_rules;
        require(!saving_format(c), "v14 cannot write marker 90");
        c.rules_id = portal_rules;
        auto& profile = *e.arrow().shot;
        profile.owner = {};
        require(!saving_format(c), "missing owner");
        profile = shot;
        profile.pitch = std::numeric_limits<float>::infinity();
        require(!saving_format(c), "infinite angle");
        profile = shot;
        profile.shake = 8;
        require(!saving_format(c), "unsupported shake");
        e.arrow().shot.reset();
        require(storage::encode_checkpoint(c) == old, "last player arrow removed");
    }
}

CIRCUIT_TEST("player arrow column rejects unknown flags and damaged state next to ordinary arrows") {
    for (const auto id : releases) {
        auto c = arrows(id);
        auto& level = c.state.level(ow);
        level.chunks.pop_back();
        level.entities.pop_back();
        const auto original = encode_column(level, 55);
        auto& arrow = level.entities.back();
        arrow.arrow().shot = shot;
        const auto bytes = encode_column(level, 55);
        require(decode_column(bytes, left, 55) == level && !decode_column(bytes, left, 54) &&
                bytes.at(11) == std::byte{90} && bytes.at(15) == std::byte{55}, "mixed column");
        const auto end = std::ranges::search(bytes, protocol::as_bytes("ticks"));
        require(!end.empty() && end.begin() - bytes.begin() > 29, "end of entities");
        const auto start = static_cast<std::size_t>(end.begin() - bytes.begin()) - 29;
        require(bytes[start] == std::byte{15} && bytes[start + 17] == std::byte{7} &&
                bytes[start + 26] == std::byte{5} && bytes[start + 27] == std::byte{2}, "shot field offsets");
        for (const auto flag : {0, 2, 16, 17, 255}) {
            auto changed = bytes;
            changed.at(start) = std::byte(flag);
            require(!decode_column(changed, left, 55), "unknown or missing shot flags");
        }
        for (int field = 0; field < 4; ++field) {
            auto changed = bytes;
            if (!field) std::fill_n(changed.begin() + start + 1, 16, std::byte{});
            else if (field == 1) changed[start + 17] = std::byte{8};
            else changed[start + (field == 2 ? 18 : 22)] = std::byte{0x7f};
            require(!decode_column(changed, left, 55), "bad owner, shake or angle");
        }
        auto hidden = bytes;
        hidden.erase(hidden.begin() + 8, hidden.begin() + 12);
        require(!decode_column(hidden, left, 55), "hidden extension");
        arrow.arrow().shot.reset();
        require(encode_column(level, 55) == original, "no changes to unmarked peers");
    }
}

CIRCUIT_TEST("player arrows survive cold generation reuse and fail on a stale owning column") {
    for (const auto id : releases) {
        auto c = arrows(id);
        auto& e = c.state.level(ow).entities.at(1);
        const Path root = "/player-arrows";
        MemoryFilesystem fs;
        std::set<std::string> damaged;
        const std::set<ChunkKey> none, touched{left};
        const auto stage = [&](const ColumnIndex& old, const std::set<ChunkKey>* dirty) {
            return stage_columns(fs, root, 1, c, old, dirty, damaged).value();
        };
        const auto check = [&](const storage::detail::Generation& g, bool stale = false) {
            ColumnIndex index;
            bool unsupported{};
            const auto back = load_columns(fs, root, 1, g.bytes, 55, index, unsupported, damaged);
            if (stale) require(!back && unsupported && back.error().contains("player arrow marker"), "stale ownership");
            else require(back && !unsupported && *back == c && index == g.columns, "all arrows restored");
        };
        const auto plain = stage({}, nullptr);
        check(plain);
        e.arrow().shot = shot;
        e.velocity = {};
        e.arrow().in_ground = true;
        e.arrow().life = 3;
        check(stage(plain.columns, &none), true);
        const auto marked = stage(plain.columns, &touched);
        check(marked);
        check(stage(marked.columns, &none));
        e.arrow().shot->projectile = {items::spectral_arrow, 1};
        check(stage(marked.columns, &none), true);
        const auto special = stage(marked.columns, &touched);
        check(special);
        check(stage(special.columns, &none));
        require(special.columns.at(left) != marked.columns.at(left) && special.columns.at(right) == marked.columns.at(right),
                "only the ammunition column changed");
        e.arrow().shot->projectile = {};
        check(stage(special.columns, &none), true);
        check(stage(special.columns, &touched));
        require(marked.columns.at(left) != plain.columns.at(left) && marked.columns.at(right) == plain.columns.at(right),
                "unaffected column reused");
        e.arrow().shot.reset();
        check(stage(marked.columns, &none), true);
        check(stage(marked.columns, &touched));
    }
}

CIRCUIT_TEST("carried arrow ammunition uses marker 93 and never downgrades in a legacy record") {
    for (const auto id : releases) {
        auto c = arrows(id);
        auto& level = c.state.level(ow);
        level.chunks.pop_back();
        level.entities.pop_back();
        auto& tip = level.entities.back().arrow().shot.emplace(shot);
        const auto bytes = storage::encode_checkpoint(c);
        const auto prev = saving_format(c).value();
        const auto ordinary = encode_column(level, 55);
        const auto ticks = std::ranges::search(ordinary, protocol::as_bytes("ticks"));
        require(!ticks.empty() && ticks.begin() - ordinary.begin() > 29, "end of shot and following field");
        // Marker 93 adds a word before marker 90. No preceding entity
        // in this column has a payload, so the rest of the prefix is unchanged.
        const auto offset = static_cast<std::size_t>(ticks.begin() - ordinary.begin()) - 29 + 4;
        const auto version = BundleRegistry::select_for_replay(id, portal_rules).value()->protocol;
        const auto patch = [](std::int32_t protocol) {
            return ComponentPatch::make(protocol, {{0, {std::byte{10}, std::byte{0}}}}, {}, {});
        };
        for (auto item : {items::spectral_arrow, items::tipped_arrow, items::arrow}) {
            tip.projectile = {item, 1, 0, patch(version)};
            const auto encoded = storage::encode_checkpoint(c);
            require(encoded.at(11) == std::byte{93} && encoded.at(15) == std::byte{90} && encoded.at(19) == std::byte{55} &&
                    storage::decode_checkpoint(encoded).value() == c, "stack and components round-trip");
            const auto column = encode_column(level, 55);
            require(decode_column(column, left, 55) == level && column.at(11) == std::byte{93}, "column marker");
            auto damaged = column;
            damaged[15] = std::byte{89};
            require(!decode_column(damaged, left, 55), "ammunition requires the shooter layout");
            require(column.at(offset) == std::byte{31} && column.at(offset + 30) == std::byte{1}, "flags and count");
            for (int value : {0, 2, 64}) {
                damaged = column;
                damaged.at(offset + 30) = std::byte(value);
                require(!decode_column(damaged, left, 55), "bad projectile count");
            }
            for (int value : {15, 16, 32, 63}) {
                damaged = column;
                damaged.at(offset) = std::byte(value);
                require(!decode_column(damaged, left, 55), "missing or reserved projectile flags");
            }
            bool rejected{};
            try { (void)encode_header(c, prev); }
            catch (const std::invalid_argument&) { rejected = true; }
            require(rejected, "a marker 90 writer cannot silently reduce a projectile to a normal arrow");
            tip.projectile.components = patch(version == 769 ? 772 : 769);
            require(!saving_format(c), "components belong to this release");
            tip.projectile = {item, 2};
            require(!saving_format(c), "no multi-item projectile");
        }
        tip.projectile = {};
        require(storage::encode_checkpoint(c) == bytes, "marker removed with the last special arrow");
        auto redundant = prev;
        redundant.arrow_ammo = true;
        require(!storage::decode_checkpoint(encode_header(c, redundant)), "redundant marker rejected");
    }
}
CIRCUIT_TEST("a saved player snowball retains its owner and custom stack in a mixed projectile column") {
    for (const auto id : releases) {
        auto c = arrows(id);
        auto& level = c.state.level(ow);
        level.chunks.pop_back();
        level.entities.pop_back();
        for (auto& e : level.entities) e.set_kind(EntityKind::snowball);
        auto& ball = level.entities.back();
        const auto legacy = storage::encode_checkpoint(c);
        const auto unmarked = encode_column(level, 55);
        require(legacy.at(11) == std::byte{55} && encode_header(c, {55}) == legacy, "old snowballs");
        auto redundant = saving_format(c).value();
        redundant.snowballs = true;
        require(!storage::decode_checkpoint(encode_header(c, redundant)), "unnecessary throw marker");
        ball.snowball().thrown = SnowballThrow{shot.owner, -0.0f, -90.f, true};
        const auto bytes = encode_column(level, 55);
        require(bytes.at(11) == std::byte{99} && bytes.at(15) == std::byte{55} &&
                bytes.size() == unmarked.size() + 30 && decode_column(bytes, left, 55) == level &&
                !decode_column(bytes, left, 54), "one legacy flag and one owned record");
        const auto field = std::ranges::search(bytes, protocol::as_bytes("ticks"));
        require(!field.empty() && field.begin() - bytes.begin() >= 26, "entity payload boundary");
        const auto offset = static_cast<std::size_t>(field.begin() - bytes.begin()) - 26;
        require(bytes.at(offset) == std::byte{3}, "present and separated");
        for (auto flags : {0, 2, 4, 5, 6, 7, 8, 9, 255}) {
            auto damaged = bytes;
            damaged[offset] = std::byte(flags);
            require(!decode_column(damaged, left, 55), "invalid flags or missing carried item");
        }
        for (int start : {1, 17, 21}) {
            auto damaged = bytes;
            std::fill_n(damaged.begin() + offset + start, start == 1 ? 16 : 4, start == 1 ? std::byte{} : std::byte{255});
            require(!decode_column(damaged, left, 55), "missing owner or nonfinite angle");
        }
        auto hidden = bytes;
        hidden.erase(hidden.begin() + 8, hidden.begin() + 12);
        require(!decode_column(hidden, left, 55), "stripped marker");
        bool refused{};
        try { (void)encode_header(c, {55}); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "no implicit demotion");
        auto& record = *ball.snowball().thrown;
        const auto version = BundleRegistry::select_for_replay(id, portal_rules).value()->protocol;
        const auto patch = [](int v) { return ComponentPatch::make(v, {{0, {std::byte{10}, std::byte{0}}}}, {}, {}); };
        record.projectile = {items::snowball, 1, 0, patch(version == 769 ? 772 : 769)};
        require(!saving_format(c), "wrong component protocol");
        record.projectile = {items::snowball, 1, 0, patch(version)};
        const auto special = encode_column(level, 55);
        require(special[offset] == std::byte{7} && decode_column(special, left, 55) == level, "carried patch");
        for (auto count : {0, 2, 64}) {
            auto damaged = special;
            damaged.at(offset + 27) = std::byte(count);
            require(!decode_column(damaged, left, 55), "only one thrown snowball");
        }
        const auto packed = storage::encode_checkpoint(c);
        const auto restored = storage::decode_checkpoint(packed);
        require(restored == c && storage::encode_checkpoint(*restored) == packed &&
                digest(restored->state) == digest(c.state), "angles, owner, item and stream intact");
        c.rules_id = player_rules;
        require(!saving_format(c), "no player snowballs in v14");
        c.rules_id = portal_rules;
        ball.snowball().thrown.reset();
        require(storage::encode_checkpoint(c) == legacy && encode_column(level, 55) == unmarked,
                "ownerless history stays byte-identical");
    }
}

CIRCUIT_TEST("separate player snowballs and arrows reject stale generation reuse") {
    for (const auto id : releases) {
        auto c = arrows(id);
        c.state.time = 35;
        auto& level = c.state.level(ow);
        level.entities.front().arrow().shot = shot;
        auto& ball = level.entities.back();
        ball.set_kind(EntityKind::snowball);
        const Path root = "/player-snowballs";
        MemoryFilesystem fs;
        std::set<std::string> damaged;
        const std::set<ChunkKey> none, touched{right};
        const auto stage = [&](const ColumnIndex& previous, const std::set<ChunkKey>* changes) {
            return stage_columns(fs, root, 1, c, previous, changes, damaged).value();
        };
        const auto verify = [&](const storage::detail::Generation& saved, bool stale = false) {
            ColumnIndex index;
            bool unsupported{};
            const auto back = load_columns(fs, root, 1, saved.bytes, 55, index, unsupported, damaged);
            if (stale)
                require(!back && unsupported && back.error().contains("player snowball marker"), "no stale owner");
            else
                require(back == c && !unsupported && index == saved.columns, "complete projectile generation");
        };
        const auto first = stage({}, nullptr);
        verify(first);
        ball.snowball().thrown = SnowballThrow{shot.owner, 90, 0, false};
        const auto bytes = storage::encode_checkpoint(c);
        require(bytes[11] == std::byte{99} && bytes[15] == std::byte{90} &&
                storage::decode_checkpoint(bytes) == c, "independent nested tags");
        verify(stage(first.columns, &none), true);
        const auto second = stage(first.columns, &touched);
        verify(second);
        require(first.columns.at(left) == second.columns.at(left) && first.columns.at(right) != second.columns.at(right),
                "only the new throw's column changed");
        verify(stage(second.columns, &none));
        ball.snowball().thrown.reset();
        verify(stage(second.columns, &none), true);
        verify(stage(second.columns, &touched));
    }
}

CIRCUIT_TEST("thrown eggs require the matching version, seeded stream and complete owner fields") {
    for (const auto id : releases) {
        auto c = arrows(id);
        auto& level = c.state.level(ow);
        level.chunks.pop_back();
        level.entities.pop_back();
        auto& ball = level.entities.back();
        const auto original = ball;
        const auto legacy = storage::encode_checkpoint(c);
        const auto unmarked = encode_column(level, 55);
        auto redundant = saving_format(c).value();
        redundant.eggs = true;
        require(!storage::decode_checkpoint(encode_header(c, redundant)), "unnecessary egg marker");
        ball.set_kind(EntityKind::egg);
        auto& record = ball.egg().thrown.emplace(SnowballThrow{shot.owner, -0.0f, -90.f, true});
        const auto bytes = encode_column(level, 55);
        require(bytes.at(11) == std::byte{101} && bytes.at(15) == std::byte{55} &&
                decode_column(bytes, left, 55) == level && !decode_column(bytes, left, 54), "egg in a cold column");
        const auto field = std::ranges::search(bytes, protocol::as_bytes("ticks"));
        require(!field.empty() && field.begin() - bytes.begin() >= 26, "entity payload boundary");
        const auto offset = static_cast<std::size_t>(field.begin() - bytes.begin()) - 26;
        require(bytes.at(offset) == std::byte{1}, "separated");
        for (auto flags : {2, 3, 4, 8, 64, 255}) {
            auto damaged = bytes;
            damaged[offset] = std::byte(flags);
            require(!decode_column(damaged, left, 55), "missing item or unknown flag");
        }
        for (int start : {1, 17, 21}) {
            auto damaged = bytes;
            std::fill_n(damaged.begin() + offset + start, start == 1 ? 16 : 4, start == 1 ? std::byte{} : std::byte{255});
            require(!decode_column(damaged, left, 55), "missing owner or nonfinite angle");
        }
        auto hidden = bytes;
        hidden.erase(hidden.begin() + 8, hidden.begin() + 12);
        require(!decode_column(hidden, left, 55), "stripped marker");
        bool refused{};
        try { (void)encode_header(c, {55}); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "no silent demotion");
        const auto version = BundleRegistry::select_for_replay(id, portal_rules).value()->protocol;
        for (const auto item : {items::blue_egg, items::brown_egg}) {
            record.projectile = {item, 1};
            require(saving_format(c).has_value() == (version == 772), "colored egg gate");
            if (version == 772) require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c, "colored egg");
        }
        const auto patch = [](int v) { return ComponentPatch::make(v, {{0, {std::byte{10}, std::byte{0}}}}, {}, {}); };
        record.projectile = {items::egg, 1, 0, patch(version == 769 ? 772 : 769)};
        require(!saving_format(c), "wrong component protocol");
        record.projectile = {items::egg, 1, 0, patch(version)};
        const auto special = encode_column(level, 55);
        require(special[offset] == std::byte{3} && decode_column(special, left, 55) == level, "carried patch");
        for (auto count : {0, 2, 64}) {
            auto damaged = special;
            damaged.at(offset + 27) = std::byte(count);
            require(!decode_column(damaged, left, 55), "only one thrown egg");
        }
        const auto packed = storage::encode_checkpoint(c);
        const auto restored = storage::decode_checkpoint(packed);
        require(restored == c && storage::encode_checkpoint(*restored) == packed &&
                digest(restored->state) == digest(c.state), "angles, owner, item and stream intact");
        c.rules_id = player_rules;
        require(!saving_format(c), "no thrown eggs in v14");
        c.rules_id = portal_rules;
        ball.seeded = false;
        ball.own_random = 0;
        require(!saving_format(c), "unseeded flight has no hatch stream");
        ball = original;
        require(storage::encode_checkpoint(c) == legacy && encode_column(level, 55) == unmarked,
                "old projectile records stay byte-identical");
    }
}

CIRCUIT_TEST("a saved splash potion retains the complete carried stack and ownership in each level") {
    for (const auto id : releases) for (auto host : {ow, DimensionId::the_nether, DimensionId::the_end}) {
        auto c = arrows(id);
        auto& level = c.state.level(ow);
        level.dimension = host;
        level.chunks.pop_back();
        level.entities.pop_back();
        const ChunkKey home{host, left.pos};
        const auto original = storage::encode_checkpoint(c);
        const auto baseline = encode_column(level, 55);
        auto extra = saving_format(c).value();
        extra.splashes = true;
        require(!storage::decode_checkpoint(encode_header(c, extra)), "a marker needs a potion");
        auto& body = level.entities.back();
        const auto prior = body;
        body.set_kind(EntityKind::splash);
        body.splash().in_water = true;
        auto& flight = body.splash().thrown.emplace(SnowballThrow{shot.owner, -0.f, 85.f, true, {items::splash_potion, 1}});
        const auto plain = encode_column(level, 55);
        require(plain.at(11) == std::byte{111} && plain.at(15) == std::byte{55} &&
                decode_column(plain, home, 55) == level && !decode_column(plain, home, 54),
                "independent marker without a custom component");
        flight.left_owner = false;
        const auto close = encode_column(level, 55);
        flight.left_owner = true;
        const auto difference = std::ranges::mismatch(plain, close);
        require(difference.in1 != plain.end() && difference.in2 != close.end() && *difference.in1 == std::byte{3} &&
                *difference.in2 == std::byte{2}, "one complete stack before and after separation");
        const auto at = static_cast<std::size_t>(difference.in1 - plain.begin());
        const auto malformed = [&](auto edit) {
            auto raw = plain;
            edit(raw);
            require(!decode_column(raw, home, 55), "invalid splash potion column");
        };
        for (const auto flags : {0, 1, 4, 8, 128, 255})
            malformed([&](auto& b) { b.at(at) = std::byte(flags); });
        malformed([&](auto& b) { std::fill_n(b.begin() + at - 9, 9, std::byte{}); });
        malformed([&](auto& b) { std::fill_n(b.begin() + at + 1, 16, std::byte{}); });
        for (auto offset : {17, 21})
            malformed([&](auto& b) { std::fill_n(b.begin() + at + offset, 4, std::byte{255}); });
        malformed([](auto& b) { b.erase(b.begin() + 8, b.begin() + 12); });
        malformed([](auto& b) { b.at(11) = std::byte{104}; });
        malformed([&](auto& b) { b.insert(b.begin() + 8, plain.begin() + 8, plain.begin() + 12); });
        const auto version = BundleRegistry::select_for_replay(id, portal_rules).value()->protocol;
        const auto patch = [](int v) { return ComponentPatch::make(v, {{0, {std::byte{10}, std::byte{0}}}}, {}, {}); };
        flight.projectile.components = patch(version == 769 ? 772 : 769);
        require(!saving_format(c), "no cross-version component data");
        flight.projectile.components = patch(version);
        const auto carried = encode_column(level, 55);
        require(carried != plain && decode_column(carried, home, 55) == level, "the original components survive");
        const auto packed = storage::encode_checkpoint(c);
        const auto restored = storage::decode_checkpoint(packed);
        require(restored == c && storage::encode_checkpoint(*restored) == packed, "canonical world image");
        bool refused{};
        try { (void)encode_header(c, {55}); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "cannot drop an in-flight splash potion");
        c.rules_id = player_rules;
        require(!saving_format(c), "no older rules");
        c.rules_id = portal_rules;
        body.last_tick = c.state.time + 1;
        require(!saving_format(c), "no future potion turn");
        body.last_tick = 0;
        body.seeded = false;
        body.own_random = 0;
        require(!saving_format(c), "the original flight stream is required");
        body = prior;
        require(storage::encode_checkpoint(c) == original && encode_column(level, 55) == baseline,
                "old projectile records stay byte-identical");
    }
}

CIRCUIT_TEST("a bottle round trip preserves an independent stream and one custom item in every level") {
    for (const auto id : releases) for (auto host : {ow, DimensionId::the_nether, DimensionId::the_end}) {
        auto c = arrows(id);
        auto& level = c.state.level(ow);
        level.dimension = host;
        level.chunks.pop_back();
        level.entities.pop_back();
        const ChunkKey home{host, left.pos};
        const auto original = storage::encode_checkpoint(c);
        const auto baseline = encode_column(level, 55);
        auto extra = saving_format(c).value();
        extra.bottles = true;
        require(!storage::decode_checkpoint(encode_header(c, extra)), "a marker needs a bottle");

        auto& bottle = level.entities.back();
        const auto previous = bottle;
        bottle.set_kind(EntityKind::experience_bottle);
        bottle.experience_bottle().in_water = true;
        auto& shot_data = bottle.experience_bottle().thrown.emplace(SnowballThrow{shot.owner, -0.f, 85.f, true});
        const auto plain = encode_column(level, 55);
        require(plain.at(11) == std::byte{104} && plain.at(15) == std::byte{55} &&
                decode_column(plain, home, 55) == level && !decode_column(plain, home, 54), "independent of egg markers");
        const auto field = std::ranges::search(plain, protocol::as_bytes("ticks"));
        require(!field.empty() && field.begin() - plain.begin() >= 35, "complete random state, flags and owner");
        const auto off = static_cast<std::size_t>(field.begin() - plain.begin()) - 26;
        require(plain.at(off) == std::byte{1}, "left the thrower");
        auto malformed = [&](auto edit) {
            auto raw = plain;
            edit(raw);
            require(!decode_column(raw, home, 55), "invalid bottle column");
        };
        for (const auto flags : {2, 3, 4, 8, 128, 255})
            malformed([&](auto& b) { b.at(off) = std::byte(flags); });
        malformed([&](auto& b) { std::fill_n(b.begin() + off - 9, 9, std::byte{}); });
        malformed([&](auto& b) { b.at(off - 8) = std::byte{1}; });
        malformed([&](auto& b) { std::fill_n(b.begin() + off + 1, 16, std::byte{}); });
        for (auto field_at : {17, 21})
            malformed([&](auto& b) { std::fill_n(b.begin() + off + field_at, 4, std::byte{255}); });
        malformed([](auto& b) { b.erase(b.begin() + 8, b.begin() + 12); });
        malformed([](auto& b) { b.at(11) = std::byte{101}; });
        malformed([&](auto& b) { b.insert(b.begin() + 8, plain.begin() + 8, plain.begin() + 12); });

        const auto version = BundleRegistry::select_for_replay(id, portal_rules).value()->protocol;
        const auto patch = [](int v) { return ComponentPatch::make(v, {{0, {std::byte{10}, std::byte{0}}}}, {}, {}); };
        shot_data.projectile = {items::experience_bottle, 1, 0, patch(version == 769 ? 772 : 769)};
        require(!saving_format(c), "no cross-version component data");
        shot_data.projectile = {items::experience_bottle, 1, 0, patch(version)};
        const auto carried = encode_column(level, 55);
        require(carried.at(off) == std::byte{3} && decode_column(carried, home, 55) == level, "one item appearance");
        for (auto count : {0, 2, 64}) {
            auto bad = carried;
            bad.at(off + 27) = std::byte(count);
            require(!decode_column(bad, home, 55), "the carried bottle cannot become a stack");
        }
        const auto packed = storage::encode_checkpoint(c);
        const auto restored = storage::decode_checkpoint(packed);
        require(restored == c && digest(restored->state) == digest(c.state) &&
                storage::encode_checkpoint(*restored) == packed, "owner, appearance, signed angle and RNG preserved");
        bool refused{};
        try { (void)encode_header(c, {55}); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "cannot demote an in-flight bottle");
        auto& other = level.entities.front();
        const auto was = other;
        other.set_kind(EntityKind::egg);
        other.egg().thrown = SnowballThrow{shot.owner};
        const auto pair = storage::encode_checkpoint(c);
        require(pair.at(11) == std::byte{104} && pair.at(15) == std::byte(host == ow ? 101 : 103) &&
                storage::decode_checkpoint(pair) == c, "the two payloads share neither tag nor flag");
        other = was;
        c.rules_id = player_rules;
        require(!saving_format(c), "requires v15");
        c.rules_id = portal_rules;
        bottle.last_tick = c.state.time + 1;
        require(!saving_format(c), "no future bottle turn");
        bottle.last_tick = 0;
        bottle.seeded = false;
        bottle.own_random = 0;
        require(!saving_format(c), "the yield stream must be present");
        bottle = previous;
        require(storage::encode_checkpoint(c) == original && encode_column(level, 55) == baseline,
                "unmarked saves remain byte-identical");
    }
}
CIRCUIT_TEST("endermite pursuit and the protected hit travel with the occupied column") {
    for (const auto id : releases) {
        auto c = arrows(id);
        auto& level = c.state.level(ow);
        level.chunks.pop_back();
        level.entities.pop_back();
        const ChunkKey home{ow, left.pos};
        auto& e = level.entities.back();
        e.set_kind(EntityKind::endermite);
        auto& m = e.endermite();
        m.hurt_time = 8;
        m.health = 5.5f;
        const auto idle = storage::encode_checkpoint(c);
        const auto old = saving_format(c).value();
        const auto idle_digest = digest(c.state);
        require(old.endermites && !old.endermite_activity && old.wire() == 107, "before activity");
        m.activity = {{UINT64_MAX, UINT64_C(4294967309)}, 2.5f, 599, 19, 6, 4, 8, 100};
        const auto bytes = storage::encode_checkpoint(c);
        const auto recovered = storage::decode_checkpoint(bytes);
        require(recovered == c && bytes.at(11) == std::byte{109} && bytes.at(15) == std::byte{107} &&
                digest(recovered->state) != idle_digest && storage::encode_checkpoint(*recovered) == bytes,
                "complete identity and independent clocks");
        bool refused{};
        try { (void)encode_header(c, old); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "a 107 header cannot represent pursuit");
        const auto raw = encode_column(level, 55);
        require(decode_column(raw, home, 55) == level && raw.at(11) == std::byte{109} &&
                raw.at(15) == std::byte{107}, "column round trip");
        const auto field = std::ranges::search(raw, protocol::as_bytes("ticks"));
        require(!field.empty() && field.begin() - raw.begin() > 46, "activity fields are present");
        const auto start = field.begin() - raw.begin() - 28;
        const auto invalid = [&](auto edit) {
            auto altered = raw;
            edit(altered);
            require(!decode_column(altered, home, 55), "reject invalid activity");
        };
        invalid([&](auto& b) { std::fill_n(b.begin() + start, 16, std::byte{}); });
        invalid([&](auto& b) { std::fill_n(b.begin() + start, 27, std::byte{}); });
        invalid([&](auto& b) { std::fill_n(b.begin() + start + 16, 4, std::byte{255}); });
        invalid([&](auto& b) { b.at(start + 20) = std::byte{3}; });
        invalid([&](auto& b) { b.at(start + 22) = std::byte{21}; });
        invalid([&](auto& b) { b.at(start + 23) = std::byte{61}; });
        invalid([&](auto& b) { b.at(start + 24) = std::byte{11}; });
        invalid([&](auto& b) { b.at(start + 25) = std::byte{10}; });
        invalid([&](auto& b) { b.at(start + 26) = std::byte{101}; });
        invalid([](auto& b) { b.erase(b.begin() + 12, b.begin() + 16); });
        invalid([](auto& b) { b.erase(b.begin() + 8, b.begin() + 12); });
        const Path root = "/pursuit";
        MemoryFilesystem fs;
        std::set<std::string> damaged;
        ColumnIndex found;
        bool unsupported{};
        const auto all = stage_columns(fs, root, 1, c, {}, nullptr, damaged).value();
        require(load_columns(fs, root, 1, all.bytes, 55, found, unsupported, damaged) == c && !unsupported,
                "world header and occupied column");
        m.activity = {};
        m.activity.arrow_fire = 79;
        const auto fire = storage::encode_checkpoint(c);
        require(fire.at(11) == std::byte{109} && storage::decode_checkpoint(fire) == c &&
                decode_column(encode_column(level, 55), home, 55) == level && digest(c.state) != idle_digest,
                "an arrow fire clock alone survives world and column saves");
        m.activity = {};
        require(storage::encode_checkpoint(c) == idle && storage::decode_checkpoint(idle) == c &&
                digest(c.state) == idle_digest, "clearing activity restores 107 bytes and digest");
    }
}

CIRCUIT_TEST("endermite columns keep the lifetime and head angles across partial checkpoints") {
    for (const auto id : releases) for (const auto host : {ow, DimensionId::the_nether, DimensionId::the_end}) {
        auto c = arrows(id);
        auto& level = c.state.level(ow);
        level.dimension = host;
        level.chunks.pop_back();
        level.entities.pop_back();
        const ChunkKey home{host, left.pos};
        const auto plain = storage::encode_checkpoint(c);
        const auto original = level.entities.back();
        auto extra = saving_format(c).value();
        extra.endermites = true;
        require(!storage::decode_checkpoint(encode_header(c, extra)), "spurious endermite marker");
        auto& e = level.entities.back();
        e.set_kind(EntityKind::endermite);
        auto& m = e.endermite();
        m.yaw = -127.f;
        m.pitch = 29.f;
        m.head_yaw = -0.f;
        m.health = 6.5f;
        m.hurt_time = 8;
        m.lifetime = 2399;
        const auto bytes = storage::encode_checkpoint(c);
        const auto restored = storage::decode_checkpoint(bytes);
        require(bytes.at(11) == std::byte{107} && bytes.at(15) == std::byte{55} &&
                restored == c && storage::encode_checkpoint(*restored) == bytes &&
                digest(restored->state) == digest(c.state), "independent lifetime, signed zero and stream");
        const auto raw = encode_column(level, 55);
        require(raw.at(11) == std::byte{107} && raw.at(15) == std::byte{55} &&
                decode_column(raw, home, 55) == level && !decode_column(raw, home, 54), "one owning column");
        const auto field = std::ranges::search(raw, protocol::as_bytes("ticks"));
        require(!field.empty() && field.begin() - raw.begin() >= 30, "complete endermite extension");
        const auto offset = static_cast<std::size_t>(field.begin() - raw.begin()) - 21;
        require(raw.at(offset) == std::byte{9} && raw.at(offset + 1) == std::byte{95} &&
                raw.at(offset + 18) == std::byte{8} && raw.at(offset + 19) == std::byte{0}, "stored lifetime and damage");
        const auto malformed = [&](auto change) {
            auto altered = raw;
            change(altered);
            require(!decode_column(altered, home, 55), "invalid endermite column");
        };
        malformed([&](auto& b) { b.at(offset + 1) = std::byte{96}; });
        malformed([&](auto& b) { b.at(offset + 18) = std::byte{11}; });
        malformed([&](auto& b) { b.at(offset + 19) = std::byte{1}; });
        malformed([&](auto& b) { std::fill_n(b.begin() + offset - 9, 9, std::byte{}); });
        for (const auto field : {2, 6, 10, 14})
            malformed([&](auto& b) { std::fill_n(b.begin() + offset + field, 4, std::byte{255}); });
        malformed([](auto& b) { b.erase(b.begin() + 8, b.begin() + 12); });
        malformed([](auto& b) { b.at(11) = std::byte{105}; });
        malformed([&](auto& b) { b.insert(b.begin() + 8, raw.begin() + 8, raw.begin() + 12); });
        const Path root = "/endermites";
        MemoryFilesystem fs;
        std::set<std::string> damaged;
        const std::set<ChunkKey> none;
        const auto all = stage_columns(fs, root, 1, c, {}, nullptr, damaged).value();
        const auto next = stage_columns(fs, root, 1, c, all.columns, &none, damaged).value();
        bool unsupported{};
        ColumnIndex found;
        require(next.columns == all.columns && load_columns(fs, root, 1, next.bytes, 55, found, unsupported, damaged) == c &&
                !unsupported && found == all.columns, "cold column reused");
        bool refused{};
        try { (void)encode_header(c, {55}); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "cannot hide an endermite");
        c.rules_id = player_rules;
        require(!saving_format(c), "requires v15");
        c.rules_id = portal_rules;
        e.last_tick = 1;
        require(!saving_format(c), "future turn");
        e.last_tick = 0;
        e.position.x = 16;
        require(!saving_format(c), "missing host");
        e.position.x = 2;
        e.seeded = false;
        e.own_random = 0;
        require(!saving_format(c), "requires a random stream");
        e = original;
        require(storage::encode_checkpoint(c) == plain, "legacy world stays byte-identical");
    }
}

CIRCUIT_TEST("a player pearl keeps its flight level and renewal deadline independently of a bottle") {
    for (const auto id : releases) for (const auto host : {ow, DimensionId::the_nether, DimensionId::the_end}) {
        auto c = arrows(id);
        auto& level = c.state.level(ow);
        level.dimension = host;
        level.chunks.pop_back();
        level.entities.pop_back();
        const ChunkKey home{host, left.pos};
        const auto original = storage::encode_checkpoint(c);
        const auto baseline = encode_column(level, 55);
        auto extra = saving_format(c).value();
        extra.pearls = true;
        require(!storage::decode_checkpoint(encode_header(c, extra)), "a marker needs a pearl");

        auto& pearl = level.entities.back();
        const auto previous = pearl;
        pearl.set_kind(EntityKind::ender_pearl);
        pearl.ender_pearl().in_water = true;
        pearl.ender_pearl().ticket_delay = 39;
        auto& data = pearl.ender_pearl().thrown.emplace(SnowballThrow{shot.owner, -0.f, 85.f, true});
        const auto plain = encode_column(level, 55);
        require(plain.at(11) == std::byte{105} && plain.at(15) == std::byte{55} &&
                decode_column(plain, home, 55) == level && !decode_column(plain, home, 54), "pearl marker alone");

        const auto field = std::ranges::search(plain, protocol::as_bytes("ticks"));
        require(!field.empty() && field.begin() - plain.begin() >= 36, "complete projectile state");
        const auto off = static_cast<std::size_t>(field.begin() - plain.begin()) - 27;
        require(plain.at(off) == std::byte{1} && plain.at(off + 25) == std::byte{39},
                "left the thrower with 39 turns to renewal");
        auto malformed = [&](auto edit) {
            auto raw = plain;
            edit(raw);
            require(!decode_column(raw, home, 55), "invalid pearl column");
        };
        malformed([&](auto& b) { b.at(off + 25) = std::byte{40}; });
        malformed([&](auto& b) { b.at(off) = std::byte{4}; });
        malformed([&](auto& b) { std::fill_n(b.begin() + off - 9, 9, std::byte{}); });
        malformed([&](auto& b) { std::fill_n(b.begin() + off + 1, 16, std::byte{}); });
        malformed([&](auto& b) { std::fill_n(b.begin() + off + 17, 4, std::byte{255}); });
        malformed([](auto& b) { b.erase(b.begin() + 8, b.begin() + 12); });
        malformed([](auto& b) { b.at(11) = std::byte{104}; });
        malformed([&](auto& b) { b.insert(b.begin() + 8, plain.begin() + 8, plain.begin() + 12); });

        const auto version = BundleRegistry::select_for_replay(id, portal_rules).value()->protocol;
        data.projectile = named(items::ender_pearl, 1, "mine", 0, version == 769 ? 772 : 769);
        require(!saving_format(c), "a foreign item patch is invalid");
        data.projectile = named(items::ender_pearl, 1, "mine", 0, version);
        const auto carried = encode_column(level, 55);
        require(carried.at(off) == std::byte{3} && decode_column(carried, home, 55) == level, "one item appearance");
        auto bad = carried;
        bad.at(off + 27) = std::byte{2};
        require(!decode_column(bad, home, 55), "the carried pearl cannot become a stack");
        const auto packed = storage::encode_checkpoint(c);
        const auto restored = storage::decode_checkpoint(packed);
        require(restored == c && digest(restored->state) == digest(c.state) &&
                storage::encode_checkpoint(*restored) == packed, "owner, item, water and reservation clock preserved");
        bool refused{};
        try { (void)encode_header(c, {55}); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "cannot demote a live pearl");
        auto& other = level.entities.front();
        const auto was = other;
        other.set_kind(EntityKind::experience_bottle);
        other.experience_bottle().thrown = SnowballThrow{shot.owner};
        const auto pair = storage::encode_checkpoint(c);
        require(pair.at(11) == std::byte{105} && pair.at(15) == std::byte{104} &&
                storage::decode_checkpoint(pair) == c, "distinct tags and custom items");
        other = was;
        c.rules_id = player_rules;
        require(!saving_format(c), "requires v15");
        c.rules_id = portal_rules;
        pearl.last_tick = c.state.time + 1;
        require(!saving_format(c), "no future turn");
        pearl.last_tick = 0;
        pearl.seeded = false;
        pearl.own_random = 0;
        require(!saving_format(c), "the throw stream must be present");
        pearl = previous;
        require(storage::encode_checkpoint(c) == original && encode_column(level, 55) == baseline,
                "unmarked saves remain byte-identical");
    }
}
CIRCUIT_TEST("offline pearls stay in the player header across untouched column generations") {
    for (const auto id : releases) {
        auto c = arrows(id);
        const auto protocol = BundleRegistry::select_for_replay(id, portal_rules).value()->protocol;
        auto& owner = c.state.players.emplace_back();
        owner.player = shot.owner;
        owner.avatar.emplace();
        const auto baseline = storage::encode_checkpoint(c);
        const Path root = "/offline-pearls";
        MemoryFilesystem fs;
        std::set<std::string> damaged;
        const std::set<ChunkKey> none;
        const auto plain = stage_columns(fs, root, 1, c, {}, nullptr, damaged).value();
        auto& first = owner.pearls.emplace_back();
        first.uuid = {61, 1};
        first.dimension = DimensionId::the_nether;
        first.position = {-125.25, 74.5, 275.125};
        first.velocity = {-1.125, .75, .125};
        first.yaw = -0.f;
        first.pitch = 13.5f;
        first.left_owner = true;
        first.own_random = (1ULL << 48) - 1;
        first.projectile = named(items::ender_pearl, 1, "mine", 0, protocol);
        auto& second = owner.pearls.emplace_back();
        second.dimension = DimensionId::the_end;
        second.uuid = {61, 2};
        second.position = {1.5, 70, 2};
        const auto bytes = storage::encode_checkpoint(c);
        require(bytes.at(11) == std::byte{106} && bytes.at(15) == std::byte{55}, "no live marker on suspended players");
        const auto back = storage::decode_checkpoint(bytes);
        require(back == c && storage::encode_checkpoint(*back) == bytes && digest(back->state) == digest(c.state),
                "flight order, host, motion, item and UUID survive without their columns");
        const auto staged = stage_columns(fs, root, 1, c, plain.columns, &none, damaged).value();
        bool unsupported{};
        ColumnIndex found;
        require(staged.columns == plain.columns && staged.bytes != plain.bytes &&
                load_columns(fs, root, 1, staged.bytes, 55, found, unsupported, damaged) == c &&
                found == plain.columns && !unsupported, "header-only saves retain pristine columns");
        auto& level = c.state.level(ow);
        auto column = level;
        column.chunks.pop_back();
        column.entities.pop_back();
        auto raw = encode_column(column, 55);
        raw.insert(raw.begin() + 8, bytes.begin() + 8, bytes.begin() + 12);
        require(!decode_column(raw, left, 55), "columns never own offline pearls");
        bool refused{};
        try { (void)encode_header(c, {55}); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "cannot demote a player header");
        // Identity conflicts are caught before the encoder can emit a body.
        const auto uuid = second.uuid;
        for (const auto bad : {owner.pearls.front().uuid, level.entities.front().uuid,
                               circuit::entity::Uuid{owner.player.hi, owner.player.lo}, circuit::entity::Uuid{}}) {
            second.uuid = bad;
            require(!saving_format(c), "invalid or occupied UUID rejected before staging");
            bool blocked{};
            try { (void)encode_header(c, saving_format(*back).value()); }
            catch (const std::invalid_argument&) { blocked = true; }
            require(blocked, "an explicit marker cannot bypass identity checks");
        }
        second.uuid = uuid;
        const auto snapshot = second;
        const auto check_bad = [&](auto fault) {
            fault(second);
            require(!saving_format(c), "invalid player pearl rejected");
            require(!storage::decode_checkpoint(encode_header(c, saving_format(*back).value())), "invalid player pearl rejected on read");
            second = snapshot;
        };
        check_bad([](auto& p) { p.dimension = static_cast<DimensionId>(10); });
        check_bad([](auto& p) { p.position.x = std::numeric_limits<double>::quiet_NaN(); });
        check_bad([](auto& p) { p.position.y = 1e7; });
        check_bad([](auto& p) { p.velocity.z = std::numeric_limits<double>::infinity(); });
        check_bad([](auto& p) { p.own_random = 1ULL << 48; });
        check_bad([](auto& p) { p.pitch = std::numeric_limits<float>::quiet_NaN(); });
        check_bad([](auto& p) { p.projectile = {items::ender_pearl, 2}; });
        check_bad([&](auto& p) { p.projectile = named(items::ender_pearl, 1, "bad", 0, protocol == 769 ? 772 : 769); });
        level.presences.push_back({shot.owner, {}});
        require(!saving_format(c), "an offline player's pearls cannot accompany a presence");
        level.presences.clear();
        const auto old = level.entities.front();
        auto& flight = level.entities.front();
        flight.set_kind(EntityKind::ender_pearl);
        flight.ender_pearl().thrown = SnowballThrow{shot.owner};
        require(!saving_format(c), "same owner already has a live pearl");
        flight.ender_pearl().thrown->owner = {6, 7};
        const auto mixed = storage::encode_checkpoint(c);
        require(mixed.at(11) == std::byte{106} && mixed.at(15) == std::byte{105} &&
                mixed.at(19) == std::byte{55} && storage::decode_checkpoint(mixed) == c, "independent owners");
        flight = old;
        c.rules_id = player_rules;
        require(!saving_format(c), "requires v15");
        c.rules_id = portal_rules;
        owner.avatar.reset();
        require(!saving_format(c), "suspended pearls require an avatar");
        owner.avatar.emplace();
        owner.pearls.clear();
        require(storage::encode_checkpoint(c) == baseline, "unmarked players remain byte-identical");
    }
}

CIRCUIT_TEST("endermite traits round-trip in an occupied column with names and signed lifetime") {
    for (const auto id : releases) for (const auto host : {ow, DimensionId::the_nether, DimensionId::the_end}) {
        auto c = arrows(id);
        auto& level = c.state.level(ow);
        level.dimension = host;
        level.chunks.pop_back();
        level.entities.pop_back();
        const ChunkKey home{host, left.pos};
        auto& e = level.entities.back();
        e.set_kind(EntityKind::endermite);
        const auto idle = storage::encode_checkpoint(c);
        require(idle.at(11) == std::byte{107}, "the original idle layout");
        require(e.set_animal_name({}, true), "visible without a name");
        e.endermite().activity.arrow_fire = 119;
        const auto prior = saving_format(c).value();
        const auto old = storage::encode_checkpoint(c);
        const auto old_column = encode_column(level, 55);
        require(prior.wire() == 120 && !prior.endermite_traits, "a display alone needs no new flags");
        require(e.set_endermite_traits({true, true, true, true, 8, -2, -0.}), "full set including signed zero");
        const auto bytes = storage::encode_checkpoint(c);
        const auto row = encode_column(level, 55);
        const auto restored = storage::decode_checkpoint(bytes);
        require(bytes.at(11) == std::byte{121} && bytes.at(15) == std::byte{120} && restored == c &&
                storage::encode_checkpoint(*restored) == bytes && digest(restored->state) == digest(c.state) &&
                row.size() == old_column.size() + 18 && decode_column(row, home, 55) == level,
                "all fields survive alongside the fire and display");
        bool refused{};
        try { (void)encode_header(c, prior); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "an older header cannot conceal the traits");
        const auto pattern = protocol::Writer().u8(127).f64(-0.).u8(8).i32(-2).take();
        const auto field = std::ranges::search(row, pattern);
        require(!field.empty(), "canonical order and signed bits");
        const auto at = field.begin() - row.begin();
        const auto reject = [&](auto damage) {
            auto bad = row;
            damage(bad);
            require(!decode_column(bad, home, 55), "a corrupt trait record cannot enter a cold column");
        };
        reject([&](auto& b) { b.at(at) = std::byte{255}; });
        reject([&](auto& b) { b.at(at) = std::byte{111}; });
        reject([&](auto& b) { std::fill_n(b.begin() + at + 1, 8, std::byte{255}); });
        reject([&](auto& b) { b.at(at + 9) = std::byte{0}; });
        reject([&](auto& b) { b.at(at + 9) = std::byte{11}; });
        reject([&](auto& b) { std::fill_n(b.begin() + at + 10, 4, std::byte{}); });
        reject([&](auto& b) { b.erase(b.begin() + at + 13); });
        reject([&](auto& b) { b.erase(b.begin() + 8, b.begin() + 12); });
        reject([&](auto& b) { b.insert(b.begin() + 8, row.begin() + 8, row.begin() + 12); });
        const Path root = "/mite-traits";
        MemoryFilesystem fs;
        std::set<std::string> damaged;
        ColumnIndex found;
        bool unsupported{};
        const auto all = stage_columns(fs, root, 1, c, {}, nullptr, damaged).value();
        const std::set<ChunkKey> none;
        const auto next = stage_columns(fs, root, 1, c, all.columns, &none, damaged).value();
        require(next.columns == all.columns && load_columns(fs, root, 1, next.bytes, 55, found, unsupported, damaged) == c &&
                !unsupported && found == all.columns, "reuse the original cold column");
        for (const auto age : {INT32_MIN, -1, 0, 2399, 2400, INT32_MAX}) {
            e.endermite().set_lifetime(age);
            require(e.endermite().saved_lifetime() == age && storage::decode_checkpoint(storage::encode_checkpoint(c)) == c &&
                    decode_column(encode_column(level, 55), home, 55) == level, "signed lifetime boundary");
        }
        require(e.set_endermite_traits({}) && storage::encode_checkpoint(c) == old &&
                encode_column(level, 55) == old_column, "restore the exact previous bytes");
        e.endermite().activity = {};
        require(e.set_animal_name({}, false) && storage::encode_checkpoint(c) == idle, "restore marker 107");
    }
}
} // namespace
