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

CIRCUIT_TEST("individual spawn points follow their own players and preserve older checkpoint layouts") {
    for (const auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = travelers(id);
        auto& p = c.state.players;
        p[1].avatar->last_death = gameplay::DeathLocation{nether, {-7, 81, 3}};
        const auto prior = storage::encode_checkpoint(c);
        auto redundant = storage::detail::saving_format(c).value();
        redundant.player_spawn = true;
        require(!storage::decode_checkpoint(storage::detail::encode_header(c, redundant)), "no redundant marker");
        redundant.avatar_travel = false;
        require(!redundant.valid(), "spawn data requires avatar travel");
        const auto before = digest(c.state);
        p[0].avatar->respawn = gameplay::RespawnPoint{nether, {-7, 350, 3}, -55.f, true};
        p[1].avatar->respawn = gameplay::RespawnPoint{overworld, {-4, -60, 6}, 35.f, false};
        const auto bytes = storage::encode_checkpoint(c);
        require(bytes.at(11) == std::byte{81} && bytes.at(15) == std::byte{77} &&
                bytes.at(19) == std::byte{55} && storage::decode_checkpoint(bytes) == c,
                "mixed forced, block and absent spawn points");
        auto mangled = bytes;
        mangled.erase(mangled.begin() + 8, mangled.begin() + 12);
        require(!storage::decode_checkpoint(mangled), "spawn flag without marker");
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        require(restore_engine(bundle, c.seed, c.state)->dump() == c.state, "recover personal spawns");
        const auto marked = digest(c.state);
        require(marked != before, "points affect the world digest");
        auto& point = *p[1].avatar->respawn;
        point.angle = -55.f;
        require(marked != digest(c.state), "yaw affects the world digest");
        point.angle = 35.f;
        point.forced = true;
        require(marked != digest(c.state), "forced respawn affects the world digest");
        point.forced = false;
        for (bool split : {false, true}) {
            const Path root = "/player-spawn";
            MemoryFilesystem files;
            {
                WorldDirectory world(files, root, id, c.rules_id, world_id);
                require(!world.recover().value(), "start empty");
                if (split) world.checkpoint_columns(c).value();
                else world.checkpoint(c).value();
            }
            WorldDirectory world(files, root, id, c.rules_id, world_id);
            const auto got = world.recover();
            require(got && *got && (**got).checkpoint == c, got ? "mixed points restored" : got.error());
        }
        for (auto invalid : {gameplay::RespawnPoint{end, {}, 0, false}, {nether, {0, 256, 0}, 0, false},
                             {overworld, {0, -65, 0}, 0, false}, {overworld, {}, -0.f, true},
                             {overworld, {}, 180.f, true}, {DimensionId{9}, {}, 0, true}}) {
            point = invalid;
            require(!gameplay::living::valid(*p[1].avatar), "invalid personal spawn");
        }
        p[0].avatar->respawn.reset();
        p[1].avatar->respawn.reset();
        require(storage::encode_checkpoint(c) == prior, "original marker 77 restored byte for byte");
    }
}


CIRCUIT_TEST("saved sleep progress and the short wake interval have a canonical optional marker") {
    for (const auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = travelers(id);
        auto& a = *c.state.players.front().avatar;
        const BlockPos pillow{-4, 67, 18};
        a.respawn = gameplay::RespawnPoint{overworld, pillow, 35, false};
        a.position = {-3.5, 67.6875, 18.5};
        c.state.level(overworld).presences.push_back({c.state.players.front().player, a.position, false});
        const auto prior = storage::encode_checkpoint(c);
        auto marker = storage::detail::saving_format(c).value();
        marker.player_sleep = true;
        require(!storage::decode_checkpoint(storage::detail::encode_header(c, marker)), "reject an unused sleep layer");
        marker.avatar_travel = false;
        require(!marker.valid(), "bed history needs the travel table");
        const auto baseline = digest(c.state);
        a.sleeping_at = pillow;
        a.sleep_timer = 100;
        const auto bytes = storage::encode_checkpoint(c);
        require(bytes.at(11) == std::byte{84} && bytes.at(15) == std::byte{81} && bytes.at(19) == std::byte{77} &&
                storage::decode_checkpoint(bytes) == c && digest(c.state) != baseline, "a sleeping player and a point");
        auto shortened = bytes;
        shortened.erase(shortened.begin() + 8, shortened.begin() + 12);
        require(!storage::decode_checkpoint(shortened), "sleep flag without marker");
        for (bool split : {false, true}) {
            const Path path = "/sleeping";
            MemoryFilesystem files;
            {
                WorldDirectory world(files, path, id, c.rules_id, world_id);
                require(!world.recover().value(), "empty world");
                if (split) world.checkpoint_columns(c).value();
                else world.checkpoint(c).value();
            }
            WorldDirectory world(files, path, id, c.rules_id, world_id);
            const auto got = world.recover();
            require(got && *got && (**got).checkpoint == c, got ? "sleep progress survived" : got.error());
        }
        a.sleep_timer = 101;
        require(!gameplay::living::valid(a), "only wake progress can exceed 100");
        a.sleeping_at.reset();
        require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c, "the wake timer is saved alone");
        for (auto bad : {1, 99, 110, 255}) {
            a.sleep_timer = static_cast<std::uint8_t>(bad);
            require(!gameplay::living::valid(a), "malformed wake progress");
        }
        a.sleep_timer = 0;
        require(storage::encode_checkpoint(c) == prior, "ordinary saves are unchanged");
    }
}

CIRCUIT_TEST("adventure checkpoints require v15 and mark only snapshots with an adventure player") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = travelers(id);
        const auto previous = storage::encode_checkpoint(c);
        auto marked = storage::detail::saving_format(c).value();
        marked.adventure = true;
        require(!storage::decode_checkpoint(storage::detail::encode_header(c, marked)), "redundant adventure marker");
        const auto original = c.state.players.front().avatar->game_mode;
        c.state.players.front().avatar->game_mode = 2;
        const auto bytes = storage::encode_checkpoint(c);
        require(bytes.at(11) == std::byte{88} && bytes.at(15) == std::byte{55} &&
                storage::decode_checkpoint(bytes) == c, "no travel extension needed");
        auto stripped = bytes;
        stripped.erase(stripped.begin() + 8, stripped.begin() + 12);
        require(!storage::decode_checkpoint(stripped), "the old layout cannot hide a new mode");
        auto legacy = c;
        legacy.rules_id = player_rules;
        require(!storage::detail::saving_format(legacy), "a v14 writer cannot emit the marker");
        const auto& old = **BundleRegistry::select_for_replay(id, player_rules);
        bool refused{};
        try { (void)restore_engine(old, c.seed, c.state); }
        catch (const std::invalid_argument&) { refused = true; }
        require(refused, "old engine refuses an adventure avatar");
        c.state.players.front().avatar->portal.cooldown = 7;
        const auto nested = storage::encode_checkpoint(c);
        require(nested.at(11) == std::byte{88} && nested.at(15) == std::byte{77} &&
                storage::decode_checkpoint(nested) == c, "adventure wraps travel");
        for (bool columns : {false, true}) {
            MemoryFilesystem files;
            const Path root = "/adventure";
            {
                WorldDirectory world(files, root, id, c.rules_id, world_id);
                require(!world.recover().value(), "empty directory");
                if (columns) world.checkpoint_columns(c).value();
                else world.checkpoint(c).value();
            }
            WorldDirectory world(files, root, id, c.rules_id, world_id);
            require(world.recover().value().value().checkpoint == c, "full and column recovery");
        }
        c.state.players.front().avatar->portal.cooldown = 0;
        c.state.players.front().avatar->game_mode = original;
        require(previous == storage::encode_checkpoint(c), "last adventure player left the mode");
    }
}
} // namespace
