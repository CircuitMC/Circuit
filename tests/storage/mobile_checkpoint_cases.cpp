// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "memory_fs.hpp"
#include <circuit/storage/world_directory.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/framing.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <algorithm>
#include <array>
#include <limits>

namespace {
using circuit::test::require;
using namespace circuit::gameplay;
namespace storage = circuit::storage;
namespace contracts = circuit::contracts;
using namespace storage::detail;
using animal::CowOrigin;
using animal::CowDecision;
constexpr auto ow = contracts::DimensionId::overworld;
constexpr contracts::ChunkKey home{ow, {-1, 0}};
constexpr circuit::entity::Uuid ns{44, 55};

storage::Checkpoint snapshot(const char* id) {
    storage::Checkpoint c{id, std::string(contracts::portal_rules), 41, {}, {}};
    c.state.entity_namespace = ns;
    c.state.next_entity_id = 3;
    c.state.time = 39;
    auto& l = c.state.level(ow);
    l.chunks.push_back({home.pos, 1, ChunkLevel::unloaded, 34, 34});
    for (std::uint64_t n = 1; n <= 2; ++n) {
        auto& e = l.entities.emplace_back(EntityKind::cow);
        e.assign_spawn_id({n});
        e.uuid = {8, n};
        e.position = {n == 1 ? -.25 : -3.5, -56, .5};
        e.last_tick = 34;
        auto& a = e.animal();
        a.no_gravity = n == 2;
        a.timers.no_ai = n == 2;
        a.timers.in_love = 561;
        if (n == 1) a.activity = {{8, 2}, CowOrigin::mobile, CowDecision::skip, 33, 6, 180.5F};
    }
    return c;
}

CIRCUIT_TEST("mobile waypoint and exact steering survive a mixed generation, checkpoint and WAL boundary") {
    static_assert(sizeof(animal::CowActivity) == 24);
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = snapshot(id);
        auto& level = c.state.level(ow);
        auto& brain = level.entities.front().animal().activity;
        const auto active = brain;
        const auto bytes = encode_column(level, 55);
        require(bytes.at(11) == std::byte{69} && bytes.at(15) == std::byte{63} &&
                    bytes.at(19) == std::byte{58} && bytes.at(23) == std::byte{55}, "required marker stack");
        require(decode_column(bytes, home, 55) == level && !decode_column(bytes, home, 54), "actual column");
        brain.origin = CowOrigin::born;
        brain.yaw = 0;
        brain.waypoint_code = 0;
        const auto legacy = encode_column(level, 55);
        require(legacy.at(11) == std::byte{63} && decode_column(legacy, home, 55) == level, "unextended activity");
        brain = active;
        for (unsigned i = 0; i <= 9; ++i) {
            brain.waypoint_code = i;
            const auto indexed = encode_column(level, 55);
            require(decode_column(indexed, home, 55) == level, "all same-height offsets including the eastward seam");
        }
        brain = active;
        level.chunks.push_back({{0, 0}, 1, ChunkLevel::unloaded, 34, 34});
        level.entities[1].position.x = 2.5;
        level.entities[0].animal().love_cause = contracts::PlayerKey{9, 6};
        Scoreboard board;
        require(board.create("count") && board.set({"x", "count"}, 0), "score data");
        c.state.scores = ScoreSnapshot(board.image());
        BossBar bar;
        bar.name = {"Seen", "red", 0, 0};
        c.state.bossbars = BossSnapshot({{{"x:seen", bar}}});
        const auto saved = storage::encode_checkpoint(c);
        require(saved.at(11) == std::byte{69} && saved.at(15) == std::byte{68} && saved.at(19) == std::byte{67} &&
                    saved.at(23) == std::byte{63} && saved.at(27) == std::byte{61} && storage::decode_checkpoint(saved) == c,
                "ordering of local and global data");
        circuit::test::MemoryFilesystem fs;
        const storage::Path root{"/mobile"};
        storage::WorldDirectory writer(fs, root, id, c.rules_id, ns);
        writer.checkpoint_columns(c, nullptr, storage::FlatColumns{}).value();
        writer.append({40, {}}, true).value();
        auto copy = fs.crashed();
        const auto restored = storage::WorldDirectory(copy, root, id, c.rules_id, ns).recover().value().value();
        require(restored.checkpoint == c && restored.inputs == std::vector<contracts::TickInput>{{40, {}}} &&
                    restored.notes.empty(), "no target reset during storage recovery");
        brain = {.origin = CowOrigin::born};
        const auto downgraded = storage::encode_checkpoint(c);
        require(downgraded.at(11) == std::byte{68} && storage::decode_checkpoint(downgraded) == c,
                "last mobile record is gone");
    }
}

CIRCUIT_TEST("mobile origin binds finite steering to a valid target without aliasing old cow records") {
    auto c = snapshot("java-1.21.8");
    auto& l = c.state.level(ow);
    auto& e = l.entities.front();
    auto& a = e.animal().activity;
    const auto active = a;
    a.yaw = 0;
    const auto before = c.state;
    const auto digest0 = digest(before);
    const auto zero = encode_column(l, 55);
    a.yaw = -0.F;
    require(c.state != before && digest(c.state) != digest0 && encode_column(l, 55) != zero &&
                decode_column(encode_column(l, 55), home, 55) == l, "signed zero is state");
    a.yaw = 0;
    ++a.waypoint_code;
    require(digest(c.state) != digest0 && c.state != before, "a changed waypoint is state");
    const auto reject = [&](auto mutate) {
        a = active;
        mutate(a);
        bool failed{};
        try { (void)encode_column(l, 55); }
        catch (const std::invalid_argument&) { failed = true; }
        require(failed && !saving_format(c), "reject at both encoding boundaries");
    };
    reject([](auto& state) { state.origin = CowOrigin::born; });
    reject([](auto& state) { state.origin = CowOrigin::born; state.waypoint_code = 0; state.yaw = -0.F; });
    reject([](auto& state) { state.waypoint_code = 10; });
    reject([](auto& state) { state.target = {}; state.elapsed = 0; });
    reject([](auto& state) { state.yaw = std::numeric_limits<float>::infinity(); });
    reject([](auto& state) { state.yaw = std::numeric_limits<float>::quiet_NaN(); });
    reject([](auto& state) { state.yaw = 361; });
    reject([](auto& state) { state.yaw = -1; });
    a = active;
    require(!a.valid_steering({contracts::world_border - .5, -56, 0}), "eastern neighbor outside the world");
    a.waypoint_code = 4;
    require(!a.valid_steering({-contracts::world_border, -56, 0}), "western neighbor outside the world");
    a = active;
    a.restart();
    require(!a.waypoint_code && a.target == circuit::entity::Uuid{} && !a.elapsed && a.yaw == active.yaw,
            "forget local route on restart only");
    c.rules_id = contracts::player_rules;
    require(!saving_format(c), "no downgrade into legacy history");
}

CIRCUIT_TEST("an unmarked, redundant or malformed mobile column cannot be silently treated as an older activity") {
    auto c = snapshot("java-1.21.4");
    auto& l = c.state.level(ow);
    const auto bytes = encode_column(l, 55);
    auto hidden = bytes;
    hidden.erase(hidden.begin() + 8, hidden.begin() + 12);
    require(!decode_column(hidden, home, 55), "origin reserved in marker 63");
    auto repeated = bytes;
    repeated.insert(repeated.begin() + 8, bytes.begin() + 8, bytes.begin() + 12);
    require(!decode_column(repeated, home, 55), "repeated outer marker");
    auto plain = l;
    plain.entities[0].animal().activity = {.origin = CowOrigin::born};
    auto extra = encode_column(plain, 55);
    extra.insert(extra.begin() + 8, bytes.begin() + 8, bytes.begin() + 12);
    require(!decode_column(extra, home, 55), "marker without an eligible actor");
    const std::array fields{std::byte{0x43}, std::byte{0x34}, std::byte{0x80}, std::byte{}, std::byte{6}};
    const auto offset = std::ranges::search(bytes, fields);
    require(!offset.empty(), "known steering bytes");
    for (const auto index : {0, 4}) {
        auto invalid = bytes;
        invalid.at(static_cast<std::size_t>(offset.begin() - bytes.begin()) + index) = std::byte{0xff};
        require(!decode_column(invalid, home, 55), "invalid yaw or waypoint on disk");
    }
}

CIRCUIT_TEST("a walking cow in flight keeps its motion and target without a level waypoint") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto state = snapshot(game);
        auto& adult = state.state.level(ow).entities.front();
        adult.position.y -= 0.25;
        adult.velocity = {0.03125, -0.125, 0};
        adult.on_ground = false;
        adult.fall_distance = 0.25;
        require(!saving_format(state), "a level waypoint is invalid in midair");
        adult.animal().activity.waypoint_code = 0;
        const auto packed = storage::encode_checkpoint(state);
        require(packed.at(11) == std::byte{69} && storage::decode_checkpoint(packed) == state,
                "the existing activity record preserves an airborne turn");
        circuit::test::MemoryFilesystem fs;
        const storage::Path path{"/stepping"};
        storage::WorldDirectory writer(fs, path, game, state.rules_id, ns);
        writer.checkpoint_columns(state, nullptr, storage::FlatColumns{}).value();
        writer.append({40, {}}, true).value();
        auto image = fs.crashed();
        const auto restored = storage::WorldDirectory(image, path, game, state.rules_id, ns).recover().value().value();
        require(restored.checkpoint == state && restored.inputs == std::vector<contracts::TickInput>{{40, {}}} &&
                restored.notes.empty(), "preserve the interrupted turn and the following input");
    }
}

CIRCUIT_TEST("walking adults retain birth provenance across a checkpoint and column recovery") {
    static_assert(static_cast<unsigned>(CowOrigin::mobile) == 3);
    static_assert(static_cast<unsigned>(CowOrigin::walking_born) == 4);
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = snapshot(game);
        auto& level = c.state.level(ow);
        auto& cow = level.entities.front();
        auto& brain = cow.animal().activity;
        const auto summoned = storage::encode_checkpoint(c);
        const auto prior = encode_column(level, 55);
        const auto original = digest(c.state);
        brain.origin = CowOrigin::walking_born;
        const auto packed = storage::encode_checkpoint(c);
        const auto column = encode_column(level, 55);
        require(packed.at(11) == std::byte{69} && packed.at(15) == std::byte{63} &&
                packed != summoned && storage::decode_checkpoint(packed) == c &&
                digest(c.state) != original, "one adult route and distinct origins");
        require(decode_column(column, home, 55) == level && column.size() == prior.size(),
                "same steering record width");
        auto altered = prior;
        const auto offset = std::mismatch(prior.begin(), prior.end(), column.begin()).first - prior.begin();
        require(altered.at(offset) == std::byte{3} && column.at(offset) == std::byte{4}, "origin byte");
        altered.at(offset) = std::byte{4};
        require(altered == column, "only the origin differs");
        altered.at(offset) = std::byte{5};
        require(!decode_column(altered, home, 55), "unknown provenance");
        altered = column;
        altered.erase(altered.begin() + 8, altered.begin() + 12);
        require(!decode_column(altered, home, 55), "walking origin needs marker 69");
        const auto saved = c;
        const auto fingerprint = digest(c.state);
        brain.yaw += 1;
        require(digest(c.state) != fingerprint, "walking turn in digest");
        brain.yaw -= 1;
        ++brain.waypoint_code;
        require(digest(c.state) != fingerprint, "walking route in digest");
        --brain.waypoint_code;
        cow.animal().timers = {.age = -1};
        brain.cancel();
        // Young ones stroll after the turn that gives them a facing. One of
        // another origin was summoned as an adult.
        require(saving_format(c) && storage::decode_checkpoint(storage::encode_checkpoint(c)) == c, "a born calf walks");
        brain.origin = CowOrigin::mobile;
        require(!saving_format(c), "a summoned adult is no calf");
        brain.origin = CowOrigin::walking_born;
        cow.animal().timers = {};
        cow.animal().no_gravity = true;
        require(!saving_format(c), "a walking adult has gravity");
        auto legacy = saved;
        legacy.rules_id = contracts::player_rules;
        require(!saving_format(legacy), "no downgrade of the activity profile");
        legacy = saved;
        legacy.state.level(ow).entities.front().animal().activity = {.origin = CowOrigin::born};
        const auto old = storage::encode_checkpoint(legacy);
        require(old.at(11) == std::byte{63} && storage::encode_checkpoint(storage::decode_checkpoint(old).value()) == old,
                "reading an adult born in the world leaves its old record alone");
        circuit::test::MemoryFilesystem fs;
        const storage::Path root{"/born"};
        storage::WorldDirectory writer(fs, root, game, saved.rules_id, ns);
        writer.checkpoint_columns(saved).value();
        writer.append({40, {}}, true).value();
        auto image = fs.crashed();
        const auto recovered = storage::WorldDirectory(image, root, game, saved.rules_id, ns).recover().value().value();
        require(recovered.checkpoint == saved && recovered.inputs == std::vector<contracts::TickInput>{{40, {}}} &&
                    recovered.notes.empty(), "no restart, identity change or route loss on recovery");
    }
}


storage::Checkpoint breeding_pair(const char* release, EntityKind kind) {
    auto current = snapshot(release);
    auto& entities = current.state.level(ow).entities;
    for (auto& e : entities) {
        e.set_kind(kind);
        auto& p = e.animal();
        p.no_gravity = true;
        p.timers.no_ai = e.id.value == 2;
        p.timers.in_love = 544;
        if (kind == EntityKind::chicken) p.timers.egg_lay_time = 6744;
    }
    entities.front().animal().activity = {entities.back().uuid, animal::BreedOrigin::controlled,
                                          animal::BreedDecision::evaluate, 55};
    return current;
}

CIRCUIT_TEST("each active flock species has a distinct marker that leaves stationary histories unchanged") {
    for (auto release : {"java-1.21.4", "java-1.21.8"}) for (auto kind : {EntityKind::chicken, EntityKind::sheep}) {
        auto c = breeding_pair(release, kind);
        auto& level = c.state.level(ow);
        auto& actor = level.entities.front();
        const auto bird = kind == EntityKind::chicken;
        const auto marker = std::byte(bird ? 72 : 71);
        const auto full = storage::encode_checkpoint(c);
        const auto column = encode_column(level, 55);
        require(full.at(11) == marker && full.at(15) == std::byte{58} && full.at(19) == std::byte{55} &&
                storage::decode_checkpoint(full) == c, "one species marker independent of cattle");
        require(column.at(11) == marker && column.at(15) == std::byte{58} && column.at(19) == std::byte{55} &&
                decode_column(column, home, 55) == level, "cold column restores species and mate");
        require(actor.has_breeding_activity() && !actor.has_cow_activity() && !actor.has_active_kind(),
                "no substitution by cattle or silent export");
        auto bad = column;
        bad.at(11) = std::byte(bird ? 71 : 72);
        require(!decode_column(bad, home, 55), "wrong species marker");
        bad = column;
        bad.erase(bad.begin() + 12, bad.begin() + 16);
        require(!decode_column(bad, home, 55), "missing animal base");
        bad = column;
        bad.erase(bad.begin() + 8, bad.begin() + 12);
        require(!decode_column(bad, home, 55), "hidden activity");
        bad = column;
        bad.insert(bad.begin() + 8, column.begin() + 8, column.begin() + 12);
        require(!decode_column(bad, home, 55), "duplicate marker");
        const auto key = digest(c.state);
        auto& p = actor.animal();
        ++p.activity.elapsed;
        require(digest(c.state) != key && encode_column(level, 55) != column, "elapsed time contributes to dirtiness");
        --p.activity.elapsed;
        if (bird) {
            p.timers.egg_lay_time = INT32_MIN;
            require(digest(c.state) != key && decode_column(encode_column(level, 55), home, 55) == level,
                    "signed egg counter remains independent");
        }
        p.activity = {};
        p.timers.no_ai = true;
        const auto original = storage::encode_checkpoint(c);
        require(original.at(11) == std::byte{58} && storage::encode_checkpoint(storage::decode_checkpoint(original).value()) == original,
                "stationary history drops the extension");
    }
}

CIRCUIT_TEST("flock history rejects conflicting identities, species timers and cattle steering") {
    for (auto kind : {EntityKind::sheep, EntityKind::chicken}) {
        const auto c = breeding_pair("java-1.21.4", kind);
        const auto reject = [&](auto edit) {
            auto changed = c;
            auto& actor = changed.state.level(ow).entities.front();
            edit(changed, actor, actor.animal());
            require(!saving_format(changed), "invalid activity rejected on save");
        };
        reject([](auto& w, auto&, auto&) { w.rules_id = contracts::player_rules; });
        reject([](auto& w, auto&, auto&) { w.state.entity_namespace.reset(); });
        reject([](auto&, auto& e, auto&) { e.uuid = {}; });
        reject([](auto&, auto& e, auto& p) { p.activity.target = e.uuid; });
        reject([](auto&, auto&, auto& p) { p.timers.no_ai = true; });
        reject([](auto&, auto&, auto& p) { p.activity.yaw = -0.0f; });
        reject([](auto&, auto&, auto& p) { p.activity.waypoint_code = 9; });
        reject([](auto&, auto&, auto& p) { p.activity.elapsed = 58; });
        reject([](auto&, auto&, auto& p) { p.activity.next = animal::BreedDecision::opening; });
        reject([](auto&, auto&, auto& p) { p.timers.egg_lay_time = p.timers.egg_lay_time ? std::nullopt : std::optional{1}; });
        for (auto source : {animal::BreedOrigin::mobile, animal::BreedOrigin::walking_born})
            reject([&](auto&, auto&, auto& p) { p.no_gravity = false; p.activity.origin = source; });
    }
}

CIRCUIT_TEST("mixed breeding records preserve birth, phase, mate and egg data across checkpoint recovery") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = breeding_pair(game, EntityKind::sheep);
        auto& actors = c.state.level(ow).entities;
        const auto hens = breeding_pair(game, EntityKind::chicken);
        for (auto e : hens.state.level(ow).entities) {
            e.id = {c.state.next_entity_id++};
            e.uuid = {9, e.id.value};
            if (!e.animal().timers.no_ai) e.animal().activity.target = {9, 4};
            actors.push_back(e);
        }
        auto chick = actors.back();
        chick.id = {c.state.next_entity_id++};
        chick.uuid = {9, 5};
        chick.animal().activity.origin = animal::BreedOrigin::born;
        chick.animal().timers = {-24000, 0, 7000, false};
        chick.animal().no_gravity = false;
        actors.push_back(chick);
        auto cow = snapshot(game).state.level(ow).entities.front();
        cow.id = {c.state.next_entity_id++};
        cow.uuid = {9, 6};
        cow.animal().activity.cancel();
        cow.animal().love_cause = contracts::PlayerKey{21, 32};
        actors.push_back(cow);
        const auto encoded = storage::encode_checkpoint(c);
        require(encoded.at(11) == std::byte{72} && encoded.at(15) == std::byte{71} &&
                encoded.at(19) == std::byte{69} && encoded.at(23) == std::byte{63} &&
                encoded.at(27) == std::byte{61} && encoded.at(31) == std::byte{58} &&
                storage::decode_checkpoint(encoded) == c, "independent origins and counters");
        circuit::test::MemoryFilesystem fs;
        const storage::Path root{"/flock"};
        storage::WorldDirectory writer(fs, root, game, c.rules_id, ns);
        writer.checkpoint_columns(c).value();
        writer.append({40, {}}, true).value();
        auto image = fs.crashed();
        const auto read = storage::WorldDirectory(image, root, game, c.rules_id, ns).recover().value().value();
        require(read.notes.empty() && read.checkpoint == c && read.inputs == std::vector<contracts::TickInput>{{40, {}}},
                "recovered a mixed generation and its exact log");
    }
}

CIRCUIT_TEST("walking injuries preserve marker 74 alongside healthy steering and biome palettes") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (auto source : {CowOrigin::mobile, CowOrigin::walking_born}) {
        auto c = snapshot(id);
        auto& l = c.state.level(ow);
        auto& adult = l.entities.front();
        adult.animal().activity.origin = source;
        adult.animal().activity.cancel();
        auto& calf = l.entities.back().animal();
        calf = {};
        calf.activity.origin = CowOrigin::born;
        calf.timers.age = -24000;
        calf.injury = {4, 3, 0};
        const auto old = saving_format(c).value();
        const auto legacy = storage::encode_checkpoint(c);
        const auto prior = encode_column(l, 55);
        require(legacy.at(11) == std::byte{74} && legacy.at(15) == std::byte{69} &&
                storage::decode_checkpoint(legacy) == c && decode_column(prior, home, 55) == l,
                "a healthy walker in an injured newborn stream consumes no injury bytes");

        const auto before = digest(c.state);
        auto& hurt = adult.animal().injury;
        hurt = {8, 2, 0};
        const auto injured = encode_column(l, 55);
        require(injured.at(11) == std::byte{76} && injured.at(15) == std::byte{74} &&
                injured.size() == prior.size() + 7 && decode_column(injured, home, 55) == l &&
                digest(c.state) != before, "a separate outer marker and one walking payload");
        bool refused = false;
        try { (void)encode_header(c, old); }
        catch (const std::invalid_argument&) { refused = true; }
        require(refused, "an explicit old layout may not omit an injured adult");
        hurt = {};
        require(encode_column(l, 55) == prior && storage::encode_checkpoint(c) == legacy,
                "last walking injury disappears without rewriting the older layout");
        BiomeField::Cells indices(ColumnBiomes::cell_count(ow));
        indices.front() = 1;
        l.chunks.front().biomes = ColumnBiomes::create(ow, {"minecraft:desert", "minecraft:plains"}, indices).value();
        hurt = {10, 0, 19};
        const auto encoded = storage::encode_checkpoint(c);
        require(encoded.at(11) == std::byte{76} && encoded.at(15) == std::byte{75} &&
                encoded.at(19) == std::byte{74} && encoded.at(23) == std::byte{69} &&
                storage::decode_checkpoint(encoded) == c, "independent walking, palette and newborn data");
        c.rules_id = contracts::player_rules;
        require(!saving_format(c), "original rules do not acquire the new marker");
    }
}

CIRCUIT_TEST("a walking injury requires one marked valid steering record and exact damage bytes") {
    auto c = snapshot("java-1.21.8");
    auto& l = c.state.level(ow);
    auto& a = l.entities.front().animal();
    a.injury = {4, 8, 0};
    const auto column = encode_column(l, 55);
    require(column.at(11) == std::byte{76} && column.at(15) == std::byte{69} &&
            decode_column(column, home, 55) == l, "walking alone never adds marker 74");
    for (int offset : {8, 12, 16, 20}) {
        auto missing = column;
        missing.erase(missing.begin() + offset, missing.begin() + offset + 4);
        require(!decode_column(missing, home, 55), "all required nested markers");
    }
    auto repeated = column;
    repeated.insert(repeated.begin() + 8, column.begin() + 8, column.begin() + 12);
    require(!decode_column(repeated, home, 55), "duplicate walking injury marker");
    const std::array fields{std::byte{0x43}, std::byte{0x34}, std::byte{0x80}, std::byte{}, std::byte{6},
                            std::byte{4}, std::byte{8}, std::byte{}};
    const auto first = std::ranges::search(column, fields);
    require(!first.empty(), "injury follows yaw and waypoint");
    for (unsigned i : {5, 6, 7}) {
        auto corrupt = column;
        corrupt.at(static_cast<std::size_t>(first.begin() - column.begin()) + i) = std::byte{0xff};
        require(!decode_column(corrupt, home, 55), "corrupt injury must not hide a heading");
    }
    a.injury = {10, 9, 1};
    require(!saving_format(c), "a dying animal cannot pursue a mate");
    a.injury = {};
    auto unused = saving_format(c).value();
    unused.walking_injuries = true;
    require(!storage::decode_checkpoint(encode_header(c, unused)), "redundant walking injury marker");
}

CIRCUIT_TEST("only an affected mobile column needs the extra bytes through a generation change") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = snapshot(game);
        auto& l = c.state.level(ow);
        l.chunks.push_back({{0, 0}, 1, ChunkLevel::unloaded, 34, 34});
        auto& first = l.entities.front();
        first.animal().activity.cancel();
        auto& sibling = l.entities.back();
        sibling.animal() = {};
        sibling.animal().activity.origin = CowOrigin::walking_born;
        sibling.position.x = 4.5;
        circuit::test::MemoryFilesystem fs;
        const storage::Path path{"/walker"};
        storage::WorldDirectory dir(fs, path, game, c.rules_id, ns);
        dir.checkpoint_columns(c).value();
        dir.append({40, {}}, true).value();
        c.state.time = 40;
        first.position.y = -131;
        first.animal().injury = {8, 7, 0};
        dir.checkpoint_columns(c).value();
        auto disk = fs.crashed();
        const auto saved = storage::WorldDirectory(disk, path, game, c.rules_id, ns).recover().value().value();
        require(saved.checkpoint == c && saved.inputs.empty() && saved.notes.empty(),
                "do not fall back through a valid newest injury generation");
    }
}

CIRCUIT_TEST("marker 76 protects the descent before the first wound only in the Overworld") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = snapshot(game);
        auto& l = c.state.level(ow);
        auto& actor = l.entities.front();
        actor.animal().activity.cancel();
        actor.position.y = -64;
        const auto original = saving_format(c).value();
        require(!original.walking_injuries, "the exact build floor keeps the old header");
        actor.position.y = -64.03125;
        const auto full = storage::encode_checkpoint(c);
        const auto part = encode_column(l, 55);
        require(full.at(11) == std::byte{76} && part.at(11) == std::byte{76} &&
                storage::decode_checkpoint(full) == c && decode_column(part, home, 55) == l,
                "before the first point of damage neither form can look like an old record");
        bool unmarked = false;
        try { (void)encode_header(c, original); }
        catch (const std::invalid_argument&) { unmarked = true; }
        require(unmarked, "do not launder a falling cow through the old header");
        // `/tp` leaves a cow on the ground at any height, on both official servers.
        actor.on_ground = true;
        require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c &&
                decode_column(encode_column(l, 55), home, 55) == l, "a command may leave a cow standing below the floor");
        actor.on_ground = false;
        for (auto level : {contracts::DimensionId::the_nether, contracts::DimensionId::the_end}) {
            auto other = l;
            other.dimension = level;
            other.entities.front().position.y = -0.125;
            bool rejected = false;
            try { (void)encode_column(other, 55); }
            catch (const std::invalid_argument&) { rejected = true; }
            auto bad = part;
            bad.at(28) = static_cast<std::byte>(level);
            require(rejected && !decode_column(bad, {level, home.pos}, 55), "no implied Overworld floor in another column");
            auto wrong = c;
            wrong.state.level(ow) = LevelDump{};
            wrong.state.level(ow).dimension = ow;
            wrong.state.level(level) = other;
            require(!saving_format(wrong), "unsupported host dimension in whole snapshots");
        }
    }
}

CIRCUIT_TEST("walking flock columns preserve profile, steering and species-specific timers independently of cattle") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto kind : {EntityKind::sheep, EntityKind::chicken})
        for (auto origin : {animal::BreedOrigin::walking_flock, animal::BreedOrigin::flock_born}) {
            auto c = breeding_pair(game, kind);
            auto& l = c.state.level(ow);
            auto& a = l.entities.front().animal();
            const auto previous = a;
            const auto old = storage::encode_checkpoint(c);
            const auto prior = encode_column(l, 55);
            const auto controlled = saving_format(c).value();
            a.activity.origin = origin;
            a.no_gravity = false;
            a.activity.yaw = 180.5F;
            a.activity.waypoint_code = 6;
            const auto clean = storage::encode_checkpoint(c);
            const auto part = encode_column(l, 55);
            const auto marker = std::byte(kind == EntityKind::sheep ? 71 : 72);
            require(clean.at(11) == std::byte{78} && clean.at(15) == marker && clean.at(19) == std::byte{58} &&
                    part.size() == prior.size() + 12 && storage::decode_checkpoint(clean) == c &&
                    decode_column(part, home, 55) == l, "standing activity does not borrow an old cow marker");
            bool refused = false;
            try { (void)encode_header(c, controlled); }
            catch (const std::invalid_argument&) { refused = true; }
            require(refused, "a forced old header cannot drop steering");
            a.injury = {2, 1, 0};
            require(decode_column(encode_column(l, 55), home, 55) == l, "a void hit that healed in part");
            a.injury = {2, 10, 0};
            refused = false;
            try { (void)encode_column(l, 55); }
            catch (const std::invalid_argument&) { refused = true; }
            require(refused, "a void hit leaves nine turns at most");
            if (kind == EntityKind::chicken) a.activity.cancel();
            a.injury = {};
            const auto healthy = encode_column(l, 55);
            a.injury = kind == EntityKind::chicken ? AnimalInjury{4, 9, 1} : AnimalInjury{4, 1, 0};
            const auto injured = encode_column(l, 55);
            require(injured.size() == healthy.size() && injured != healthy && decode_column(injured, home, 55) == l,
                    "both a dying chicken and a surviving sheep retain all three injury bytes");
            const std::array sample{std::byte{0x43}, std::byte{0x34}, std::byte{0x80}, std::byte{}, std::byte{6},
                                    std::byte{}, std::byte{}, std::byte{}};
            const auto field = std::ranges::search(part, sample);
            require(!field.empty(), "payload order");
            for (std::size_t offset : {0, 4, 5, 6, 7}) {
                auto bad = part;
                bad.at(static_cast<std::size_t>(field.begin() - part.begin()) + offset) = std::byte{0xff};
                require(!decode_column(bad, home, 55), "invalid yaw, waypoint or injury");
            }
            for (int offset : {8, 12, 16}) {
                auto bad = part;
                bad.erase(bad.begin() + offset, bad.begin() + offset + 4);
                require(!decode_column(bad, home, 55), "missing required marker");
            }
            auto repeated = part;
            repeated.insert(repeated.begin() + 8, part.begin() + 8, part.begin() + 12);
            require(!decode_column(repeated, home, 55), "duplicate outer marker");
            for (auto code : {69, 74, 76, 77, 79}) {
                auto bad = part;
                bad.at(11) = std::byte(code);
                require(!decode_column(bad, home, 55), "a different extension cannot replace 78");
            }
            a = previous;
            require(storage::encode_checkpoint(c) == old && encode_column(l, 55) == prior, "old bytes are stable");
            auto unused = controlled;
            unused.walking_flock = true;
            require(!storage::decode_checkpoint(encode_header(c, unused)), "superfluous marker");
        }
}

CIRCUIT_TEST("mobile sheep and hens survive mixed player travel and cattle damage through two generations") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = snapshot(id);
        auto& l = c.state.level(ow);
        l.entities.front().animal().injury = {4, 3, 0};
        auto& player = c.state.players.emplace_back();
        player.player = {123, 456};
        auto& avatar = player.avatar.emplace();
        avatar.dimension = ow;
        avatar.position = {-1.5, -56, .5};
        avatar.portal.cooldown = 5;
        for (auto kind : {EntityKind::sheep, EntityKind::chicken}) {
            auto e = breeding_pair(id, kind).state.level(ow).entities.front();
            e.id = {c.state.next_entity_id++};
            e.uuid = {21, e.id.value};
            e.animal().activity.cancel();
            e.animal().activity.origin = animal::BreedOrigin::walking_flock;
            e.animal().no_gravity = false;
            e.velocity = {0.05, -0.0784000015258789, -.0125};
            l.entities.push_back(e);
        }
        const auto bytes = storage::encode_checkpoint(c);
        require(bytes.at(11) == std::byte{78} && bytes.at(15) == std::byte{77} && bytes.at(19) == std::byte{76} &&
                bytes.at(23) == std::byte{72} && bytes.at(27) == std::byte{71} && bytes.at(31) == std::byte{69} &&
                storage::decode_checkpoint(bytes) == c, "full checkpoint with four independent extensions");
        const auto column = encode_column(l, 55);
        require(column.at(11) == std::byte{78} && column.at(15) == std::byte{76} &&
                decode_column(column, home, 55) == l, "avatar travel stays out of the column");
        circuit::test::MemoryFilesystem fs;
        const storage::Path path{"/mobile-flock"};
        storage::WorldDirectory dir(fs, path, id, c.rules_id, ns);
        dir.checkpoint_columns(c).value();
        dir.append({40, {}}, true).value();
        c.state.time = 40;
        --*l.entities.back().animal().timers.egg_lay_time;
        dir.checkpoint_columns(c).value();
        auto disk = fs.crashed();
        const auto restored = storage::WorldDirectory(disk, path, id, c.rules_id, ns).recover().value().value();
        require(restored.checkpoint == c && restored.inputs.empty() && restored.notes.empty(), "no rollback or duplicate tick");
        auto& actor = l.entities.back();
        actor.animal().activity.origin = animal::BreedOrigin::walking_born;
        require(!saving_format(c), "cow steering is not a chicken origin");
        actor.animal().activity.origin = animal::BreedOrigin::flock_born;
        actor.animal().timers.egg_lay_time.reset();
        require(!saving_format(c), "no implicit chicken timer");
    }
}

CIRCUIT_TEST("pig profiles keep the independent 79 marker even without movement or a mate") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto origin : {CowOrigin::stationary, CowOrigin::controlled, CowOrigin::born,
                            CowOrigin::walking_flock, CowOrigin::flock_born}) {
            auto c = breeding_pair(game, EntityKind::pig);
            auto& l = c.state.level(ow);
            auto& p = l.entities.front().animal();
            p.activity.origin = origin;
            if (origin == CowOrigin::stationary) p = l.entities.back().animal();
            if (origin == CowOrigin::born || p.activity.walking()) {
                p.no_gravity = false;
                p.injury = {8, 4, 0};
                if (p.activity.walking()) {
                    p.activity.yaw = 180.5F;
                    p.activity.waypoint_code = 6;
                } else {
                    p.activity.cancel();
                    p.timers.age = -1400;
                    p.timers.in_love = 0;
                }
            }
            const auto full = storage::encode_checkpoint(c);
            const auto column = encode_column(l, 55);
            for (const auto* b : {&full, &column})
                require(b->at(11) == std::byte{79} && b->at(15) == std::byte{58} &&
                        b->at(19) == std::byte{55}, "a pig cannot borrow a different species marker");
            require(storage::decode_checkpoint(full) == c && decode_column(column, home, 55) == l,
                    "profile, steering, injury and timers survive");
            for (int marker : {63, 69, 71, 72, 74, 76, 77, 78, 80, 255}) {
                auto bad = column;
                bad[11] = std::byte(marker);
                require(!decode_column(bad, home, 55), "a pig cannot hide under another outer marker");
            }
            auto bad = column;
            bad.erase(bad.begin() + 8, bad.begin() + 12);
            require(!decode_column(bad, home, 55), "pig needs its own marker");
            bad = column;
            bad[15] = std::byte{79};
            require(!decode_column(bad, home, 55), "repeated marker and no 58");
            auto layout = saving_format(c).value();
            layout.pigs = false;
            bool refused = false;
            try { (void)encode_header(c, layout); }
            catch (const std::invalid_argument&) { refused = true; }
            require(refused, "old layout cannot flatten a pig");
            c.rules_id = contracts::player_rules;
            require(!saving_format(c), "stationary and active pigs equally require v15");
            c.rules_id = contracts::portal_rules;
            p.timers.egg_lay_time = 12;
            require(!saving_format(c), "no pig can carry an egg countdown");
            p.timers.egg_lay_time.reset();
            p.activity.origin = CowOrigin::walking_born;
            require(!saving_format(c), "the cattle profile is not a pig profile");
        }
    }
}

CIRCUIT_TEST("pig, walking sheep and avatar travel recover intact without changing earlier column bytes") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = breeding_pair(id, EntityKind::sheep);
        auto& level = c.state.level(ow);
        auto& sheep = level.entities.front().animal();
        sheep.activity.origin = CowOrigin::walking_flock;
        sheep.no_gravity = false;
        auto& player = c.state.players.emplace_back();
        player.player = {123, 456};
        auto& avatar = player.avatar.emplace();
        avatar.dimension = ow;
        avatar.position = {-1.5, -56, .5};
        avatar.portal.cooldown = 5;
        const auto legacy = storage::encode_checkpoint(c);
        const auto previous = encode_column(level, 55);
        const auto add = [&] {
            auto pig = breeding_pair(id, EntityKind::pig).state.level(ow).entities.back();
            pig.id = {c.state.next_entity_id++};
            pig.uuid = {21, pig.id.value};
            level.entities.push_back(pig);
        };
        add();
        const auto wire = storage::encode_checkpoint(c);
        const auto column = encode_column(level, 55);
        require(wire.at(11) == std::byte{79} && wire.at(15) == std::byte{78} &&
                wire.at(19) == std::byte{77} && wire.at(23) == std::byte{71} &&
                column.at(11) == std::byte{79} && column.at(15) == std::byte{78} &&
                column.at(19) == std::byte{71} && decode_column(column, home, 55) == level &&
                storage::decode_checkpoint(wire) == c, "travel stays out of the animal column");
        level.entities.pop_back();
        --c.state.next_entity_id;
        require(storage::encode_checkpoint(c) == legacy && encode_column(level, 55) == previous,
                "old snapshots and columns are byte stable");
        circuit::test::MemoryFilesystem fs;
        const storage::Path path{"/pig-profile"};
        storage::WorldDirectory dir(fs, path, id, c.rules_id, ns);
        dir.checkpoint_columns(c).value();
        dir.append({40, {}}, true).value();
        c.state.time = 40;
        add();
        auto& pig = level.entities.back().animal();
        pig.love_cause = player.player;
        dir.checkpoint_columns(c).value();
        auto disk = fs.crashed();
        const auto restored = storage::WorldDirectory(disk, path, id, c.rules_id, ns).recover().value().value();
        require(restored.checkpoint == c && restored.inputs.empty() && restored.notes.empty(), "the newer generation wins");
    }
}

CIRCUIT_TEST("pig food pursuit survives cold columns and vanishes from the wire when idle") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = breeding_pair(game, EntityKind::pig);
        auto& level = c.state.level(ow);
        auto& p = level.entities.front().animal();
        p.activity.origin = CowOrigin::walking_flock;
        p.activity.cancel();
        p.no_gravity = false;
        p.timers.in_love = 0;
        const auto idle = storage::encode_checkpoint(c);
        const auto column = encode_column(level, 55);
        const auto idle_size = storage::checkpoint_body(c).size();
        require(idle.at(11) == std::byte{79} && column.at(11) == std::byte{79}, "original wire");
        const auto old = saving_format(c).value();
        for (auto f : {FoodFollow{true, 0, 1}, {true, 0, 0}, {false, 99, 0}, {false, 1, 0}}) {
            p.food_follow = f;
            const auto bytes = encode_column(level, 55);
            const auto full = storage::encode_checkpoint(c);
            // The column carries a four-byte marker. The checkpoint
            // compresses its body separately from that marker.
            require(bytes.size() == column.size() + 7 && storage::checkpoint_body(c).size() == idle_size + 3,
                    "a single walking record, no extra bytes for the stationary neighbour");
            for (auto* b : {&full, &bytes}) {
                require(b->at(11) == std::byte{80} && b->at(15) == std::byte{79} &&
                        b->at(19) == std::byte{58} && b->at(23) == std::byte{55}, "explicit marker chain");
            }
            require(decode_column(bytes, home, 55) == level && storage::decode_checkpoint(full) == c,
                    "cold steering and delay preserved");
            auto bad = bytes;
            bad.erase(bad.begin() + 12, bad.begin() + 16);
            require(!decode_column(bad, home, 55), "marker 80 requires pig records");
            bad = bytes;
            bad[15] = std::byte{80};
            require(!decode_column(bad, home, 55), "no repeated marker");
            bool rejected = false;
            try { (void)encode_header(c, old); }
            catch (const std::invalid_argument&) { rejected = true; }
            require(rejected, "cannot strip an active route by choosing an older header");
        }
        p.food_follow = {true, 0, 9};
        const auto routed = encode_column(level, 55);
        p.food_follow = {true, 0, 8};
        const auto shifted = encode_column(level, 55);
        const auto wp = std::mismatch(routed.begin(), routed.end(), shifted.begin(), shifted.end()).first;
        require(wp != routed.end() && wp - routed.begin() >= 2 && *wp == std::byte{9}, "route encoding");
        auto malformed = routed;
        const auto i = static_cast<std::size_t>(wp - routed.begin());
        for (auto bad : {std::array{2, 0, 9}, {1, 0, 10}, {1, 1, 9}, {0, 0, 9}, {0, 100, 0}, {0, 0, 0}}) {
            for (unsigned j = 0; j < 3; ++j) malformed[i - 2 + j] = std::byte(bad[j]);
            require(!decode_column(malformed, home, 55), "invalid or surplus route marker");
        }
        p.food_follow = {};
        require(storage::encode_checkpoint(c) == idle && encode_column(level, 55) == column, "idle bytes unchanged");
        circuit::test::MemoryFilesystem fs;
        const storage::Path path{"/pig-food"};
        storage::WorldDirectory dir(fs, path, game, c.rules_id, ns);
        dir.checkpoint_columns(c).value();
        dir.append({40, {}}, true).value();
        c.state.time = 40;
        p.food_follow.cooldown = 99;
        dir.checkpoint_columns(c).value();
        auto disk = fs.crashed();
        const auto actual = storage::WorldDirectory(disk, path, game, c.rules_id, ns).recover().value().value();
        require(actual.checkpoint == c && actual.notes.empty(), "waiting state wins over idle generation");
        c.rules_id = contracts::player_rules;
        require(!saving_format(c), "v14 has no food route");
    }
}

CIRCUIT_TEST("shared food routes preserve every walking species without changing idle or stationary bytes") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto kind : {EntityKind::cow, EntityKind::sheep, EntityKind::chicken, EntityKind::pig}) {
            auto c = breeding_pair(game, kind);
            auto& level = c.state.level(ow);
            auto& p = level.entities.front().animal();
            p.activity.cancel();
            p.activity.origin = kind == EntityKind::cow ? CowOrigin::mobile : CowOrigin::walking_flock;
            p.no_gravity = false;
            p.timers.in_love = 0;
            const auto full = storage::encode_checkpoint(c);
            const auto idle = encode_column(level, 55);
            const auto old = saving_format(c).value();
            require(!old.food_follow && storage::decode_checkpoint(full) == c, "old snapshot remains inactive");
            const int inner = kind == EntityKind::cow ? 69 : kind == EntityKind::pig ? 79 : 78;
            require(idle.at(11) == std::byte(inner), "independent species marker");
            for (auto follow : {FoodFollow{true, 0, 2}, {false, 57, 0}}) {
                p.food_follow = follow;
                const auto saved = storage::encode_checkpoint(c);
                auto column = encode_column(level, 55);
                require(column.size() == idle.size() + 7 && column.at(11) == std::byte{80} &&
                        column.at(15) == std::byte(inner) && decode_column(column, home, 55) == level &&
                        storage::decode_checkpoint(saved) == c, "only a walker gets the added field group");
                column.erase(column.begin() + 12, column.begin() + 16);
                require(!decode_column(column, home, 55), "food alone cannot authorize a walking profile");
                bool refused = false;
                try { (void)encode_header(c, old); }
                catch (const std::invalid_argument&) { refused = true; }
                require(refused, "never project the new state through an idle layout");
            }
            p.food_follow = {};
            require(encode_column(level, 55) == idle && storage::encode_checkpoint(c) == full,
                    "state drains back to the previous bytes");
            level.entities.back().animal().food_follow.active = true;
            require(!saving_format(c), "stationary actors never get a route");
        }
    }
}

CIRCUIT_TEST("cut white coats require marker 82 and preserve legacy columns when absent") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = breeding_pair(game, EntityKind::sheep);
        auto& level = c.state.level(ow);
        auto& a = level.entities.front().animal();
        auto& b = level.entities.back().animal();
        const auto legacy = storage::encode_checkpoint(c);
        const auto clean = encode_column(level, 55);
        const auto old = saving_format(c).value();
        require(!old.sheared && legacy[11] == std::byte{71} && storage::decode_checkpoint(legacy) == c,
                "existing controlled sheep do not change bytes");
        b.sheared = true;
        const auto cut = storage::encode_checkpoint(c);
        const auto row = encode_column(level, 55);
        require(cut[11] == std::byte{82} && cut[15] == std::byte{71} && cut[19] == std::byte{58} &&
                storage::decode_checkpoint(cut) == c, "stationary and controlled sheep in one world");
        require(row.size() == clean.size() + 6 && row[11] == std::byte{82} && decode_column(row, home, 55) == level,
                "one boolean per sheep in marked columns");
        bool rejected = false;
        try { (void)encode_header(c, old); }
        catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "an old header cannot erase a coat");
        a.sheared = true;
        const auto both = encode_column(level, 55);
        b.sheared = false;
        const auto front = encode_column(level, 55);
        const auto offset = [](const auto& first, const auto& second) {
            return static_cast<std::size_t>(std::mismatch(first.begin(), first.end(), second.begin(), second.end()).first - first.begin());
        };
        const auto i = offset(both, row), j = offset(both, front);
        require(i < j && j < row.size() && row[i] == std::byte{0} && row[j] == std::byte{1}, "two independent fields");
        auto broken = row;
        broken[i] = std::byte{2};
        require(!decode_column(broken, home, 55), "a sheared flag is canonical");
        broken = row;
        broken[j] = std::byte{0};
        require(!decode_column(broken, home, 55), "a marker without any coat change is invalid");
        broken = row;
        broken[15] = std::byte{82};
        require(!decode_column(broken, home, 55), "no repeated marker");
        a.sheared = false;
        require(storage::encode_checkpoint(c) == legacy && encode_column(level, 55) == clean, "absence restores old bytes");

        a = b;
        const auto stationary = storage::encode_checkpoint(c);
        require(stationary[11] == std::byte{58}, "ordinary stationary sheep retain their historical representation");
        circuit::test::MemoryFilesystem fs;
        const storage::Path path{"/sheared"};
        storage::WorldDirectory dir(fs, path, game, c.rules_id, ns);
        dir.checkpoint_columns(c).value();
        dir.append({40, {}}, true).value();
        c.state.time = 40;
        b.sheared = true;
        const auto changed = storage::encode_checkpoint(c);
        require(changed[11] == std::byte{82} && changed[15] == std::byte{58} &&
                storage::decode_checkpoint(changed) == c, "no artificial activity record");
        dir.checkpoint_columns(c).value();
        auto disk = fs.crashed();
        const auto restored = storage::WorldDirectory(disk, path, game, c.rules_id, ns).recover().value().value();
        require(restored.checkpoint == c && restored.notes.empty() && restored.inputs.empty(),
                "recover the actual cold column without generation rollback");
        c.rules_id = contracts::player_rules;
        require(!saving_format(c), "stationary sheared sheep require v15");
        b.sheared = false;
        require(saving_format(c).value().wire() == 58, "legacy stationary sheep remain supported");
    }
}

CIRCUIT_TEST("marker 83 preserves a single grazing clock with and without a coat byte") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = breeding_pair(game, EntityKind::sheep);
        auto& level = c.state.level(ow);
        auto& eater = level.entities.front().animal();
        eater.activity.cancel();
        eater.timers.in_love = 0;
        const auto plain = storage::encode_checkpoint(c);
        const auto normal_column = encode_column(level, 55);
        const auto base = saving_format(c).value();
        require(plain[11] == std::byte{71} && !base.grazing, "legacy active sheep");
        eater.timers.grazing = 39;
        const auto active = storage::encode_checkpoint(c);
        const auto row = encode_column(level, 55);
        require(active[11] == std::byte{83} && active[15] == std::byte{71} &&
                storage::decode_checkpoint(active) == c && decode_column(row, home, 55) == level &&
                row.size() == normal_column.size() + 6, "one byte for each of two sheep plus one marker");
        bool rejected = false;
        try { (void)encode_header(c, base); }
        catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "legacy encoder cannot erase a bite in progress");
        eater.timers.grazing = 1;
        const auto final = encode_column(level, 55);
        const auto i = std::mismatch(row.begin(), row.end(), final.begin(), final.end()).first - row.begin();
        require(i < static_cast<std::ptrdiff_t>(row.size()) && row[i] == std::byte{39} && final[i] == std::byte{1},
                "remaining time stored directly");
        for (auto value : {0, 40, 255}) {
            auto broken = row;
            broken[i] = static_cast<std::byte>(value);
            require(!decode_column(broken, home, 55), "unnecessary or invalid timer");
        }
        auto duplicate = row;
        duplicate[15] = std::byte{83};
        require(!decode_column(duplicate, home, 55), "duplicate marker");
        eater.sheared = true;
        const auto both = storage::encode_checkpoint(c);
        require(both[11] == std::byte{83} && both[15] == std::byte{82} && both[19] == std::byte{71} &&
                storage::decode_checkpoint(both) == c, "independent flags");
        circuit::test::MemoryFilesystem fs;
        const storage::Path path{"/grazing"};
        storage::WorldDirectory dir(fs, path, game, c.rules_id, ns);
        dir.checkpoint_columns(c).value();
        auto disk = fs.crashed();
        const auto recovered = storage::WorldDirectory(disk, path, game, c.rules_id, ns).recover().value().value();
        require(recovered.checkpoint == c && recovered.notes.empty(), "cold column restored");
        eater.sheared = false;
        eater.timers.grazing = 0;
        require(storage::encode_checkpoint(c) == plain && encode_column(level, 55) == normal_column,
                "no clock or coat returns to the original bytes");
    }
}
CIRCUIT_TEST("marker 85 distinguishes a ground impact from the same accumulated void injury") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = snapshot(game);
        auto& level = c.state.level(ow);
        auto& adult = level.entities.front().animal();
        adult.activity.cancel();
        auto& wound = adult.injury;
        wound = {4, 3, 0};
        const auto prior = storage::encode_checkpoint(c);
        const auto old = encode_column(level, 55);
        const auto legacy = saving_format(c).value();
        require(!legacy.landing && old[11] == std::byte{76}, "old column without a source byte");
        wound.landed = true;
        const auto marked = storage::encode_checkpoint(c);
        const auto row = encode_column(level, 55);
        require(marked.at(11) == std::byte{85} && marked.at(15) == std::byte{76} &&
                storage::decode_checkpoint(marked) == c && decode_column(row, home, 55) == level &&
                row.size() == old.size() + 5, "one strict flag for the only injury record");
        bool rejected{};
        try { (void)encode_header(c, legacy); }
        catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "no stale encoder may silently forget an impact");
        const std::array bytes{std::byte{4}, std::byte{3}, std::byte{}, std::byte{1}};
        const auto found = std::ranges::search(row, bytes);
        require(!found.empty(), "damage, hurt time, death time and impact flag");
        for (auto value : {0, 2, 255}) {
            auto broken = row;
            broken[found.begin() - row.begin() + 3] = static_cast<std::byte>(value);
            require(!decode_column(broken, home, 55), "no redundant markers or noncanonical booleans");
        }
        auto duplicate = row;
        duplicate[15] = std::byte{85};
        require(!decode_column(duplicate, home, 55), "an impact may have only one marker");
        auto hidden = row;
        hidden.erase(hidden.begin() + 8, hidden.begin() + 12);
        require(!decode_column(hidden, home, 55), "unannounced impact bytes");
        wound.landed = false;
        require(storage::encode_checkpoint(c) == prior && encode_column(level, 55) == old,
                "preserve the exact older bytes");
        auto unsupported = legacy;
        unsupported.walking_injuries = false;
        unsupported.landing = true;
        require(!unsupported.valid(), "no landing marker without an injury layout");
    }
}

CIRCUIT_TEST("a fatal landing survives a cold checkpoint at death time zero") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto kind : {EntityKind::cow, EntityKind::sheep, EntityKind::pig}) {
        auto c = kind == EntityKind::cow ? snapshot(game) : breeding_pair(game, kind);
        auto& l = c.state.level(ow);
        auto& subject = l.entities.front().animal();
        subject.activity.cancel();
        subject.activity.origin = kind == EntityKind::cow ? CowOrigin::mobile : CowOrigin::walking_flock;
        subject.no_gravity = false;
        subject.injury = {static_cast<std::uint8_t>(AnimalInjury::maximum(kind)), 10, 0, true};
        const auto bytes = storage::encode_checkpoint(c);
        require(bytes[11] == std::byte{85} && storage::decode_checkpoint(bytes) == c &&
                decode_column(encode_column(l, 55), home, 55) == l, "an impact precedes the first death turn");
        circuit::test::MemoryFilesystem fs;
        const storage::Path path{"/impact"};
        storage::WorldDirectory writer(fs, path, game, c.rules_id, ns);
        writer.checkpoint_columns(c).value();
        auto disk = fs.crashed();
        const auto restored = storage::WorldDirectory(disk, path, game, c.rules_id, ns).recover().value().value();
        require(restored.checkpoint == c && restored.notes.empty(), "no fallback or countdown advance");
        c.rules_id = contracts::player_rules;
        require(!saving_format(c), "a landing requires the v15 world rules");
    }
}

CIRCUIT_TEST("marker 86 preserves a natural adult even in a cold column containing an explicit animal") {
    for (auto game : {"java-1.21.4", "java-1.21.8"})
        for (auto kind : {EntityKind::cow, EntityKind::pig, EntityKind::chicken, EntityKind::sheep}) {
            const bool cow = kind == EntityKind::cow;
            auto c = cow ? snapshot(game) : breeding_pair(game, kind);
            auto& level = c.state.level(ow);
            auto& actor = level.entities.front().animal();
            actor.no_gravity = false;
            actor.activity.origin = cow ? CowOrigin::mobile : CowOrigin::walking_flock;
            const auto active = actor.activity.origin;
            const auto prior = storage::encode_checkpoint(c);
            const auto old = encode_column(level, 55);
            const auto plain = saving_format(c).value();
            require(!plain.wild, "no new marker for commanded animals");
            actor.activity.origin = cow ? CowOrigin::wild_cow : CowOrigin::wild_flock;
            const auto marked = storage::encode_checkpoint(c);
            const auto row = encode_column(level, 55);
            require(marked.at(11) == std::byte{86} && row.at(11) == std::byte{86} && row.size() == old.size() + 4 &&
                    storage::decode_checkpoint(marked) == c && decode_column(row, home, 55) == level,
                    "the origin fits the existing activity byte");
            auto hidden = row;
            hidden.erase(hidden.begin() + 8, hidden.begin() + 12);
            require(!decode_column(hidden, home, 55), "an old layout cannot carry a natural adult");
            std::size_t differences{};
            for (std::size_t i = 12; i < old.size(); ++i) {
                if (old[i] == hidden[i]) continue;
                require(old[i] == static_cast<std::byte>(active) &&
                        hidden[i] == static_cast<std::byte>(actor.activity.origin), "only the origin changed");
                auto broken = row;
                broken[i + 4] = old[i];
                require(!decode_column(broken, home, 55), "superfluous marker");
                broken[i + 4] = cow ? std::byte{8} : std::byte{7};
                require(!decode_column(broken, home, 55), "foreign natural species");
                ++differences;
            }
            require(differences == 1, "one natural actor");
            bool denied{};
            try { (void)encode_header(c, plain); } catch (const std::invalid_argument&) { denied = true; }
            require(denied, "no stale encoder");
            circuit::test::MemoryFilesystem fs;
            const storage::Path path{"/herd"};
            storage::WorldDirectory writer(fs, path, game, c.rules_id, ns);
            writer.checkpoint_columns(c).value();
            writer.append({40, {}}, true).value();
            auto image = fs.crashed();
            const auto recovered = storage::WorldDirectory(image, path, game, c.rules_id, ns).recover().value().value();
            require(recovered.checkpoint == c && recovered.inputs == std::vector<contracts::TickInput>{{40, {}}} &&
                    recovered.notes.empty(), "cold identity and roll-forward history");
            actor.activity.origin = active;
            require(storage::encode_checkpoint(c) == prior && encode_column(level, 55) == old,
                    "an unchanged commanded group retains its bytes");
        }
}

CIRCUIT_TEST("marker 87 isolates configured spawners and reconstructs cold clocks without ambient generation") {
    constexpr BlockPos pos{-2, -59, 6};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = snapshot(game);
        auto& level = c.state.level(ow);
        level.entities.clear();
        level.next_block_entity_order = 1;
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(game, contracts::portal_rules);
        const auto id = registry::find_block(bundle.schema.content_release, "spawner").value();
        const auto raw = BlockState::registered(registry::block(id).default_state).raw();
        level.blocks.emplace_back(pos, raw);
        auto& be = level.block_entities.emplace_back(pos, BlockEntity{}).second;
        be.kind = BlockType::other;
        const auto prior = encode_column(level, 55);
        const auto legacy = storage::encode_checkpoint(c);
        const auto old = saving_format(c).value();
        be.spawner = contracts::PassiveSpawner{contracts::AnimalSpecies::cow, 1, 200, 200, 4, 6, 16, 4};
        const auto row = encode_column(level, 55);
        const auto wire = storage::encode_checkpoint(c);
        auto payload = level;
        payload.next_block_entity_order = 0; // The next order belongs to the generation header.
        require(row.at(11) == std::byte{87} && row.at(15) == std::byte{55} &&
                wire.at(11) == std::byte{87} && storage::decode_checkpoint(wire) == c &&
                decode_column(row, home, 55) == payload, "one complete configuration");
        bool stale{};
        try { (void)encode_header(c, old); } catch (const std::invalid_argument&) { stale = true; }
        require(stale, "no stale checkpoint layout");
        auto hidden = row;
        hidden.erase(hidden.begin() + 8, hidden.begin() + 12);
        require(!decode_column(hidden, home, 55), "hidden configuration");
        auto twice = row;
        twice.insert(twice.begin() + 8, row.begin() + 8, row.begin() + 12);
        require(!decode_column(twice, home, 55), "no duplicate marker");
        const std::array signature{std::byte{2}, std::byte{0}, std::byte{1}, std::byte{0}, std::byte{200},
                                   std::byte{0}, std::byte{200}, std::byte{0}, std::byte{4}, std::byte{0},
                                   std::byte{6}, std::byte{0}, std::byte{16}, std::byte{0}, std::byte{4}};
        const auto field = std::ranges::search(row, signature);
        require(!field.empty(), "spawner wire order");
        const auto offset = static_cast<std::size_t>(field.begin() - row.begin());
        for (auto index : {0u, 3u, 7u, 9u, 11u, 13u}) {
            auto bad = row;
            bad[offset + index] = std::byte{255};
            require(!decode_column(bad, home, 55), "non-canonical spawner record");
        }
        circuit::test::MemoryFilesystem fs;
        const storage::Path root{"/spawner"};
        storage::WorldDirectory writer(fs, root, game, c.rules_id, ns);

        writer.checkpoint_columns(c).value();
        const contracts::TickInput tick{40, {{3, contracts::SetBlock{pos, raw, std::nullopt, true, be.spawner}}}};
        writer.append(tick, true).value();
        auto image = fs.crashed();
        const auto recovered = storage::WorldDirectory(image, root, game, c.rules_id, ns).recover().value().value();
        require(recovered.checkpoint == c && recovered.inputs == std::vector{tick}, "exact clock and set command");
        const auto reject = [&](auto edit) {
            auto bad = c;
            edit(bad.state.level(ow));
            require(!saving_format(bad), "invalid cage, host or order");
        };
        reject([](auto& l) { l.blocks.clear(); });
        reject([](auto& l) { l.blocks.front().second = blocks::stone().raw(); });
        reject([](auto& l) { l.blocks.push_back(l.blocks.front()); });
        reject([](auto& l) { l.block_entities.emplace_back(BlockPos{-3, -59, 6}, BlockEntity{}); });
        reject([](auto& l) { l.next_block_entity_order = 0; });
        reject([](auto& l) { l.block_entities[0].second.spawner->delay = -2; });
        reject([](auto& l) { l.block_entities[0].second.signal = 1; });
        reject([](auto& l) { l.chunks.clear(); });
        auto old_rules = c;
        old_rules.rules_id = contracts::player_rules;
        require(!saving_format(old_rules), "no activation in old worlds");
        be.spawner.reset();

        require(storage::encode_checkpoint(c) == legacy && encode_column(level, 55) == prior, "opaque profile unchanged");
    }
}

CIRCUIT_TEST("configured spawners in every dimension survive columns and the world directory") {
    constexpr BlockPos pos{-2, 70, 6};
    using contracts::AnimalSpecies;
    using contracts::PassiveSpawner;
    using contracts::SpawnerMob;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (const auto dimension : contracts::level_order) {
        storage::Checkpoint c{game, std::string(contracts::portal_rules), 41, {}, {}};
        constexpr circuit::entity::Uuid ns{14, 55};
        c.state.entity_namespace = ns;
        c.state.time = 39;
        c.state.next_entity_id = 1;
        auto& level = c.state.level(dimension);
        level.chunks.push_back({home.pos, 1, circuit::gameplay::ChunkLevel::unloaded, 34, 34});
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(game, contracts::portal_rules);
        const auto block = registry::find_block(bundle.schema.content_release, "spawner").value();
        level.blocks.emplace_back(pos, BlockState::registered(registry::block(block).default_state).raw());
        auto& box = level.block_entities.emplace_back(pos, BlockEntity{}).second;
        box.kind = BlockType::other;
        level.next_block_entity_order = 1;
        for (auto mob : {SpawnerMob{}, SpawnerMob::blaze, SpawnerMob::zombie, SpawnerMob::cave_spider}) {
            box.spawner = PassiveSpawner{mob == SpawnerMob{} ? AnimalSpecies::cow : AnimalSpecies{}, 1273, 256, 720, 5, 7, 12, 3};
            box.spawner->mob = mob;
            const contracts::ChunkKey key{dimension, home.pos};
            auto payload = level;
            payload.next_block_entity_order = 0;
            require(decode_column(encode_column(level, 55), key, 55) == payload, "column row");
            require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c, "whole checkpoint");
            circuit::test::MemoryFilesystem fs;
            const storage::Path root{"/cages"};
            storage::WorldDirectory(fs, root, game, c.rules_id, ns).checkpoint_columns(c).value();
            auto image = fs.crashed();
            const auto back = storage::WorldDirectory(image, root, game, c.rules_id, ns).recover().value().value();
            require(back.checkpoint == c, "saved world");
        }
        c.rules_id = contracts::player_rules;
        bool written = true;
        try { (void)storage::encode_checkpoint(c); } catch (const std::invalid_argument&) { written = false; }
        require(!written, "earlier rules still refuse a configured spawner");
    }
}

CIRCUIT_TEST("spawner marker 152 requires a new target and preserves mixed columns and passive bytes") {
    constexpr BlockPos pos{-2, -59, 6};
    constexpr BlockPos second{-1, -59, 6};
    using contracts::AnimalSpecies;
    using contracts::PassiveSpawner;
    using contracts::SpawnerMob;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = snapshot(game);
        auto& level = c.state.level(ow);
        level.entities.clear();
        level.next_block_entity_order = 1;
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(game, contracts::portal_rules);
        const auto block = registry::find_block(bundle.schema.content_release, "spawner").value();
        const auto raw = BlockState::registered(registry::block(block).default_state).raw();
        level.blocks.emplace_back(pos, raw);
        BlockEntity entry;
        entry.kind = BlockType::other;
        entry.spawner = PassiveSpawner{AnimalSpecies::cow, 1273, 256, 720, 5, 7, 12, 3};
        level.block_entities.emplace_back(pos, entry);
        const auto passive = encode_column(level, 55);
        const auto old = storage::encode_checkpoint(c);
        require(passive.at(11) == std::byte{87} && old.at(11) == std::byte{87}, "no extra marker for a cow");
        const std::array signature{std::byte{2}, std::byte{4}, std::byte{249}, std::byte{1}, std::byte{0},
            std::byte{2}, std::byte{208}, std::byte{0}, std::byte{5}, std::byte{0}, std::byte{7}, std::byte{0},
            std::byte{12}, std::byte{0}, std::byte{3}};
        const auto marker = std::array{std::byte{0}, std::byte{0}, std::byte{0}, std::byte{152}};
        const auto with_marker = [&](auto bytes, unsigned code) {
            const auto field = std::ranges::search(bytes, signature);
            require(!field.empty(), "old seven-short payload");
            *field.begin() = static_cast<std::byte>(code);
            bytes.insert(bytes.begin() + 8, marker.begin(), marker.end());
            return bytes;
        };
        // Column rows contain the raw profile. Whole checkpoints compress
        // the body and cover the entire envelope with a digest.
        const auto body = storage::checkpoint_body(c);
        const auto prefix = old.size() - 32 - circuit::protocol::deflate_bytes(body, 1).size() - 8;
        const auto checkpoint = [&](unsigned code) {
            auto changed = body;
            const auto field = std::ranges::search(changed, signature);
            require(!field.empty(), "old checkpoint body has the same seven-short profile");
            *field.begin() = static_cast<std::byte>(code);
            const auto packed = circuit::protocol::deflate_bytes(changed, 1);
            auto sealed = circuit::protocol::Writer().raw(std::span(old).first(8)).raw(marker)
                .raw(std::span(old).subspan(8, prefix - 8)).i64(static_cast<std::int64_t>(packed.size())).raw(packed).take();
            const auto hex = storage::sha256_hex(sealed);
            for (std::size_t i = 0; i < 32; ++i)
                sealed.push_back(static_cast<std::byte>(std::stoi(hex.substr(2 * i, 2), nullptr, 16)));
            return sealed;
        };
        for (unsigned code = 5; code <= 16; ++code) {
            auto& target = *level.block_entities.front().second.spawner;
            target.species = {};
            target.mob = static_cast<SpawnerMob>(code);
            const auto row = encode_column(level, 55);
            const auto wire = storage::encode_checkpoint(c);
            auto payload = level;
            payload.next_block_entity_order = 0;
            require(row == with_marker(passive, code) && decode_column(row, home, 55) == payload,
                    "only the outer marker and target byte change");
            require(wire == checkpoint(code) && storage::decode_checkpoint(wire) == c,
                    "full checkpoint and column agree on the clock and target");
            auto hidden = row;
            hidden.erase(hidden.begin() + 8, hidden.begin() + 12);
            require(!decode_column(hidden, home, 55), "a mob may not use marker 87 alone");
        }
        for (unsigned bad : {0u, 2u, 17u, 18u, 19u, 20u, 21u, 22u, 23u, 24u, 25u, 26u, 255u})
            require(!decode_column(with_marker(passive, bad), home, 55) &&
                    !storage::decode_checkpoint(checkpoint(bad)), "no unused marker or unknown target");
        auto missing = encode_column(level, 55);
        missing.erase(missing.begin() + 12, missing.begin() + 16);
        require(!decode_column(missing, home, 55), "marker 152 cannot replace 87");
        auto older = c;
        older.rules_id = contracts::player_rules;
        require(!saving_format(older), "v14 cannot receive a v15 cage");
        auto duplicate = encode_column(level, 55);
        duplicate.insert(duplicate.begin() + 8, marker.begin(), marker.end());
        require(!decode_column(duplicate, home, 55), "duplicate marker");
        // A spider profile needs both discriminators even in an empty cage.
        const std::array spiders{std::byte{}, std::byte{}, std::byte{}, std::byte{155}};
        for (auto mob : {SpawnerMob::spider, SpawnerMob::cave_spider}) {
            level.block_entities.front().second.spawner->mob = mob;
            auto expected = with_marker(passive, static_cast<unsigned>(mob));
            expected.insert(expected.begin() + 8, spiders.begin(), spiders.end());
            const auto row = encode_column(level, 55);
            auto payload = level;
            payload.next_block_entity_order = 0;
            require(row == expected && decode_column(row, home, 55) == payload,
                    "checkpoint marker 155 wraps 152 for a spider cage without a live spider");
            require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c,
                    "whole snapshot preserves the target");
            auto lost = row;
            lost.erase(lost.begin() + 12, lost.begin() + 16);
            require(!decode_column(lost, home, 55), "spider marker cannot replace the mob marker");
        }
        for (const auto mob : {SpawnerMob::silverfish, SpawnerMob::iron_golem, SpawnerMob::slime,
                               SpawnerMob::magma_cube, SpawnerMob::husk, SpawnerMob::wither_skeleton,
                               SpawnerMob::enderman, SpawnerMob::blaze, SpawnerMob::ghast,
                               SpawnerMob::witch, SpawnerMob::cat, SpawnerMob::villager,
                           SpawnerMob::zombie_villager, SpawnerMob::breeze,
                           SpawnerMob::horse, SpawnerMob::armor_stand, SpawnerMob::camel,
                           SpawnerMob::allay, SpawnerMob::hoglin, SpawnerMob::piglin,
                           SpawnerMob::piglin_brute, SpawnerMob::zoglin, SpawnerMob::strider,
                           SpawnerMob::donkey, SpawnerMob::mule, SpawnerMob::skeleton_horse,
                           SpawnerMob::zombie_horse, SpawnerMob::llama, SpawnerMob::trader_llama}) {
            level.block_entities.front().second.spawner->mob = mob;
            const auto tag = mob == SpawnerMob::silverfish ? std::byte{160} :
                             mob == SpawnerMob::enderman ? std::byte{173} :
                             mob == SpawnerMob::blaze ? std::byte{184} :
                             mob == SpawnerMob::ghast ? std::byte{185} :
                             mob == SpawnerMob::witch ? std::byte{193} :
                             mob == SpawnerMob::cat ? std::byte{194} :
                             mob == SpawnerMob::villager ? std::byte{196} :
                             mob == SpawnerMob::zombie_villager ? std::byte{197} :
                             mob == SpawnerMob::horse ? std::byte{212} :
                             mob == SpawnerMob::armor_stand ? std::byte{213} :
                             mob == SpawnerMob::camel ? std::byte{214} :
                             mob == SpawnerMob::allay ? std::byte{215} :
                             mob == SpawnerMob::hoglin ? std::byte{216} :
                             mob == SpawnerMob::piglin ? std::byte{217} :
                             mob == SpawnerMob::piglin_brute ? std::byte{218} :
                             mob == SpawnerMob::strider ? std::byte{226} :
                             mob == SpawnerMob::donkey ? std::byte{227} :
                             mob == SpawnerMob::mule ? std::byte{228} :
                             mob == SpawnerMob::skeleton_horse ? std::byte{229} :
                             mob == SpawnerMob::zombie_horse ? std::byte{230} :
                             mob == SpawnerMob::llama ? std::byte{231} :
                             mob == SpawnerMob::trader_llama ? std::byte{232} :
                             mob == SpawnerMob::zoglin ? std::byte{223} :
                             mob == SpawnerMob::breeze ? std::byte{199} :
                             mob == SpawnerMob::iron_golem ? std::byte{161} :
                             mob == SpawnerMob::slime || mob == SpawnerMob::magma_cube ?
                             std::byte{166} : std::byte{169};
            auto expected = with_marker(passive, static_cast<unsigned>(mob));
            expected.insert(expected.begin() + 8, {std::byte{}, std::byte{}, std::byte{}, tag});
            auto payload = level;
            payload.next_block_entity_order = 0;
            require(encode_column(level, 55) == expected && decode_column(expected, home, 55) == payload,
                    "a configured but empty cage still needs the matching species marker");
            require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c,
                    "whole checkpoint keeps the empty ground mob cage");
            expected[11] = tag == std::byte{160} ? std::byte{161} : std::byte{160};
            require(!decode_column(expected, home, 55), "the other species marker cannot grant this code");
        }
        level.block_entities.front().second.spawner->mob = SpawnerMob::cave_spider;
        level.blocks.emplace_back(second, raw);
        entry.order = level.next_block_entity_order++;
        level.block_entities.emplace_back(second, entry);
        circuit::test::MemoryFilesystem fs;
        const storage::Path root{"/mob_cages"};
        storage::WorldDirectory writer(fs, root, game, c.rules_id, ns);
        writer.checkpoint_columns(c).value();
        const contracts::TickInput tick{40, {{3, contracts::SetBlock{pos, raw, std::nullopt, true,
                                                          level.block_entities.front().second.spawner}}}};
        writer.append(tick, true).value();
        auto image = fs.crashed();
        const auto restored = storage::WorldDirectory(image, root, game, c.rules_id, ns).recover().value().value();
        require(restored.checkpoint == c && restored.inputs == std::vector{tick}, "mixed column and pending command");
        level.next_block_entity_order = 1;
        level.blocks.pop_back();
        level.block_entities.pop_back();
        level.block_entities.front().second.spawner = entry.spawner;
        require(encode_column(level, 55) == passive && storage::encode_checkpoint(c) == old,
                "the last mob leaving the profile restores the original bytes");
    }
}

CIRCUIT_TEST("marker 87 preserves spawner adults after the host is gone and composes with ambient groups") {
    for (auto game : {"java-1.21.4", "java-1.21.8"})
        for (auto kind : {EntityKind::cow, EntityKind::pig, EntityKind::sheep, EntityKind::chicken}) {
            const bool cow = kind == EntityKind::cow;
            auto c = cow ? snapshot(game) : breeding_pair(game, kind);
            auto& level = c.state.level(ow);
            auto& a = level.entities[0].animal();
            a.no_gravity = false;
            a.activity.origin = cow ? CowOrigin::cage_cow : CowOrigin::cage_flock;
            const auto row = encode_column(level, 55);
            require(row.at(11) == std::byte{87} && row.at(15) != std::byte{86} &&
                    decode_column(row, home, 55) == level, "spawner-specific origin");
            auto wrongly_tagged = row;
            wrongly_tagged[11] = std::byte{86};
            require(!decode_column(wrongly_tagged, home, 55), "not an ambient adult");
            auto& second = level.entities.back().animal();
            second.no_gravity = second.timers.no_ai = false;
            second.activity.origin = cow ? CowOrigin::wild_cow : CowOrigin::wild_flock;
            const auto both = storage::encode_checkpoint(c);
            require(both.at(11) == std::byte{87} && both.at(15) == std::byte{86} &&
                    storage::decode_checkpoint(both) == c, "one of each origin");
        }
}
CIRCUIT_TEST("a fatal arrow wound survives a cold checkpoint without the spent projectile") {
    for (auto game : {"java-1.21.4", "java-1.21.8"})
        for (auto kind : {EntityKind::cow, EntityKind::sheep, EntityKind::pig, EntityKind::chicken}) {
            auto c = kind == EntityKind::cow ? snapshot(game) : breeding_pair(game, kind);
            auto& l = c.state.level(ow);
            auto& subject = l.entities.front().animal();
            subject.activity.cancel();
            subject.activity.origin = kind == EntityKind::cow ? CowOrigin::mobile : CowOrigin::walking_flock;
            subject.no_gravity = false;
            const auto prior = storage::encode_checkpoint(c);
            const auto legacy = saving_format(c).value();
            const auto hp = static_cast<std::uint8_t>(AnimalInjury::maximum(kind));
            subject.injury = {hp, 10, 0, false, 3};
            const auto bytes = storage::encode_checkpoint(c);
            const auto row = encode_column(l, 55);
            require(bytes.at(11) == std::byte{91} && bytes.at(15) != std::byte{90} &&
                    storage::decode_checkpoint(bytes) == c && decode_column(row, home, 55) == l,
                    "the wound outlives the shot");
            bool rejected{};
            try { (void)encode_header(c, legacy); }
            catch (const std::invalid_argument&) { rejected = true; }
            require(rejected, "an old writer cannot discard the source");
            const std::array fields{static_cast<std::byte>(hp), std::byte{10}, std::byte{}, std::byte{3}};
            const auto found = std::ranges::search(row, fields);
            require(!found.empty(), "the effective damage follows the death clock");
            for (auto value : {0, 11, 131, 255}) {
                auto broken = row;
                broken[found.begin() - row.begin() + 3] = static_cast<std::byte>(value);
                require(!decode_column(broken, home, 55), "validate the full byte before narrowing");
            }
            auto hidden = row;
            hidden.erase(hidden.begin() + 8, hidden.begin() + 12);
            require(!decode_column(hidden, home, 55), "unmarked wound");
            circuit::test::MemoryFilesystem fs;
            const storage::Path path{"/arrow"};
            storage::WorldDirectory writer(fs, path, game, c.rules_id, ns);
            writer.checkpoint_columns(c).value();
            auto disk = fs.crashed();
            const auto restored = storage::WorldDirectory(disk, path, game, c.rules_id, ns).recover().value().value();
            require(restored.checkpoint == c && restored.notes.empty(), "unticked death and identity survive recovery");
            subject.injury = {};
            require(storage::encode_checkpoint(c) == prior, "absence restores the exact previous encoding");
        }
}

CIRCUIT_TEST("an arrow wound can coexist with another shot and a separate landing wound") {
    auto c = snapshot("java-1.21.4");
    auto& l = c.state.level(ow);
    auto& a = l.entities.front().animal();
    a.activity.cancel();
    a.injury = {2, 10, 0, false, 2};
    auto& other = l.entities.back().animal();
    other.timers.no_ai = other.no_gravity = false;
    other.activity.origin = CowOrigin::mobile;
    other.injury = {2, 6, 0, true};
    auto& arrow = l.entities.emplace_back(EntityKind::arrow);
    arrow.id = {c.state.next_entity_id++};
    arrow.uuid = {8, arrow.id.value};
    arrow.position = {-2, -55, 0.5};
    arrow.arrow().shot = PlayerArrow{{1, 2}};
    const auto bytes = storage::encode_checkpoint(c);
    require(bytes.at(11) == std::byte{91} && bytes.at(15) == std::byte{90} && bytes.at(19) == std::byte{85} &&
            storage::decode_checkpoint(bytes) == c && decode_column(encode_column(l, 55), home, 55) == l,
            "independent sources, one body");
    c.rules_id = contracts::player_rules;
    require(!saving_format(c), "a v14 world cannot hold this history");
}

CIRCUIT_TEST("arrow fire survives a cold column independently of the last source of injury") {
    for (auto game : {"java-1.21.4", "java-1.21.8"})
        for (auto kind : {EntityKind::cow, EntityKind::sheep, EntityKind::pig, EntityKind::chicken}) {
            auto c = kind == EntityKind::cow ? snapshot(game) : breeding_pair(game, kind);
            auto& l = c.state.level(ow);
            auto& subject = l.entities.front().animal();
            subject.activity.cancel();
            subject.activity.origin = kind == EntityKind::cow ? CowOrigin::mobile : CowOrigin::walking_flock;
            subject.no_gravity = false;
            subject.injury = {3, 10, 0, false, 3};
            const auto prior = storage::encode_checkpoint(c);
            const auto legacy = saving_format(c).value();
            subject.timers.arrow_fire = 100;
            const auto bytes = storage::encode_checkpoint(c);
            const auto row = encode_column(l, 55);
            require(bytes.at(11) == std::byte{92} && bytes.at(15) == std::byte{91} &&
                    storage::decode_checkpoint(bytes) == c && decode_column(row, home, 55) == l,
                    "independent of the arrow record");
            bool rejected{};
            try { (void)encode_header(c, legacy); }
            catch (const std::invalid_argument&) { rejected = true; }
            require(rejected, "an old writer cannot omit an active timer");
            const std::array fields{std::byte{3}, std::byte{10}, std::byte{}, std::byte{3}, std::byte{100}};
            const auto found = std::ranges::search(row, fields);
            require(!found.empty(), "timer follows the loss");
            for (auto value : {0, 101, 228, 255}) {
                auto broken = row;
                broken[found.begin() - row.begin() + 4] = static_cast<std::byte>(value);
                require(!decode_column(broken, home, 55), "unnecessary marker or out of range");
            }
            auto hidden = row;
            hidden.erase(hidden.begin() + 8, hidden.begin() + 12);
            require(!decode_column(hidden, home, 55), "unmarked timer");
            circuit::test::MemoryFilesystem fs;
            const storage::Path path{"/burn"};
            storage::WorldDirectory writer(fs, path, game, c.rules_id, ns);
            writer.checkpoint_columns(c).value();
            auto disk = fs.crashed();
            const auto restored = storage::WorldDirectory(disk, path, game, c.rules_id, ns).recover().value().value();
            require(restored.checkpoint == c && restored.notes.empty(), "opening burn clock survives recovery");
            subject.timers.arrow_fire = 0;
            require(storage::encode_checkpoint(c) == prior, "the final timer restores the exact previous encoding");
            if (kind != EntityKind::chicken) {
                subject.timers.arrow_fire = 1;
                subject.injury = {3, 10, 0, true};
                const auto landing = storage::encode_checkpoint(c);
                require(landing.at(11) == std::byte{92} && landing.at(15) == std::byte{85} &&
                        storage::decode_checkpoint(landing) == c, "a landing can replace the last arrow wound");
                c.rules_id = contracts::player_rules;
                require(!saving_format(c), "v14 cannot represent this state");
            }
        }
}

CIRCUIT_TEST("fixed animal wounds round trip with or without walking records in the same column") {
    for (auto game : {"java-1.21.4", "java-1.21.8"})
        for (auto kind : {EntityKind::cow, EntityKind::sheep, EntityKind::pig, EntityKind::chicken})
            for (bool stationary : {false, true}) {
                auto c = breeding_pair(game, kind);
                auto& l = c.state.level(ow);
                auto& actor = l.entities.front();
                auto& p = actor.animal();
                p.activity.cancel();
                p.timers.in_love = 0;
                if (stationary) {
                    p.activity = {};
                    p.timers.no_ai = true;
                    p.timers.age = -400;
                }
                const auto prior = storage::encode_checkpoint(c);
                const auto old = saving_format(c).value();
                actor.velocity = {0.4f, 0.1, 0};
                p.injury = {3, 8, 0, false, 3};
                p.timers.arrow_fire = 98;
                const auto bytes = storage::encode_checkpoint(c);
                const auto row = encode_column(l, 55);
                require(bytes.at(11) == std::byte{94} && bytes.at(15) == std::byte{92} &&
                        bytes.at(19) == std::byte{91} && storage::decode_checkpoint(bytes) == c &&
                        decode_column(row, home, 55) == l, "two fixed records, one wounded");
                bool rejected{};
                try { (void)encode_header(c, old); }
                catch (const std::invalid_argument&) { rejected = true; }
                require(rejected, "no silent downgrade");
                const std::array fields{std::byte{3}, std::byte{8}, std::byte{}, std::byte{3}, std::byte{98}};
                const auto found = std::ranges::search(row, fields);
                require(!found.empty(), "fixed record layout");
                for (auto [offset, value] : {std::pair{0, 0}, {1, 11}, {2, 22}, {3, 0}, {3, 129}, {4, 101}}) {
                    auto broken = row;
                    broken[found.begin() - row.begin() + offset] = static_cast<std::byte>(value);
                    require(!decode_column(broken, home, 55), "invalid fixed wound");
                }
                auto hidden = row;
                hidden.erase(hidden.begin() + 8, hidden.begin() + 12);
                require(!decode_column(hidden, home, 55), "missing marker");
                auto untagged = row;
                untagged.at(16) = std::byte{90};
                require(!decode_column(untagged, home, 55), "marker 91 is required");
                circuit::test::MemoryFilesystem fs;
                const storage::Path path{"/fixed"};
                storage::WorldDirectory writer(fs, path, game, c.rules_id, ns);
                writer.checkpoint_columns(c).value();
                auto disk = fs.crashed();
                const auto restored = storage::WorldDirectory(disk, path, game, c.rules_id, ns).recover().value().value();
                require(restored.checkpoint == c && restored.notes.empty(), "cold injury and velocity");
                p.injury = {};
                p.timers.arrow_fire = 0;
                actor.velocity = {};
                require(storage::encode_checkpoint(c) == prior, "old profile restored exactly");
                p.injury = {3, 10, 0, false, 3};
                auto& other = l.entities.back().animal();
                other.no_gravity = other.timers.no_ai = false;
                other.activity.origin = kind == EntityKind::cow ? CowOrigin::mobile : CowOrigin::walking_flock;
                if (kind != EntityKind::chicken) other.injury = {2, 10, 0, true};
                const auto mixed = storage::encode_checkpoint(c);
                require(mixed.at(11) == std::byte{94} && mixed.at(15) == std::byte{91} &&
                        storage::decode_checkpoint(mixed) == c && decode_column(encode_column(l, 55), home, 55) == l,
                        "landing flags remain exclusive to mobile and born records");
                c.rules_id = contracts::player_rules;
                require(!saving_format(c), "reject legacy rules");
            }
}

CIRCUIT_TEST("only marked recovery permits full health during a retained landing cooldown") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = breeding_pair(game, EntityKind::cow);
        auto& l = c.state.level(ow);
        auto& p = l.entities.front().animal();
        p.no_gravity = p.timers.no_ai = false;
        p.activity.origin = CowOrigin::mobile;
        p.activity.cancel();
        p.injury = {1, 6, 0, true};
        const auto old = encode_column(l, 55);
        p.injury = {0, 6, 0, true};
        require(!saving_format(c), "historic landing marker cannot encode zero loss");
        p.injury.recovered = true;
        const auto bytes = storage::encode_checkpoint(c);
        const auto row = encode_column(l, 55);
        require(bytes.at(11) == std::byte{95} && bytes.at(15) == std::byte{85} &&
                storage::decode_checkpoint(bytes) == c && decode_column(row, home, 55) == l,
                "recovered landing without a retained arrow loss");
        p.injury.damage = 1;
        require(!saving_format(c), "nonzero damage conflicts with a fully healed landing");
        p.injury.recovered = false;
        require(encode_column(l, 55) == old, "historic landing bytes unchanged");
    }
}

CIRCUIT_TEST("animal effects and residual arrow loss survive the two player formats and cold columns") {
    for (auto game : {"java-1.21.4", "java-1.21.8"})
        for (auto kind : {EntityKind::cow, EntityKind::sheep, EntityKind::pig, EntityKind::chicken}) {
            auto c = breeding_pair(game, kind);
            auto& l = c.state.level(ow);
            auto& actor = l.entities.front();
            auto& p = actor.animal();
            p.activity.cancel();
            p.timers.in_love = 0;
            p.injury = {2, 10, 0, false, 2};
            const auto prior = storage::encode_checkpoint(c);
            const auto plain = encode_column(l, 55);
            const auto old = saving_format(c).value();
            require(actor.set_animal_effects({{2, {{1, 91}, {0, 111, true, false, false}}}}), "dual level");
            const auto bytes = storage::encode_checkpoint(c);
            const auto row = encode_column(l, 55);
            require(bytes.at(11) == std::byte{95} && bytes.at(15) == std::byte{94} &&
                    storage::decode_checkpoint(bytes) == c && decode_column(row, home, 55) == l,
                    "a second uneffected animal in the layout");
            bool refused{};
            try { (void)encode_header(c, old); }
            catch (const std::invalid_argument&) { refused = true; }
            require(refused, "cannot downgrade");
            const std::array fields{std::byte{2}, std::byte{10}, std::byte{}, std::byte{2},
                                    std::byte{}, std::byte{1}, std::byte{2}, std::byte{2},
                                    std::byte{1}, std::byte{91}, std::byte{}, std::byte{1}, std::byte{1},
                                    std::byte{}, std::byte{111}, std::byte{1}, std::byte{}, std::byte{}};
            const auto found = std::ranges::search(row, fields);
            require(!found.empty(), "effect layout");
            for (auto [offset, value] : {std::pair{3, 66}, {4, 1}, {4, 2}, {5, 255}, {6, 255},
                                         {7, 0}, {9, 0}, {10, 2}, {13, 1}}) {
                auto broken = row;
                broken[found.begin() - row.begin() + offset] = static_cast<std::byte>(value);
                require(!decode_column(broken, home, 55), "effect integrity before bit packing");
            }
            auto broken = row;
            broken.erase(broken.begin() + 8, broken.begin() + 12);
            require(!decode_column(broken, home, 55), "missing marker");
            require(actor.set_animal_effects({}) && storage::encode_checkpoint(c) == prior &&
                    encode_column(l, 55) == plain, "unchanged previous encoding");
            p.injury = {0, 9, 0, false, 2, true};
            actor.velocity.x = 0.4f;
            const auto healed = storage::encode_checkpoint(c);
            require(healed.at(11) == std::byte{95} && storage::decode_checkpoint(healed) == c,
                    "residual motion and immunity at full health without current effects");
            circuit::test::MemoryFilesystem fs;
            const storage::Path path{"/effects"};
            storage::WorldDirectory writer(fs, path, game, c.rules_id, ns);
            writer.checkpoint_columns(c).value();
            auto disk = fs.crashed();
            const auto restored = storage::WorldDirectory(disk, path, game, c.rules_id, ns).recover().value().value();
            require(restored.checkpoint == c && restored.notes.empty(), "recovery survives a crash");
            c.rules_id = contracts::player_rules;
            require(!saving_format(c), "unchanged historic rules");
        }
}

CIRCUIT_TEST("a fractional landing and an item recipient coexist without any direct hit") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = breeding_pair(game, EntityKind::cow);
        auto& l = c.state.level(ow);
        auto& item = l.entities.emplace_back(EntityKind::item);
        item.id = {c.state.next_entity_id++};
        item.uuid = {22, 88};
        item.position = {-2.5, -56, .5};
        item.last_tick = 34;
        item.item().stack = {items::wheat, 1};
        require(item.set_item_owner(contracts::PlayerKey{15, 41}), "independent pickup restriction");
        auto& cow = l.entities.front();
        auto& p = cow.animal();
        p.timers.in_love = 0;
        p.no_gravity = p.timers.no_ai = false;
        p.activity.origin = CowOrigin::mobile;
        p.activity.cancel();
        p.injury = {1, 6, 0, true};
        const auto prior = storage::encode_checkpoint(c);
        const auto baseline = saving_format(c).value();
        require(prior.at(11) == std::byte{96} && prior.at(15) == std::byte{85}, "before correction");
        auto unused = baseline;
        unused.animal_fractions = true;
        require(!storage::decode_checkpoint(encode_header(c, unused)), "unused precision marker");
        require(cow.set_animal_health(8.75f, 0), "the previous source is a landing");
        const auto bytes = storage::encode_checkpoint(c);
        const auto row = encode_column(l, 55);
        require(bytes.at(11) == std::byte{97} && bytes.at(15) == std::byte{96} && bytes.at(19) == std::byte{85} &&
                !saving_format(c)->arrow_injuries && storage::decode_checkpoint(bytes) == c &&
                decode_column(row, home, 55) == l, "canonical order and independent payloads");
        require(cow.set_animal_health(9, 0) && storage::encode_checkpoint(c) == prior,
                "removing fractional state restores the previous owner layout");
    }
}

CIRCUIT_TEST("fractional hits preserve exact state, old integer bytes and column recovery") {
    for (auto game : {"java-1.21.4", "java-1.21.8"})
        for (auto kind : {EntityKind::cow, EntityKind::sheep, EntityKind::chicken, EntityKind::pig}) {
            auto c = breeding_pair(game, kind);
            auto& l = c.state.level(ow);
            auto& body = l.entities.front();
            auto& p = body.animal();
            p.activity.cancel();
            p.timers.in_love = 0;
            p.injury = {1, 10, 0, false, 1};
            const float limit = static_cast<float>(AnimalInjury::maximum(kind));
            const auto prior = storage::encode_checkpoint(c);
            const auto column = encode_column(l, 55);
            const auto legacy = saving_format(c).value();
            const auto hash = digest(c.state);
            const auto hp = limit - .208f;
            require(body.set_animal_health(hp, .208f) && p.injury.damage == 1 && p.injury.arrow_damage == 1 &&
                    digest(c.state) != hash, "fractional state must not alias an integral hash");
            const auto bytes = storage::encode_checkpoint(c);
            const auto row = encode_column(l, 55);
            require(bytes.at(11) == std::byte{97} && bytes.at(15) == std::byte{94} &&
                    storage::decode_checkpoint(bytes) == c && decode_column(row, home, 55) == l, "fractional health");
            bool refused{};
            try { (void)encode_header(c, legacy); }
            catch (const std::invalid_argument&) { refused = true; }
            require(refused, "cannot silently downgrade a fractional hit");
            const std::array fields{std::byte{1}, std::byte{10}, std::byte{}, std::byte{1}, std::byte{3}};
            auto payload = std::ranges::search(row, fields);
            require(!payload.empty() && row.end() - payload.end() >= 8, "injury and mask");
            const auto offset = payload.begin() - row.begin();
            for (int value : {0, 1, 2, 4, 7, 255}) {
                auto bad = row;
                bad[offset + 4] = std::byte(value);
                require(!decode_column(bad, home, 55), "changed mask");
            }
            for (int cursor : {5, 9}) {
                for (float bad : {-0.f, 0.f, 1.f, -1.25f, limit + .25f, std::numeric_limits<float>::infinity(),
                                  std::numeric_limits<float>::quiet_NaN()}) {
                    auto forged = row;
                    const auto bits = std::bit_cast<std::uint32_t>(bad);
                    for (unsigned n = 0; n < 4; ++n)
                        forged[offset + cursor + n] = std::byte((bits >> (24 - 8 * n)) & 255);
                    require(!decode_column(forged, home, 55), "noncanonical floating value");
                }
                auto wrong = row;
                wrong[offset + (cursor == 5 ? 0 : 3)] = std::byte{2};
                require(!decode_column(wrong, home, 55), "coarse injury disagrees");
            }
            auto broken = row;
            broken.erase(broken.begin() + 8, broken.begin() + 12);
            require(!decode_column(broken, home, 55), "cannot strip marker");
            for (auto [now, previous] : {std::pair{hp, 1.f}, {limit - 1.f, .208f}, {limit, .208f}}) {
                require(body.set_animal_health(now, previous), "one precise field");
                const auto wire = storage::encode_checkpoint(c);
                require(wire.at(11) == std::byte{97} && storage::decode_checkpoint(wire) == c &&
                        decode_column(encode_column(l, 55), home, 55) == l, "independent extensions");
            }
            require(body.set_animal_effects({{2, {{1, 91}}}}) && body.set_animal_health(hp, .208f) &&
                    !body.animal_effects().empty(), "changing health keeps active effects");
            circuit::test::MemoryFilesystem fs;
            const storage::Path path{"/fractions"};
            storage::WorldDirectory writer(fs, path, game, c.rules_id, ns);
            writer.checkpoint_columns(c).value();
            auto disk = fs.crashed();
            const auto restored = storage::WorldDirectory(disk, path, game, c.rules_id, ns).recover().value().value();
            require(restored.checkpoint == c && restored.notes.empty(), "saved fractional hit and effects");
            c.rules_id = contracts::player_rules;
            require(!saving_format(c), "no legacy rules");
            c.rules_id = contracts::portal_rules;
            require(body.set_animal_effects({}) && body.animal_health() == hp && body.set_animal_health(limit - 1, 1) &&
                    storage::encode_checkpoint(c) == prior && encode_column(l, 55) == column && digest(c.state) == hash,
                    "exact restoration of unextended bytes");
        }
}

CIRCUIT_TEST("marker 98 retains each coat independently and leaves white sheep unchanged") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = breeding_pair(game, EntityKind::sheep);
        auto& level = c.state.level(ow);
        auto& a = level.entities.front().animal();
        auto& b = level.entities.back().animal();
        const auto white = storage::encode_checkpoint(c);
        const auto clean = encode_column(level, 55);
        const auto old = saving_format(c).value();
        require(!old.wool_colors && white[11] == std::byte{71}, "controlled and stationary white sheep");
        for (std::uint8_t i = 1; i <= 15; ++i) {
            b.wool_color = i;
            const auto packed = storage::encode_checkpoint(c);
            const auto row = encode_column(level, 55);
            require(packed[11] == std::byte{98} && packed[15] == std::byte{71} && packed[19] == std::byte{58} &&
                    row.size() == clean.size() + 6 && storage::decode_checkpoint(packed) == c &&
                    decode_column(row, home, 55) == level, "one byte per sheep");
        }
        bool refused{};
        try { (void)encode_header(c, old); }
        catch (const std::invalid_argument&) { refused = true; }
        require(refused, "cannot demote a colored record");
        const auto black = encode_column(level, 55);
        b.wool_color = 1;
        const auto orange = encode_column(level, 55);
        const auto cursor = std::mismatch(black.begin(), black.end(), orange.begin(), orange.end()).first;
        require(cursor != black.end() && *cursor == std::byte{15}, "unique coat byte");
        for (int invalid : {0, 16, 64, 65, 255}) {
            auto bad = black;
            bad[cursor - black.begin()] = static_cast<std::byte>(invalid);
            require(!decode_column(bad, home, 55), "check raw color, reject redundant white marker");
        }
        auto bad = black;
        bad.erase(bad.begin() + 8, bad.begin() + 12);
        require(!decode_column(bad, home, 55), "cannot remove color marker");
        bad = black;
        bad[15] = std::byte{98};
        require(!decode_column(bad, home, 55), "no repeated marker");
        a.wool_color = 4;
        b.sheared = true;
        const auto mixed = storage::encode_checkpoint(c);
        require(mixed[11] == std::byte{98} && mixed[15] == std::byte{82} &&
                storage::decode_checkpoint(mixed) == c, "same body can contain both extensions");
        a.wool_color = b.wool_color = 0;
        b.sheared = false;
        require(storage::encode_checkpoint(c) == white && encode_column(level, 55) == clean, "white again");
    }
}

CIRCUIT_TEST("colored sheep survive cold recovery alongside cuts and fractional wounds") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = breeding_pair(game, EntityKind::sheep);
        auto& level = c.state.level(ow);
        auto& adult = level.entities.front();
        auto& lamb = level.entities.back();
        adult.animal() = lamb.animal();
        lamb.animal().timers.age = -101;
        lamb.animal().wool_color = 6;
        adult.animal().sheared = true;
        adult.animal().wool_color = 9;
        adult.animal().injury = {1, 10, 0, false, 1};
        require(adult.set_animal_health(8.f - .208f, .208f), "partly damaged");
        const auto bytes = storage::encode_checkpoint(c);
        require(bytes[11] == std::byte{98} && bytes[15] == std::byte{97} &&
                storage::decode_checkpoint(bytes) == c, "both extensions recover independently");
        circuit::test::MemoryFilesystem fs;
        const storage::Path root{"/wool"};
        storage::WorldDirectory directory(fs, root, game, c.rules_id, ns);
        directory.checkpoint_columns(c).value();
        directory.append({40, {}}, true).value();
        auto disk = fs.crashed();
        const auto saved = storage::WorldDirectory(disk, root, game, c.rules_id, ns).recover().value().value();
        require(saved.checkpoint == c && saved.inputs == std::vector<contracts::TickInput>{{40, {}}} &&
                saved.notes.empty(), "no rollback or duplicate");
        require(adult.set_animal_health(8.f, 0.f) && !adult.animal_fractions().present(),
                "clear the separate fractional record before the color-only legacy control");
        adult.animal() = lamb.animal();
        c.rules_id = contracts::player_rules;
        require(!saving_format(c), "color alone requires v15");
        adult.animal().wool_color = lamb.animal().wool_color = 0;
        require(saving_format(c).value().wire() == 58, "stationary white history remains valid");
    }
}

CIRCUIT_TEST("snowball impacts use a dedicated clock after the projectile is gone") {
    for (auto release : {"java-1.21.4", "java-1.21.8"}) {
        auto c = breeding_pair(release, EntityKind::sheep);
        auto& level = c.state.level(ow);
        auto& subject = level.entities.back();
        auto& contact = subject.animal().snow_contact;
        const auto clean = storage::encode_checkpoint(c);
        const auto column = encode_column(level, 55);
        const auto old = saving_format(c).value();
        contact = 10;
        const auto packed = storage::encode_checkpoint(c);
        const auto row = encode_column(level, 55);
        require(packed.at(11) == std::byte{100} && packed.at(15) == std::byte{71} &&
                packed.at(19) == std::byte{58} && storage::decode_checkpoint(packed) == c &&
                row.size() == column.size() + 6 && decode_column(row, home, 55) == level,
                "a healthy sheep can be protected without an arrow or a snowball entity");
        bool rejected{};
        try { (void)encode_header(c, old); } catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "a legacy writer cannot drop protection");
        contact = 1;
        const auto low = encode_column(level, 55);
        const auto diff = std::mismatch(row.begin(), row.end(), low.begin(), low.end()).first;
        require(diff != row.end() && *diff == std::byte{11}, "one countdown field");
        for (unsigned value : {0, 12, 255}) {
            auto invalid = row;
            invalid.at(diff - row.begin()) = std::byte(value);
            require(!decode_column(invalid, home, 55), "redundant marker or bad countdown");
        }
        auto ended = row;
        ended.at(diff - row.begin()) = std::byte{1};
        require(decode_column(ended, home, 55).has_value(), "an ended contact stays until the next turn");
        auto invalid = row;
        invalid.erase(invalid.begin() + 8, invalid.begin() + 12);
        require(!decode_column(invalid, home, 55), "missing contact marker");
        contact = 0;
        subject.velocity.z = 0.4;
        require(decode_column(encode_column(level, 55), home, 55) == level, "motion only after expiration");
        subject.velocity = {};
        contact.reset();
        require(storage::encode_checkpoint(c) == clean && encode_column(level, 55) == column, "older bytes intact");
        contact = 8;
        subject.animal().injury = {1, 0, 0, false, 1};
        subject.animal().wool_color = 7;
        const auto mixed = storage::encode_checkpoint(c);
        require(mixed.at(11) == std::byte{100} && mixed.at(15) == std::byte{98} &&
                mixed.at(19) == std::byte{94} && mixed.at(23) == std::byte{91} &&
                storage::decode_checkpoint(mixed) == c, "older arrow loss remains separate");
        circuit::test::MemoryFilesystem fs;
        const storage::Path path{"/snow-impact"};
        storage::WorldDirectory dir(fs, path, release, c.rules_id, ns);
        dir.checkpoint_columns(c).value();
        dir.append({40, {}}, true).value();
        auto disk = fs.crashed();
        const auto recovered = storage::WorldDirectory(disk, path, release, c.rules_id, ns).recover().value().value();
        require(recovered.checkpoint == c && recovered.notes.empty() && recovered.inputs.size() == 1,
                "cold impact and journal recovered exactly once");
    }
}

CIRCUIT_TEST("farm animal variants cannot cross releases in either world log format") {
    using namespace circuit::contracts;
    const storage::Path root = "/farm-log";
    for (auto mode : {storage::WalMode::ordinary, storage::WalMode::prefixes}) {
        const bool framed = mode == storage::WalMode::prefixes;
        const auto file = root / storage::segment_name(39, framed ? 2 : 1);
        for (auto kind : {AnimalSpecies::cow, AnimalSpecies::pig, AnimalSpecies::chicken}) {
            SpawnAnimal plain{.species = kind, .position = {-2.5, 61, 4.5}};
            if (kind == AnimalSpecies::chicken) plain.egg_lay_time = 6100;
            auto cold = plain;
            cold.position.x = -7.5;
            cold.variant = AnimalVariant::cold;
            const TickInput mixed{40, {{1, plain}, {2, cold}}};
            std::vector<std::byte> marked;
            for (const char* game : {"java-1.21.8", "java-1.21.4"}) {
                const bool modern = std::string_view(game) == "java-1.21.8";
                const auto c = breeding_pair(game, EntityKind::pig);
                circuit::test::MemoryFilesystem fs;
                storage::WorldDirectory writer(fs, root, game, c.rules_id, ns, mode);
                writer.checkpoint_columns(c).value();
                if (!modern) {
                    const auto before = fs.operations();
                    require(!writer.append(mixed, true) && (!framed || !writer.checkpoint_with_prefix(c, mixed)) &&
                            writer.logging() && writer.last_tick() == 39 && fs.operations() == before,
                            "no partial append or prefix generation for an unsupported command");
                }
                const TickInput accepted{40, {{1, plain}, {2, modern ? cold : plain}}};
                if (framed) {
                    writer.checkpoint_with_prefix(c, {40, {{1, plain}}}).value();
                    const auto before = fs.operations();
                    if (!modern)
                        require(!writer.append_prefix({40, {{2, cold}}}) && fs.operations() == before,
                                "a failed continuation leaves the admission available");
                    writer.append_prefix({40, {accepted.commands.back()}}).value();
                    writer.append({40, {}}, true).value();
                } else {
                    writer.append(accepted, true).value();
                }
                auto disk = fs.crashed();
                const auto read = storage::WorldDirectory(disk, root, game, c.rules_id, ns, mode).recover().value().value();
                require(read.checkpoint == c && read.inputs == std::vector<TickInput>{accepted} && read.notes.empty(),
                        "both log formats recover the exact admitted commands once");
                if (modern) {
                    marked = fs.read_file(file).value();
                } else {
                    auto older = fs.crashed();
                    older.write_file(file, marked).value();
                    storage::WorldDirectory reader(older, root, game, c.rules_id, ns, mode);
                    const auto result = reader.recover();
                    require(!result && result.error().contains("unsupported command") && !reader.logging(),
                            "a complete checksummed record for another release is not an interrupted write");
                }
            }
        }
    }
}

CIRCUIT_TEST("splash potion effects follow endermites and healthy animals without claiming an injury") {
    const std::vector<effects::Effect> data{{0, {{2, 80}, {0, 100, true, false, false}}}};
    for (const char* game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto kind : {EntityKind::cow, EntityKind::pig, EntityKind::chicken, EntityKind::sheep,
                          EntityKind::endermite}) {
            auto c = breeding_pair(game, kind == EntityKind::endermite ? EntityKind::pig : kind);
            auto& level = c.state.level(ow);
            auto& body = level.entities.front();
            auto& other = level.entities.back();
            if (kind == EntityKind::endermite) body.set_kind(kind);
            const auto original = storage::encode_checkpoint(c);
            const auto old_column = encode_column(level, 55);
            const auto before = digest(c.state);
            const auto prior = body;
            require(!body.set_animal_effects(data) && body.set_splash_effects(data) &&
                    body != prior && prior.animal_effects().empty() && body.animal_effects() == data,
                    "an independent effect slot without a wound");
            auto f = body.fields();
            require(f.splash_effects == data && f.animal_effects.empty() && !entity_payload_fault(body) &&
                    digest(c.state) != before, "no arrow metadata required");
            f.animal_effects = data;
            auto copy = body;
            require(!copy.restore_fields(kind, f) && copy == body, "one effect slot per body");
            auto invalid = data;
            invalid.push_back(data.front());
            require(!copy.set_splash_effects(invalid) && copy == body, "invalid stack cannot replace valid effects");
            const auto layout = saving_format(c).value();
            require(layout.splash_effects && !layout.animal_effects && !layout.splashes && layout.wire() == 112,
                    "effect marker independent of flight and injury");
            const auto bytes = storage::encode_checkpoint(c);
            const auto column = encode_column(level, 55);
            require(storage::decode_checkpoint(bytes) == c && decode_column(column, home, 55) == level &&
                    column.at(11) == std::byte{112}, "whole and independent columns preserve the effect");
            auto bad = column;
            bad.erase(bad.begin() + 8, bad.begin() + 12);
            require(!decode_column(bad, home, 55), "unmarked effects cannot be discarded");
            bad = old_column;
            bad.insert(bad.begin() + 8, column.begin() + 8, column.begin() + 12);
            require(!decode_column(bad, home, 55), "a marker needs complete effect lists");
            const auto old = other;
            auto& wound = other.animal();
            wound.timers.in_love = 0;
            wound.injury = {2, 10, 0, false, 2};
            require(other.set_animal_effects(data), "the other animal has an existing wound");
            const auto mixed = saving_format(c).value();
            require(mixed.animal_effects && mixed.splash_effects && storage::decode_checkpoint(storage::encode_checkpoint(c)) == c &&
                    decode_column(encode_column(level, 55), home, 55) == level, "mixed effect slots remain independent");
            other = old;
            require(body.set_splash_effects({}) && body == prior && digest(c.state) == before &&
                    storage::encode_checkpoint(c) == original && encode_column(level, 55) == old_column,
                    "last expiry returns to the exact prior encoding");
        }
    }
}

CIRCUIT_TEST("farm animal variants have one canonical slot per eligible animal and refuse older releases") {
    using contracts::AnimalVariant;
    for (auto kind : {EntityKind::cow, EntityKind::pig, EntityKind::chicken}) {
        for (const char* game : {"java-1.21.4", "java-1.21.8"}) {
            auto c = breeding_pair(game, kind);
            auto& level = c.state.level(ow);
            auto& body = level.entities.back();
            auto& variant = body.animal().variant;
            const auto prior = storage::encode_checkpoint(c);
            const auto column = encode_column(level, 55);
            const auto stamp = digest(c.state);
            const auto older = saving_format(c).value();
            for (const auto selected : {AnimalVariant::cold, AnimalVariant::warm}) {
                variant = selected;
                const auto current = saving_format(c);
                if (std::string_view(game) == "java-1.21.4") {
                    require(!current, "no climate variants in the older release");
                    continue;
                }
                require(current && current->farm_variants && !current->chicken_data && current->wire() == 110 &&
                        digest(c.state) != stamp, "the climate is part of the accepted state");
                const auto full = storage::encode_checkpoint(c);
                const auto restored = storage::decode_checkpoint(full);
                require(restored == c && storage::encode_checkpoint(*restored) == full && full.at(11) == std::byte{110},
                        "the checkpoint round trip preserves the variant");
                bool rejected{};
                try { (void)encode_header(c, older); } catch (const std::invalid_argument&) { rejected = true; }
                require(rejected, "old headers cannot drop a variant");
                const auto row = encode_column(level, 55);
                const auto ticks = std::ranges::search(row, circuit::protocol::as_bytes("ticks"));
                require(!ticks.empty() && ticks.begin() - row.begin() >= 2, "end of animal records");
                const auto at = static_cast<std::size_t>(ticks.begin() - row.begin()) - 2;
                require(row.at(11) == std::byte{110} && row.size() == column.size() + 6 &&
                        row.at(at) == static_cast<std::byte>(selected) && decode_column(row, home, 55) == level,
                        "two slots in the column including one temperate body");
                for (int raw : {0, 3, 4, 255}) {
                    auto damaged = row;
                    damaged.at(at) = static_cast<std::byte>(raw);
                    require(!decode_column(damaged, home, 55), "redundant or unknown variant");
                }
                auto damaged = row;
                damaged.erase(damaged.begin() + 8, damaged.begin() + 12);
                require(!decode_column(damaged, home, 55), "unmarked extra bytes");
                damaged = row;
                damaged.at(11) = std::byte{102};
                require(!decode_column(damaged, home, 55), "the chick record cannot stand in for this slot");
                damaged = row;
                damaged.erase(damaged.begin() + at);
                require(!decode_column(damaged, home, 55), "a missing slot cannot default to temperate");
            }
            variant = static_cast<AnimalVariant>(3);
            require(!saving_format(c) && entity_payload_fault(body), "a future variant is invalid before encoding");
            variant = {};
            require(storage::encode_checkpoint(c) == prior && encode_column(level, 55) == column && digest(c.state) == stamp,
                    "default state restores historical bytes and digest");
        }
    }
    auto sheep = breeding_pair("java-1.21.8", EntityKind::sheep);
    sheep.state.level(ow).entities.front().animal().variant = AnimalVariant::warm;
    require(!saving_format(sheep), "wool never uses a farm variant");
}

CIRCUIT_TEST("farm animal variants and hatched colors keep independent 110 and 102 records across generations") {
    using contracts::AnimalVariant;
    auto c = breeding_pair("java-1.21.8", EntityKind::chicken);
    auto& level = c.state.level(ow);
    auto& parent = level.entities.front().animal();
    auto& chick = level.entities.back().animal();
    chick.activity.origin = CowOrigin::born;
    chick.timers = {-24000, 0, 6800, false};
    chick.no_gravity = false;
    chick.hatched = true;
    chick.variant = AnimalVariant::cold;
    chick.activity.yaw = -29.5f;
    const auto legacy = encode_column(level, 55);
    require(legacy.at(11) == std::byte{102} && decode_column(legacy, home, 55) == level, "the chick alone writes 102");
    parent.variant = AnimalVariant::warm;
    auto mixed = encode_column(level, 55);
    require(mixed.size() == legacy.size() + 5 && mixed.at(11) == std::byte{110} && mixed.at(15) == std::byte{102} &&
            decode_column(mixed, home, 55) == level && storage::decode_checkpoint(storage::encode_checkpoint(c)) == c,
            "only the adult adds one slot in a mixed column");
    // Compare equal-length records. Adding a slot to the legacy
    // column also changes the length prefix of its entities field.
    parent.variant = AnimalVariant::cold;
    const auto other = encode_column(level, 55);
    parent.variant = AnimalVariant::warm;
    const auto mismatch = std::ranges::mismatch(mixed, other);
    require(mismatch.in1 != mixed.end() && mismatch.in2 != other.end() && mismatch.in1 != mixed.begin() &&
            *mismatch.in1 == std::byte{1} && *mismatch.in2 == std::byte{2} && mismatch.in1[-1] == std::byte{} &&
            std::equal(mismatch.in1 + 1, mixed.end(), mismatch.in2 + 1, other.end()),
            "old marker still writes a zero placeholder on the adult");
    auto forged = legacy;
    const auto old_slot = static_cast<std::size_t>(mismatch.in1 - mixed.begin()) - 4 - 1;
    require(forged.at(old_slot) == std::byte{}, "unmarked adult in the original column");
    forged.at(old_slot) = std::byte{1};
    require(!decode_column(forged, home, 55), "cannot smuggle the adult value through a chick slot");
    const storage::Path root = "/mixed-variants";
    circuit::test::MemoryFilesystem fs;
    storage::WorldDirectory world(fs, root, c.bundle_id, c.rules_id, ns);
    world.checkpoint_columns(c).value();
    world.append({40, {}}, true).value();
    auto disk = fs.crashed();
    const auto saved = storage::WorldDirectory(disk, root, c.bundle_id, c.rules_id, ns).recover().value().value();
    require(saved.checkpoint == c && saved.inputs == std::vector<contracts::TickInput>{{40, {}}} && saved.notes.empty(),
            "world and column decode preserve the same species, variant, hatch and heading");
    parent.variant = {};
    require(encode_column(level, 55) == legacy, "removing the adult color restores the exact 102 bytes");
}

CIRCUIT_TEST("hatched chicken heading and variant survive independently of steering and the lay clock") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = breeding_pair(game, EntityKind::chicken);
        const auto variant_game = std::string_view(game) == "java-1.21.8";
        auto& level = c.state.level(ow);
        auto& chick = level.entities.back();
        auto& p = chick.animal();
        p.activity.origin = CowOrigin::born;
        p.timers = {-24000, 0, 7324, false};
        p.no_gravity = false;
        const auto old = storage::encode_checkpoint(c);
        const auto legacy = encode_column(level, 55);
        auto extra = saving_format(c).value();
        extra.chicken_data = true;
        require(old.at(11) == std::byte{72} && !storage::decode_checkpoint(encode_header(c, extra)),
                "no marker for ordinary offspring");
        p.hatched = true;
        p.activity.yaw = -72.125f;
        const auto stamp = digest(c.state);
        const auto cold = encode_column(level, 55);
        require(cold.size() == legacy.size() + 10 && cold.at(11) == std::byte{102} &&
                cold.at(15) == std::byte{72} && decode_column(cold, home, 55) == level,
                "two flags, one yaw and one marker");
        const auto field = std::ranges::search(cold, circuit::protocol::as_bytes("ticks"));
        require(!field.empty() && field.begin() - cold.begin() >= 6, "chicken payload boundary");
        const auto offset = static_cast<std::size_t>(field.begin() - cold.begin()) - 6;
        require(cold.at(offset) == std::byte{4}, "temperate hatch");
        for (const int raw : {0, 1, 2, 3, 7, 8, 12, 255}) {
            auto broken = cold;
            broken[offset] = std::byte(raw);
            require(!decode_column(broken, home, 55), "invalid flags or unclaimed yaw");
        }
        auto nan = cold;
        std::fill_n(nan.begin() + offset + 1, 4, std::byte{255});
        require(!decode_column(nan, home, 55), "nonfinite hatch heading");
        p.activity.yaw = 0;
        require(digest(c.state) != stamp, "nonwalking heading in digest");
        const auto plain = storage::encode_checkpoint(c);
        require(storage::decode_checkpoint(plain) == c, "keep the hatch flag even at zero yaw");
        for (const auto variant : {ChickenVariant::warm, ChickenVariant::cold}) {
            p.variant = variant;
            require(saving_format(c).has_value() == variant_game, "colored offspring need the newer protocol");
            if (!variant_game) continue;
            const auto bytes = storage::encode_checkpoint(c);
            require(storage::decode_checkpoint(bytes) == c, "colored hatchling");
            p.hatched = false;
            require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c,
                    "bred variant has no launch yaw");
            p.hatched = true;
        }
        p.variant = ChickenVariant::temperate;
        p.timers.age = 0;
        p.activity.origin = CowOrigin::flock_born;
        p.activity.yaw = 347.25f;
        require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c, "walking keeps a single yaw");
        p.activity.origin = CowOrigin::born;
        p.timers.age = -24000;
        p.activity.yaw = 0;
        p.hatched = false;
        require(old == storage::encode_checkpoint(c) && legacy == encode_column(level, 55), "legacy bytes");
        level.entities.front().animal().hatched = true;
        require(!saving_format(c), "controlled parents cannot claim hatch origin");
    }
}


CIRCUIT_TEST("eggs and chicken descendants require their actual host in checkpoints and cold columns") {
    using contracts::DimensionId;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto host : {DimensionId::the_nether, DimensionId::the_end}) {
        auto c = breeding_pair(game, EntityKind::chicken);
        auto& l = c.state.levels.front();
        auto& actor = l.entities.front();
        auto& p = actor.animal();
        p.activity = {};
        p.activity.origin = CowOrigin::born;
        p.no_gravity = false;
        p.timers = {-24000, 0, 7033, false};
        p.hatched = true;
        for (auto& e : l.entities) e.position.y = 0;
        const auto original = storage::encode_checkpoint(c);
        const auto original_column = encode_column(l, 55);
        require(original.at(11) == std::byte{102} && original_column.at(11) == std::byte{102}, "old Overworld layout");
        auto extra = saving_format(c).value();
        extra.animal_levels = true;
        require(!storage::decode_checkpoint(encode_header(c, extra)), "redundant dimension marker");
        const contracts::ChunkKey key{host, home.pos};
        l.dimension = host;
        const auto verify = [&](int previous) {
            const auto packed = storage::encode_checkpoint(c);
            const auto raw = encode_column(l, 55);
            require(packed.at(11) == std::byte{103} && packed.at(15) == std::byte(previous) &&
                    raw.at(11) == std::byte{103} && raw.at(15) == std::byte(previous) &&
                    storage::decode_checkpoint(packed) == c && decode_column(raw, key, 55) == l,
                    "new marker wraps the same payload");
            auto stripped = raw;
            stripped.erase(stripped.begin() + 8, stripped.begin() + 12);
            require(!decode_column(stripped, key, 55) && !decode_column(raw, home, 55),
                    "a host cannot disappear or silently become the Overworld");
            auto duplicated = raw;
            duplicated.insert(duplicated.begin() + 8, raw.begin() + 8, raw.begin() + 12);
            require(!decode_column(duplicated, key, 55), "one wrapper at most");
            auto old = saving_format(c).value();
            old.animal_levels = false;
            bool refused{};
            try { (void)encode_header(c, old); } catch (const std::invalid_argument&) { refused = true; }
            require(refused, "cannot demote this history");
        };
        verify(102);
        // A thrown chick flies above the ceiling, as on both official servers.
        actor.position.y = 256;
        verify(102);
        actor.position.y = 4352;
        require(!saving_format(c), "top is exclusive");
        actor.position.y = 255.875;
        verify(102);
        actor.position.y = -.125;
        actor.on_ground = true; // as the official servers leave it after `/tp`
        verify(102);
        actor.on_ground = false;
        verify(102);
        actor.position.y = 0;
        l.dimension = ow;
        require(storage::encode_checkpoint(c) == original && encode_column(l, 55) == original_column,
                "unchanged records retain exact bytes");
        l.dimension = host;
        p.hatched = false;
        verify(72);
        p.timers.age = 0;
        p.activity.origin = CowOrigin::flock_born;
        verify(78);
        p.activity.origin = CowOrigin::walking_flock;
        require(!saving_format(c), "offspring support does not authorize another origin");
        actor.set_kind(EntityKind::egg);
        actor.seeded = true;
        actor.own_random = 6174;
        actor.egg().thrown = SnowballThrow{{61, 72}, 18.f, -4.f, true};
        verify(101);
        c.rules_id = contracts::player_rules;
        require(!saving_format(c), "old rules cannot adopt new records");
    }
}

CIRCUIT_TEST("player kill credit preserves its own clock in checkpoints and mixed creature columns") {
    for (const char* game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto kind : {EntityKind::cow, EntityKind::pig, EntityKind::chicken, EntityKind::sheep,
                          EntityKind::endermite}) {
            const bool mite = kind == EntityKind::endermite;
            auto c = breeding_pair(game, mite ? EntityKind::pig : kind);
            auto& level = c.state.level(ow);
            auto& body = level.entities.front();
            if (mite) body.set_kind(kind);
            const auto prior = body;
            const auto original = storage::encode_checkpoint(c);
            const auto old_column = encode_column(level, 55);
            const auto before = digest(c.state);
            auto& timer = mite ? body.endermite().player_credit : body.animal().player_credit;
            for (std::uint8_t value : {1, 99, 100}) {
                timer = value;
                const auto layout = saving_format(c).value();
                require(layout.player_credit && layout.wire() == 114 && !layout.splash_effects &&
                        body != prior && digest(c.state) != before, "independent of injury and effect records");
                auto fields = body.fields();
                auto copy = prior;
                require(copy.restore_fields(kind, fields) && copy == body, "survives a field projection");
                (mite ? fields.endermite->player_credit : fields.animal->player_credit) = 101;
                require(!copy.restore_fields(kind, fields) && copy == body, "reject overlong credit before a write");
                const auto bytes = storage::encode_checkpoint(c);
                const auto column = encode_column(level, 55);
                require(storage::decode_checkpoint(bytes) == c && decode_column(column, home, 55) == level &&
                        column.at(11) == std::byte{114} && column.size() == old_column.size() + 6,
                        "four marker bytes and a timer for each creature in the column");
                auto bad = column;
                bad.erase(bad.begin() + 8, bad.begin() + 12);
                require(!decode_column(bad, home, 55), "unmarked timers cannot be silently discarded");
                bad = old_column;
                bad.insert(bad.begin() + 8, column.begin() + 8, column.begin() + 12);
                require(!decode_column(bad, home, 55), "the marker requires a complete set of timers");
            }
            timer = 101;
            require(entity_payload_fault(body).has_value(), "the maximum is one hundred creature turns");
            timer = 0;
            require(body == prior && digest(c.state) == before &&
                    storage::encode_checkpoint(c) == original && encode_column(level, 55) == old_column,
                    "the last expiry restores the exact earlier image");
            timer = 1;
            level.chunks.front().inhabited_time = 307;
            require(body.set_splash_effects({{0, {{1, 58}}}}), "a simultaneous visible level");
            const auto mixed = saving_format(c).value();
            require(mixed.player_credit && mixed.inhabited_time && mixed.splash_effects &&
                    storage::decode_checkpoint(storage::encode_checkpoint(c)) == c &&
                    decode_column(encode_column(level, 55), home, 55) == level, "114, 113 and 112 can coexist");
        }
    }
}

CIRCUIT_TEST("creature fire keeps long and uninjured clocks separate from older checkpoint fields") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto kind : {EntityKind::cow, EntityKind::sheep, EntityKind::pig, EntityKind::chicken,
                          EntityKind::endermite}) {
            const bool mite = kind == EntityKind::endermite;
            auto c = breeding_pair(game, mite ? EntityKind::pig : kind);
            auto& level = c.state.level(ow);
            auto& body = level.entities.front();
            if (mite) body.set_kind(kind);
            const auto zero = storage::encode_checkpoint(c);
            const auto original = encode_column(level, 55);
            const auto clean = digest(c.state);
            const auto old = saving_format(c).value();
            auto& timer = mite ? body.endermite().activity.arrow_fire : body.animal().timers.arrow_fire;
            for (std::uint16_t value : std::array<std::uint16_t, 6>{1, 100, 101, 300, 421, 32767}) {
                timer = value;
                const bool wide = !mite || value > 100;
                const auto layout = saving_format(c).value();
                require(layout.creature_fire == wide && !layout.arrow_fire &&
                        layout.wire() == (wide ? 115 : 109) && digest(c.state) != clean,
                        "a healthy farm animal cannot hide a timer inside an absent wound");
                auto copy = body;
                auto fields = body.fields();
                (mite ? fields.endermite->activity.arrow_fire : fields.animal->timers.arrow_fire) = 32768;
                require(!copy.restore_fields(kind, fields) && copy == body, "reject an out-of-range timer before publication");
                const auto saved = storage::encode_checkpoint(c);
                const auto row = encode_column(level, 55);
                require(storage::decode_checkpoint(saved) == c && decode_column(row, home, 55) == level,
                        "world and independent column agree");
                bool refused{};
                try { (void)encode_header(c, old); }
                catch (const std::invalid_argument&) { refused = true; }
                require(refused, "a writer cannot silently truncate a long timer");
                auto missing = row;
                missing.erase(missing.begin() + 8, missing.begin() + 12);
                require(!decode_column(missing, home, 55), "the timer cannot outlive its marker");
                if (wide) {
                    require(row.size() == original.size() + 8 + (mite ? 31 : 0),
                            "one marker, two clocks and the optional endermite activity record");
                }
            }
            timer = 32768;
            require(!saving_format(c) && entity_payload_fault(body), "the signed short bounds active time");
            timer = 0;
            require(storage::encode_checkpoint(c) == zero && encode_column(level, 55) == original &&
                    digest(c.state) == clean, "expiry restores the previous marker set, bytes and digest");
        }
    }
}

CIRCUIT_TEST("creature fire and arrow fire survive a mixed snapshot and independent column recovery") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = breeding_pair(game, EntityKind::pig);
        auto& level = c.state.level(ow);
        auto& left = level.entities.front();
        auto& right = level.entities.back();
        left.animal().activity.cancel();
        left.animal().timers.in_love = 0;
        left.animal().injury = {2, 9, 0, false, 2};
        left.animal().timers.arrow_fire = 79;
        left.animal().player_credit = 92;
        right.animal().timers.arrow_fire = 301;
        const auto format = saving_format(c).value();
        require(format.creature_fire && format.arrow_fire && format.player_credit && format.fixed_wounds &&
                storage::decode_checkpoint(storage::encode_checkpoint(c)) == c,
                "markers 115, 114 and 92 describe disjoint active clocks");
        const auto row = encode_column(level, 55);
        const std::array victim{std::byte{2}, std::byte{9}, std::byte{0}, std::byte{2}, std::byte{79}};
        const auto entry = std::ranges::search(row, victim);
        require(!entry.empty() && decode_column(row, home, 55) == level, "old one-byte timer remains beside the loss");
        auto illegal = row;
        illegal[entry.begin() - row.begin() + 4] = std::byte{101};
        require(!decode_column(illegal, home, 55), "the outer marker cannot widen an inner one-byte counter");
        circuit::test::MemoryFilesystem fs;
        const storage::Path path{"/creature-fire"};
        storage::WorldDirectory writer(fs, path, game, c.rules_id, ns);
        writer.checkpoint_columns(c).value();
        auto disk = fs.crashed();
        const auto restored = storage::WorldDirectory(disk, path, game, c.rules_id, ns).recover().value().value();
        require(restored.checkpoint == c && restored.notes.empty(), "cold recovery preserves each independent timer");
        c.rules_id = contracts::player_rules;
        require(!saving_format(c), "extended creature fire belongs to the active player rules");
    }
}

CIRCUIT_TEST("restored animal hurt preserves independent display bytes without changing native protection") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto kind : {EntityKind::cow, EntityKind::pig,
                                                                   EntityKind::sheep, EntityKind::chicken}) {
        auto c = breeding_pair(game, kind);
        auto& level = c.state.level(ow);
        auto& body = level.entities.back();
        const auto original = storage::encode_checkpoint(c);
        const auto column = encode_column(level, 55);
        const auto prior = saving_format(c).value();
        const auto baseline = digest(c.state);
        body.animal().restored_hurt = 8;
        const auto marked = saving_format(c).value();
        require(marked.wire() == 116 && marked.restored_hurt && digest(c.state) != baseline,
                "an independent animation requests its own marker");
        const auto row = encode_column(level, 55);
        require(row.size() == column.size() + 6 && decode_column(row, home, 55) == level &&
                storage::decode_checkpoint(storage::encode_checkpoint(c)) == c,
                "one marker plus one field on each of two animals");
        bool refused{};
        try { (void)encode_header(c, prior); }
        catch (const std::invalid_argument&) { refused = true; }
        require(refused, "the earlier layout cannot store a separate animation");
        auto cut = row;
        cut.erase(cut.begin() + 8, cut.begin() + 12);
        require(!decode_column(cut, home, 55), "independently loaded columns need the marker");
        for (auto invalid : {11, 255}) {
            auto fields = body.fields();
            fields.animal->restored_hurt = static_cast<std::uint8_t>(invalid);
            auto trial = body;
            require(!trial.restore_fields(kind, fields) && trial == body, "bad timer cannot partially replace an animal");
        }
        body.animal().restored_hurt = 0;
        require(storage::encode_checkpoint(c) == original && encode_column(level, 55) == column &&
                digest(c.state) == baseline, "zero timer preserves earlier bytes and digest");
        body.animal().timers.in_love = 0;
        require(body.set_animal_health(static_cast<float>(AnimalInjury::maximum(kind)) - 1, 1), "native wound");
        body.animal().injury.hurt_time = 9;
        require(!saving_format(c).value().restored_hurt && storage::decode_checkpoint(storage::encode_checkpoint(c)) == c,
                "a native wound still retains protection through the previous format");
        body.animal().restored_hurt = 8;
        require(!saving_format(c) && entity_payload_fault(body), "a second active clock would be ambiguous");
    }
}

CIRCUIT_TEST("animal attacker records preserve typed source clocks and reject impossible combinations") {
    constexpr contracts::PlayerKey owner{0xd27b84a584c643ceULL, 0xa3c47db46eea655dULL};
    auto c = breeding_pair("java-1.21.8", EntityKind::sheep);
    auto& l = c.state.level(ow);
    auto& body = l.entities.back();
    body.animal().player_credit = 93;
    const auto old = storage::encode_checkpoint(c);
    const auto prior = saving_format(c).value();
    const auto plain = encode_column(l, 55);
    const auto hash = digest(c.state);
    require(!prior.animal_attacker && prior.player_credit && prior.wire() == 114, "legacy anonymous credit");
    const AnimalAttacker record{owner, -7, 19, -19, true, true, true};
    require(body.set_animal_attacker(record) && body.fields().animal_attacker == record &&
            body.animal_attacker() == record && digest(c.state) != hash, "the attribution participates in identity");
    const auto marked = saving_format(c).value();
    require(marked.wire() == 117 && marked.animal_attacker && marked.player_credit, "new marker above credit");
    const auto bytes = encode_column(l, 55);
    require(bytes.size() == plain.size() + 34 && decode_column(bytes, home, 55) == l &&
            storage::decode_checkpoint(storage::encode_checkpoint(c)) == c,
            "two flags, a source, three timestamps and one marker");
    bool rejected{};
    try { (void)encode_header(c, prior); }
    catch (const std::invalid_argument&) { rejected = true; }
    require(rejected, "an older layout cannot silently omit the source");
    auto missing = bytes;
    missing.erase(missing.begin() + 8, missing.begin() + 12);
    require(!decode_column(missing, home, 55), "missing attacker marker");
    auto repeated = bytes;
    repeated.insert(repeated.begin() + 8, bytes.begin() + 8, bytes.begin() + 12);
    require(!decode_column(repeated, home, 55), "duplicate attacker marker");
    const std::array needle{std::byte{15}, std::byte{0xd2}, std::byte{0x7b}, std::byte{0x84}, std::byte{0xa5}};
    const auto where = std::ranges::search(bytes, needle);
    require(where.begin() != bytes.end() && bytes.end() - where.begin() >= 29, "attacker payload");
    const auto offset = where.begin() - bytes.begin();
    for (const int cursor : {0, 1, 17, 21}) {
        auto bad = bytes;
        if (!cursor) bad[offset] = std::byte{16};
        else std::fill_n(bad.begin() + offset + cursor, cursor == 1 ? 16 : 4, std::byte{0});
        require(!decode_column(bad, home, 55), "no reserved flags, zero UUID, mismatched credit or empty stamp");
    }
    for (const auto bad : {AnimalAttacker{{}, -7, 19, -19, true, true, true},
                           AnimalAttacker{owner, -8, 19, -19, true, true, true},
                           AnimalAttacker{owner, -7, 101, -19, true, true, true},
                           AnimalAttacker{owner, -7, 19, -19, true, true, false},
                           AnimalAttacker{owner, -7, 19, -19, false, true, true}}) {
        auto fields = body.fields();
        fields.animal_attacker = bad;
        auto trial = body;
        require(!trial.set_animal_attacker(bad) && !trial.restore_fields(body.kind, fields) && trial == body,
                "a failed projection cannot replace the original source");
    }
    auto legacy = breeding_pair("java-1.21.4", EntityKind::sheep);
    legacy.state.level(ow).entities.back() = body;
    require(!saving_format(legacy), "old saves cannot claim a surviving player identifier");
    require(body.set_animal_attacker({}) && storage::encode_checkpoint(c) == old && encode_column(l, 55) == plain &&
            digest(c.state) == hash, "clearing the source restores previous bytes");
}

CIRCUIT_TEST("animal effect profile marker excludes defaults and rejects stray bits and incompatible levels") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = breeding_pair(game, EntityKind::cow);
        auto& level = c.state.level(ow);
        auto& body = level.entities.back();
        require(body.set_splash_effects({{0, {{1, 1200}}}, {13, {{1, 1200}}}}), "active levels");
        const auto original = storage::encode_checkpoint(c);
        const auto unmarked = encode_column(level, 55);
        const auto prior = saving_format(c).value();
        const auto hash = digest(c.state);
        AnimalEffectProfile profile{.detached = 1, .speed_base = true, .expired_poison = effects::Level{254, 0, true, false, true}};
        require(!level.entities.front().set_animal_effect_profile(profile) && body.set_animal_effect_profile(profile),
                "a pending level belongs to a frozen actor with the specified effects");
        require(body.fields().animal_profile == profile && digest(c.state) != hash, "profile changes native identity");
        const auto marked = saving_format(c).value();
        const auto row = encode_column(level, 55);
        require(!prior.animal_profile && marked.wire() == 118 && marked.animal_profile &&
                row.size() == unmarked.size() + 8 && decode_column(row, home, 55) == level &&
                storage::decode_checkpoint(storage::encode_checkpoint(c)) == c,
                "one marker, two flags and one pending poison");
        bool refused{};
        try { (void)encode_header(c, prior); }
        catch (const std::invalid_argument&) { refused = true; }
        require(refused, "a profile cannot be omitted from the outer header");
        const std::array pattern{std::byte{49}, std::byte{254}, std::byte{5}};
        const auto where = std::ranges::search(row, pattern);
        require(where.begin() != row.end(), "unbound speed and a pending expiry");
        for (int index : {0, 2}) {
            auto bad = row;
            bad[where.begin() - row.begin() + index] |= std::byte{128};
            require(!decode_column(bad, home, 55), "reject unknown flags before exposing any actor");
        }
        auto bad = row;
        bad.erase(bad.begin() + 8, bad.begin() + 12);
        require(!decode_column(bad, home, 55), "the column must declare the marker");
        auto trial = body;
        for (auto invalid : {AnimalEffectProfile{.detached = 2, .expired_poison = {}}, AnimalEffectProfile{.speed_base = true, .expired_poison = {}},
                             AnimalEffectProfile{.expired_poison = effects::Level{1, 1}},
                             AnimalEffectProfile{.expired_poison = {}, .high_hit = 20.f}}) {
            auto fields = body.fields();
            fields.animal_profile = invalid;
            require(!trial.set_animal_effect_profile(invalid) && !trial.restore_fields(body.kind, fields) &&
                    trial == body, "unrelated or conflicting state cannot partly replace a profile");
        }
        profile.detached |= AnimalEffectProfile::invisible;
        require(body.set_animal_effect_profile(profile) &&
                saving_format(c).has_value() == (std::string_view(game) == "java-1.21.8"),
                "unbound waypoint range is a newer attribute");
        require(body.set_animal_effect_profile({}) && storage::encode_checkpoint(c) == original &&
                encode_column(level, 55) == unmarked && digest(c.state) == hash,
                "clearing a profile restores old bytes and the old digest");
    }
}

CIRCUIT_TEST("animal effect profile keeps raw high hits independent of credit and detached modifiers") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool mite : {false, true}) {
        auto c = breeding_pair(game, EntityKind::cow);
        auto& level = c.state.level(ow);
        auto& body = level.entities.back();
        if (mite) {
            body.set_kind(EntityKind::endermite);
            body.endermite().hurt_time = 9;
            body.endermite().activity.last_hit = 8.f;
        } else {
            body.animal().timers.in_love = 0;
            require(body.set_animal_health(7.6f, 10.f), "a twelve point hit under Resistance IV");
            body.animal().injury.hurt_time = 9;
        }
        const auto plain = encode_column(level, 55);
        require(body.set_animal_effect_profile({.expired_poison = {}, .high_hit = 12.f}), "remember an uncapped impact");
        const auto layout = saving_format(c).value();
        const auto row = encode_column(level, 55);
        require(layout.wire() == 118 && layout.animal_profile && !layout.player_credit &&
                row.size() == plain.size() + 10 && decode_column(row, home, 55) == level &&
                storage::decode_checkpoint(storage::encode_checkpoint(c)) == c,
                "two flags and one float under a single marker");
        for (float invalid : {-0.f, -1.f, 8.f, 4294967296.f})
            require(!body.set_animal_effect_profile({.expired_poison = {}, .high_hit = invalid}) &&
                    body.animal_effect_profile().high_hit == 12.f, "only raw excess damage needs the extension");
        (mite ? body.endermite().hurt_time : body.animal().injury.hurt_time) = 0;
        require(!saving_format(c) && !body.valid_animal_effect_profile(body.animal_effect_profile()),
                "an expired protection window cannot carry a raw high impact");
    }
}

CIRCUIT_TEST("animal effect profile stores signed follow bonuses separately from movement and persistence") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = snapshot(game);
        auto& level = c.state.level(ow);
        auto& mobile = level.entities.front();
        auto& fixed = level.entities.back();
        const auto legacy = storage::encode_checkpoint(c);
        const auto old = encode_column(level, 55);
        const auto prior = saving_format(c).value();
        const auto hash = digest(c.state);
        require(!prior.animal_traits && prior.wire() == 69, "ordinary steering still uses the original marker");
        const AnimalTraits walk{true, false, false, -0.028910469358539175};
        const AnimalTraits stay{false, true, true, 0.004799806537431766};
        require(mobile.set_animal_traits(walk) && fixed.set_animal_traits(stay), "two independent origins");
        require(mobile.fields().animal_traits == walk && fixed.fields().animal_traits == stay &&
                digest(c.state) != hash, "the typed projection and replay identity include these traits");
        const auto layout = saving_format(c).value();
        const auto row = encode_column(level, 55);
        require(layout.animal_traits && layout.wire() == 119 && row.at(11) == std::byte{119} &&
                row.size() == old.size() + 22 && decode_column(row, home, 55) == level &&
                storage::decode_checkpoint(storage::encode_checkpoint(c)) == c,
                "two signed doubles follow the two flag bytes under one marker");
        bool refused{};
        try { (void)encode_header(c, prior); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "the header cannot conceal the traits marker");
        const auto pattern = circuit::protocol::Writer().u8(11).f64(*walk.follow_bonus).take();
        const auto match = std::ranges::search(row, pattern);
        require(match.begin() != row.end(), "exact double bytes after the mobile flags");
        const auto offset = match.begin() - row.begin();
        for (unsigned flags : {10, 27, 139}) {
            auto bad = row;
            bad.at(offset) = static_cast<std::byte>(flags);
            require(!decode_column(bad, home, 55), "missing, unknown or incompatible trait flags");
        }
        // Clearing the last bonus leaves eight bytes at the end of
        // the entity table. No later field can absorb the extra bytes.
        auto single = level;
        single.entities.pop_back();
        single.entities.front().animal().activity.cancel();
        auto trailing = encode_column(single, 55);
        const auto entry = std::ranges::search(trailing, pattern);
        require(entry.begin() != trailing.end(), "single actor with an explicit bonus");
        *entry.begin() = std::byte{3};
        require(!decode_column(trailing, home, 55), "no undeclared bonus at the end of the section");
        // In the two-actor example each byte of the negative double
        // continues a VarLong. The next ID completes a different, legal
        // column encoding. Only the world knows the ID allocation limit.
        auto shifted = row;
        shifted.at(offset) = std::byte{3};
        const auto parsed = decode_column(shifted, home, 55);
        require(parsed && parsed->entities.size() == 2 &&
                parsed->entities.back().id.value == 186561852023934655ULL,
                "the shifted ID is a valid VarLong in an isolated column");
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(game, contracts::portal_rules);
        const auto engine = circuit::runtime::strict_engine_factory();
        auto world = c.state;
        require(engine(bundle, c.seed, {}, &world) != nullptr, "the complete starting world restores");
        world.level(ow) = *parsed;
        bool rejected_id{};
        try { (void)engine(bundle, c.seed, {}, &world); }
        catch (const std::invalid_argument& error) { rejected_id = std::string_view(error.what()).contains("entity id"); }
        require(rejected_id, "a valid column cannot introduce an ID above the world's allocation limit");
        for (double value : {std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()}) {
            auto bad = row;
            const auto bytes = circuit::protocol::Writer().f64(value).take();
            std::ranges::copy(bytes, bad.begin() + offset + 1);
            require(!decode_column(bad, home, 55), "reject nonfinite amounts in the binary reader");
            auto fields = mobile.fields();
            fields.animal_traits.follow_bonus = value;
            auto trial = mobile;
            require(!trial.set_animal_traits(fields.animal_traits) && !trial.restore_fields(mobile.kind, fields) &&
                    trial == mobile, "a rejected projection cannot erase the previous double");
        }
        auto unmarked = row;
        unmarked.erase(unmarked.begin() + 8, unmarked.begin() + 12);
        require(!decode_column(unmarked, home, 55), "the column must declare the marker");
        const auto previous = mobile;
        require(mobile.set_animal_traits({true, false, false, 0.}), "positive zero");
        auto positive = mobile;
        const auto zero = digest(c.state);
        require(mobile.set_animal_traits({true, false, false, -0.}) && mobile != positive &&
                digest(c.state) != zero && decode_column(encode_column(level, 55), home, 55) == level,
                "signed zeros are different records");
        require(mobile.set_animal_traits({true, false, false, {}}) && mobile != positive && mobile != previous &&
                encode_column(level, 55).size() == row.size() - 8, "absence is not a zero modifier");
        require(fixed.set_animal_traits({}) && mobile.set_animal_traits({}) &&
                digest(c.state) == hash && encode_column(level, 55) == old &&
                storage::encode_checkpoint(c) == legacy, "removal restores old checkpoint and column bytes");
    }
}

CIRCUIT_TEST("animal effect profile keeps loaded traits across shared wound data and cold column restart") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = breeding_pair(game, EntityKind::sheep);
        auto& level = c.state.level(ow);
        auto& fixed = level.entities.back();
        const AnimalTraits traits{false, false, true, -0.020684182984383313};
        require(!level.entities.front().set_animal_traits(traits) && fixed.set_animal_traits(traits),
                "an explicit record is distinct from a speed override");
        auto old = fixed;
        fixed.animal().timers.in_love = 0;
        require(fixed.set_animal_health(3.25f, 4.75f) && fixed.set_splash_effects({{0, {{1, 600}}}}) &&
                fixed.set_animal_effect_profile({.detached = 1, .expired_poison = {}}) &&
                fixed.set_animal_attacker({.mob_stamp = 7}) && fixed.animal_traits() == traits &&
                old.animal_health() == 8.f && old.animal_effects().empty(), "shared records detach before updates");
        const auto layout = saving_format(c).value();
        require(layout.wire() == 119 && layout.animal_profile && layout.animal_attacker &&
                decode_column(encode_column(level, 55), home, 55) == level,
                "the origin, attributes and injury source survive one combined column");
        circuit::test::MemoryFilesystem fs;
        const storage::Path root{"/traits"};
        storage::WorldDirectory writer(fs, root, game, c.rules_id, ns);
        writer.checkpoint_columns(c, nullptr, storage::FlatColumns{}).value();
        auto copy = fs.crashed();
        const auto restored = storage::WorldDirectory(copy, root, game, c.rules_id, ns).recover().value().value();
        require(restored.checkpoint == c && restored.notes.empty() && restored.inputs.empty(),
                "cold startup keeps the sparse traits with the whole animal");
        require(fixed.set_animal_attacker({}) && fixed.set_splash_effects({}) &&
                fixed.set_animal_health(8.f, 0.f) && fixed.animal_traits() == traits,
                "the final fraction, modifier and attacker can disappear without losing the traits");
        auto trial = old;
        trial.set_kind(EntityKind::endermite);
        auto fields = trial.fields();
        fields.animal_traits = traits;
        require(!trial.animal_traits().present() && !trial.set_animal_traits(traits) &&
                !trial.restore_fields(trial.kind, fields), "a species change cannot reinterpret livestock traits");
    }
}

CIRCUIT_TEST("animal effect profile checks signed angles and independent gravity flags in both native readers") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = snapshot(game);
        auto& level = c.state.level(ow);
        auto& mobile = level.entities.front();
        auto& held = level.entities.back();
        mobile.animal().no_gravity = true;
        held.animal().no_gravity = false;
        held.velocity = {.125, -.25, .0625};
        held.fall_distance = 2.25;
        const AnimalTraits walk{.mobile = true, .floating = true, .yaw = -179.5f, .pitch = -12.25f};
        const AnimalTraits stay{.held_motion = true, .yaw = -0.f, .pitch = 24.5f};
        require(mobile.set_animal_traits(walk) && held.set_animal_traits(stay) &&
                walk.steering_yaw() == mobile.animal().activity.yaw, "the steering yaw stays normalized");
        const auto column = encode_column(level, 55);
        const auto checkpoint = storage::encode_checkpoint(c);
        require(column.at(11) == std::byte{119} && decode_column(column, home, 55) == level &&
                storage::decode_checkpoint(checkpoint) == c, "preserve signed and normalized angles");
        const auto pattern = circuit::protocol::Writer().u8(81).f32(-179.5f).f32(-12.25f).take();
        const auto probe = [&](const auto& data, auto read) {
            const auto match = std::ranges::search(data, pattern);
            require(match.begin() != data.end(), "flags precede the two binary32 values");
            const auto offset = match.begin() - data.begin();
            const auto reject = [&](unsigned flags, float yaw, float pitch) {
                const auto bytes = circuit::protocol::Writer().u8(flags).f32(yaw).f32(pitch).take();
                auto bad = data;
                std::ranges::copy(bytes, bad.begin() + offset);
                require(!read(bad), "an impossible pose cannot supersede the native record");
            };
            for (unsigned flags : {17, 49, 80, 113, 209}) reject(flags, walk.yaw, walk.pitch);
            reject(81, 0.f, 0.f);
            reject(81, 12.f, walk.pitch);
            reject(81, walk.yaw, -90.125f);
            reject(81, 540.5f, walk.pitch);
            reject(81, std::numeric_limits<float>::quiet_NaN(), walk.pitch);
            reject(81, walk.yaw, std::numeric_limits<float>::infinity());
        };
        probe(column, [](const auto& bytes) { return decode_column(bytes, home, 55); });
        // Mutate the uncompressed payload, then rebuild its envelope.
        // The rejection must come from the record reader.
        const auto raw = storage::checkpoint_body(c);
        const auto prefix = checkpoint.size() - 32 - circuit::protocol::deflate_bytes(raw, 1).size() - 8;
        const auto read = [&](const auto& bytes) {
            const auto packed = circuit::protocol::deflate_bytes(bytes, 1);
            auto sealed = circuit::protocol::Writer().raw(std::span(checkpoint).first(prefix))
                .i64(static_cast<std::int64_t>(packed.size())).raw(packed).take();
            const auto hex = storage::sha256_hex(sealed);
            for (std::size_t i = 0; i < 32; ++i)
                sealed.push_back(static_cast<std::byte>(std::stoi(hex.substr(2 * i, 2), nullptr, 16)));
            return storage::decode_checkpoint(sealed);
        };
        require(read(raw) == c, "the original body survives resealing");
        probe(raw, read);
        const auto before = digest(c.state);
        const auto signed_zero = held;
        require(held.set_animal_traits({.held_motion = true, .pitch = 24.5f}) && held != signed_zero &&
                digest(c.state) != before && encode_column(level, 55) != column, "a signed zero is observable");
        require(!held.set_animal_traits({.mobile = true, .held_motion = true}) &&
                !mobile.set_animal_traits({.mobile = true, .floating = true, .yaw = 180.25f}),
                "only the loaded walking pose may match the saved steering");
    }
}

} // namespace
