// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "memory_fs.hpp"
#include <circuit/storage/world_directory.hpp>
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
        require(!saving_format(c), "a calf cannot enter the walking profile");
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
        actor.on_ground = true;
        require(!saving_format(c), "below-floor walking cow cannot be grounded");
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
            refused = false;
            try { (void)encode_column(l, 55); }
            catch (const std::invalid_argument&) { refused = true; }
            require(refused, "a partial void hit is not a supported injury");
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
} // namespace
