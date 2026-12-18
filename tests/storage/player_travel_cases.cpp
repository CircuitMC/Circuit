// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/storage/world_directory.hpp>

namespace {
using namespace circuit::test;
namespace storage = circuit::storage;
namespace gameplay = circuit::gameplay;
using storage::Checkpoint;
using storage::WorldDirectory;
constexpr auto overworld = DimensionId::overworld, nether = DimensionId::the_nether, end = DimensionId::the_end;
constexpr circuit::entity::Uuid world_id{36, 41};

Checkpoint travelers(const char* id) {
    Checkpoint c{id, std::string(portal_rules), 34, {}, {}};
    auto& s = c.state;
    s.entity_namespace = world_id;
    s.next_entity_id = 1;
    for (auto d : circuit::contracts::level_order) {
        auto& p = s.players.emplace_back();
        p.player = {121, static_cast<unsigned>(d) + 1};
        auto& a = p.avatar.emplace();
        a.dimension = d;
        a.position = {-3.5, 67., 18.5};
        s.level(d).chunks.push_back({{-1, 1}, 1, ChunkLevel::unloaded, 34, 34});
    }
    return c;
}

CIRCUIT_TEST("portal progress, interrupted credits and death locations survive full and split world saves") {
    for (const auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = travelers(id);
        const auto clean = c;
        const auto prior = storage::encode_checkpoint(c);
        require(prior.at(11) == std::byte{55}, "ordinary avatars retain the base encoding");
        auto& p = c.state.players;
        p[0].avatar->portal = {12, 0, BlockPos{-4, 67, 18}};
        p[0].avatar->last_death = gameplay::DeathLocation{nether, {-12, 80, 6}};
        p[1].avatar->portal.cooldown = 10;
        p[1].avatar->seen_credits = true;
        p[2].avatar->awaiting_credits = true;
        const auto bytes = storage::encode_checkpoint(c);
        require(bytes.at(11) == std::byte{77} && bytes.at(15) == std::byte{55} && storage::decode_checkpoint(bytes) == c,
                "three independent player records with one outer marker");
        require(digest(clean.state) != digest(c.state), "travel history affects state identity");
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        require(restore_engine(bundle, c.seed, c.state)->dump() == c.state, "engine restore");
        for (bool columns : {false, true}) {
            const Path root = "/player-travel";
            MemoryFilesystem files;
            {
                WorldDirectory world(files, root, id, c.rules_id, world_id);
                require(!world.recover().value(), "new world");
                if (columns) world.checkpoint_columns(c).value();
                else world.checkpoint(c).value();
            }
            WorldDirectory world(files, root, id, c.rules_id, world_id);
            const auto got = world.recover();
            require(got && *got && (**got).checkpoint == c, got ? "all histories restored" : got.error());
        }
        c.state.players = clean.state.players;
        require(storage::encode_checkpoint(c) == prior, "removing the last history restores the old bytes");
    }
}

CIRCUIT_TEST("invalid, redundant and incompatible player travel histories fail closed") {
    const auto saved = travelers("java-1.21.8");
    auto marked = storage::detail::saving_format(saved).value();
    marked.avatar_travel = true;
    require(!storage::decode_checkpoint(storage::detail::encode_header(saved, marked)), "redundant marker");
    const auto reject = [&](auto update) {
        auto c = saved;
        update(*c.state.players.front().avatar);
        bool refused{};
        try { (void)storage::encode_checkpoint(c); }
        catch (const std::invalid_argument&) { refused = true; }
        require(refused, "invalid player history");
    };
    reject([](auto& p) { p.portal.charge = -1; });
    reject([](auto& p) { p.portal.cooldown = 11; });
    reject([](auto& p) { p.portal = {1, 1}; });
    reject([](auto& p) { p.portal.nether_entry = BlockPos{0, 320, 0}; });
    reject([](auto& p) { p.portal = {0, 0, BlockPos{0, 75, 0}, true}; });
    reject([](auto& p) { p.dimension = end; p.portal.charge = 1; });
    reject([](auto& p) { p.dimension = nether; p.portal.end_entry = true; });
    reject([](auto& p) { p.last_death = gameplay::DeathLocation{DimensionId{9}, {0, 75, 0}}; });
    reject([](auto& p) { p.awaiting_credits = true; });
    auto legacy = saved;
    legacy.state.players.front().avatar->portal.cooldown = 10;
    legacy.rules_id = player_rules;
    require(!storage::detail::saving_format(legacy), "old player rules cannot carry the new semantics");
    const auto& old = **BundleRegistry::select_for_replay(saved.bundle_id, player_rules);
    bool refused{};
    try { (void)restore_engine(old, legacy.seed, legacy.state); }
    catch (const std::invalid_argument&) { refused = true; }
    require(refused, "old engine rejects the record before ticking");
}
} // namespace
