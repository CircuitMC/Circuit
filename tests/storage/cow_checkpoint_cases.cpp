// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "memory_fs.hpp"
#include <circuit/storage/world_directory.hpp>

namespace {
using circuit::test::require;
using namespace circuit::gameplay;
namespace storage = circuit::storage;
namespace contracts = circuit::contracts;
using storage::Checkpoint;
using namespace storage::detail;
using animal::CowOrigin;
using animal::CowDecision;
constexpr auto ow = contracts::DimensionId::overworld;
constexpr contracts::ChunkKey home{ow, {0, 0}};
constexpr circuit::entity::Uuid ns{44, 55};

Checkpoint herd(const char* id) {
    Checkpoint c{id, std::string(contracts::portal_rules), 41, {}, {}};
    c.state.entity_namespace = ns;
    c.state.next_entity_id = 4;
    c.state.time = 39;
    auto& l = c.state.level(ow);
    l.chunks.push_back({home.pos, 1, ChunkLevel::unloaded, 34, 34});
    for (std::uint64_t n = 1; n <= 3; ++n) {
        auto& e = l.entities.emplace_back(EntityKind::cow);
        e.assign_spawn_id({n});
        e.uuid = {8, n};
        e.position = {2.0 * static_cast<double>(n), -60, 0.5};
        auto& a = e.animal();
        a.no_gravity = n != 3;
        a.timers.no_ai = n == 2;
        a.timers.age = n == 3 ? -24000 : 0;
        a.timers.in_love = n == 3 ? 0 : 561;
        if (n == 1) a.activity = {{8, 2}, CowOrigin::controlled, CowDecision::skip, 38};
        if (n == 3) a.activity.origin = CowOrigin::born;
    }
    return c;
}

CIRCUIT_TEST("cow activity has its own column marker and a distinct digest for each timer and target") {
    auto c = herd("java-1.21.4");
    const auto prior = digest(c.state);
    auto& l = c.state.level(ow);
    const auto bytes = encode_column(l, 55);
    require(bytes.at(11) == std::byte{63} && bytes.at(15) == std::byte{58} && bytes.at(19) == std::byte{55},
            "activity wraps animal data only when needed");
    require(decode_column(bytes, home, 55) == l && !decode_column(bytes, home, 54), "strict identity domain");
    const auto before = l.entities.front().animal().activity;
    const auto check_change = [&](auto edit) {
        auto& a = l.entities.front().animal().activity;
        edit(a);
        const auto changed = encode_column(l, 55);
        require(changed != bytes && digest(c.state) != prior && decode_column(changed, home, 55) == l,
                "saved behavior affects equality and digest");
        a = before;
    };
    check_change([](auto& a) { ++a.elapsed; });
    check_change([](auto& a) { ++a.target.high; });
    check_change([](auto& a) { a.next = CowDecision::evaluate; });
    check_change([](auto& a) { a.restart(); });
    auto hidden = bytes;
    hidden.erase(hidden.begin() + 8, hidden.begin() + 12);
    require(!decode_column(hidden, home, 55), "payload cannot hide in plain 58");
    auto repeated = bytes;
    repeated.insert(repeated.begin() + 8, bytes.begin() + 8, bytes.begin() + 12);
    require(!decode_column(repeated, home, 55), "duplicate activity marker");
    auto old = l;
    old.entities.erase(old.entities.begin());
    old.entities.pop_back();
    const auto legacy = encode_column(old, 55);
    require(legacy.at(11) == std::byte{58} && decode_column(legacy, home, 55) == old, "stationary peer unchanged");
}

CIRCUIT_TEST("cow activity survives a full and mixed generation without becoming a legacy animal") {
    using circuit::test::MemoryFilesystem;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = herd(id);
        auto& level = c.state.level(ow);
        level.chunks.push_back({{1, 0}, 1, ChunkLevel::unloaded, 34, 34});
        level.entities.front().animal().love_cause = contracts::PlayerKey{33, 17};
        const auto marker = saving_format(c).value();
        require(marker.cow_activity && marker.feeding && marker.animals && marker.base == 55, "independent animal extensions");
        const auto bytes = storage::encode_checkpoint(c);
        require(storage::decode_checkpoint(bytes) == c, "full authority including phase and birth mode");
        auto previous = c;
        previous.rules_id = contracts::player_rules;
        require(!saving_format(previous) && !storage::decode_checkpoint(encode_header(previous, marker)),
                "v14 cannot carry the optional marker");
        const auto root = storage::Path{"/herd"};
        MemoryFilesystem fs;
        storage::WorldDirectory writer(fs, root, id, c.rules_id, ns);
        writer.checkpoint_columns(c, nullptr, storage::FlatColumns{}).value();
        writer.append({40, {}}, true).value();
        auto copy = fs.crashed();
        const auto recovered = storage::WorldDirectory(copy, root, id, c.rules_id, ns).recover().value().value();
        require(recovered.checkpoint == c && recovered.inputs == std::vector<contracts::TickInput>{{40, {}}} &&
                recovered.notes.empty(), "crash recovery must not reset a pending goal");
    }
}

CIRCUIT_TEST("a falling offspring still needs an owned column and a valid birth record") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = herd(id);
        auto& e = c.state.level(ow).entities.back();
        e.position.y = -65.25;
        e.velocity.y = -0.5;
        const auto bytes = storage::encode_checkpoint(c);
        require(storage::decode_checkpoint(bytes) == c, "restore the original birth profile below the floor");
        const auto reject = [&](auto change) {
            auto invalid = c;
            change(invalid.state.level(ow));
            require(!saving_format(invalid), "out of profile");
        };
        reject([](auto& l) { l.entities.at(1).position.y = -65; });
        reject([](auto& l) { l.entities.front().position.y = -65; });
        reject([](auto& l) { l.entities.back().position.y = 320; });
        reject([](auto& l) { l.entities.back().position.y = -131137; });
        reject([](auto& l) { l.entities.back().on_ground = true; });
        reject([](auto& l) { l.entities.back().position.x = 16; });
        e.position.y = -64;
        require(saving_format(c).has_value(), "exact floor is still in the world");
    }
}
} // namespace
