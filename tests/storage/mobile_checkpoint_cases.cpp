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

} // namespace
