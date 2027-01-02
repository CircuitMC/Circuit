// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/storage/world_directory.hpp>
#include <limits>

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

CIRCUIT_TEST("marker 325 keeps how long a client may still load, with one byte per avatar") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = travelers(id);
        const auto plain = storage::encode_checkpoint(c);
        const auto size = storage::checkpoint_body(c).size();
        const auto sum = digest(c.state);
        c.state.players.at(1).avatar->loading = 60;
        const auto kept = storage::encode_checkpoint(c);
        require(kept.at(10) == std::byte{1} && kept.at(11) == std::byte{325 - 256} && plain.at(11) != kept.at(11), "the marker leads");
        require(storage::checkpoint_body(c).size() == size + 3 && storage::decode_checkpoint(kept) == c, "one byte each");
        require(digest(c.state) != sum, "part of the state");
        c.state.players.at(1).avatar->loading = 61;
        bool refused = false;
        try { refused = !storage::decode_checkpoint(storage::encode_checkpoint(c)); } catch (const std::exception&) { refused = true; }
        require(refused, "more than sixty turns");
    }
}

// What earlier builds logged and saved has no word of a client, so nothing
// of the new protection may start in the simulation itself.
CIRCUIT_TEST("a log without the operation of a loading client protects nobody and writes no marker 325") {
    constexpr PlayerKey key{121, 7};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        Checkpoint c{id, std::string(portal_rules), 34, {}, {}};
        c.state.entity_namespace = world_id;
        c.state.next_entity_id = 1;
        const auto world = engine_under_test()(bundle, 34, {}, &c.state);
        Admissions admit;
        world->advance(admit({ticket(1, {0, 0}, 1), place({8, 63, 8}, blocks::stone()),
                              PlayerPresence{key, {8.5, 64, 8.5}}, PlayerMode{key, 0}}));
        world->advance(admit({PlayerHurt{key, 1, static_cast<std::uint8_t>(gameplay::Harm::magic)}}));
        c.state = world->dump();
        const auto& a = c.state.players.at(0).avatar.value();
        require(!a.loading && a.living.health < 20, "harmed in the first turns");
        require(!storage::detail::saving_format(c).value().client_loading, "the earlier format");
        c.state.players.at(0).avatar->loading = 1;
        require(storage::detail::saving_format(c).value().client_loading, "which only a loading client changes");
    }
}

CIRCUIT_TEST("a locked difficulty and a loading client are saved in one world") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = travelers(id);
        for (const auto [locked, loading] : {std::pair{true, 0}, {false, 7}, {true, 7}, {true, 60}}) {
            c.state.difficulty_locked = locked;
            c.state.players.at(2).avatar->loading = static_cast<std::uint8_t>(loading);
            const auto format = storage::detail::saving_format(c).value();
            require(format.difficulty_lock == locked && format.client_loading == (loading != 0), "the markers of what there is");
            const auto back = storage::decode_checkpoint(storage::encode_checkpoint(c));
            require(back == c && back->state.difficulty_locked == locked && back->state.players.at(2).avatar->loading == loading,
                    "both come back");
        }
    }
}

CIRCUIT_TEST("player motion marker 132 preserves the spin weapon and independent recent displacements") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = travelers(id);
        const auto previous = storage::encode_checkpoint(c);
        const auto sum = digest(c.state);
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto legacy = storage::detail::saving_format(c).value();
        const auto body_size = storage::checkpoint_body(c).size();
        auto redundant = legacy;
        redundant.player_motion = true;
        require(!storage::decode_checkpoint(storage::detail::encode_header(c, redundant)), "unused motion marker");
        auto& first = *c.state.players.at(0).avatar;
        auto& second = *c.state.players.at(1).avatar;
        auto& third = *c.state.players.at(2).avatar;
        first.recent_motion = {6, -0., -8};
        const auto moved = storage::encode_checkpoint(c);
        require(moved.at(11) == std::byte{132} && moved.at(15) == std::byte{55} &&
                storage::checkpoint_body(c).size() == body_size + 3 + 3 * sizeof(double) &&
                storage::decode_checkpoint(moved) == c, "length ten and a one-byte absence for each other avatar");
        require(digest(c.state) != sum, "recent motion affects state identity");
        second.spin_ticks = 20;
        second.spin_slot = offhand_slot;
        second.spin_weapon = {items::trident, 1, 17, ComponentPatch::make(bundle.protocol,
            {{0, {std::byte{10}, std::byte{0}}}}, {}, {})};
        third.spin_ticks = 1;
        third.spin_slot = hotbar_first;
        third.spin_weapon = {items::trident, 1, 1};
        third.recent_motion = {.25, -.125, 1.5};
        third.portal.cooldown = 6;
        const auto encoded = storage::encode_checkpoint(c);
        const auto read = storage::decode_checkpoint(encoded);
        require(encoded.at(11) == std::byte{132} && encoded.at(15) == std::byte{77} &&
                encoded.at(19) == std::byte{55} && read == c && storage::encode_checkpoint(*read) == encoded,
                "movement, spin and independent travel extensions");
        require(restore_engine(bundle, c.seed, c.state)->dump() == c.state, "active spin survives a cold engine restore");
        const auto resting = digest(c.state);
        const auto bytes = storage::checkpoint_body(c).size();
        second.spin_motion = {0, -.005, 2.25};
        const auto boosted = storage::encode_checkpoint(c);
        require(storage::checkpoint_body(c).size() == bytes + 3 * sizeof(double), "one displacement vector");
        require(digest(c.state) != resting, "unspent impulse affects state identity");
        require(storage::decode_checkpoint(boosted) == c, "initial Riptide impulse is independent of recent motion");
        require(restore_engine(bundle, c.seed, c.state)->dump() == c.state, "unspent impulse survives cold restore");
        const auto offhand = storage::checkpoint_body(c);
        const auto held = digest(c.state);
        second.spin_slot = offhand_slot - 1;
        const auto main = storage::checkpoint_body(c);
        require(main.size() == offhand.size() && digest(c.state) != held, "the starting hand affects identity");
        std::size_t changed = 0;
        for (std::size_t i = 0; i < main.size(); ++i) {
            if (main[i] == offhand[i]) continue;
            ++changed;
            require(offhand[i] == std::byte{45} && main[i] == std::byte{44}, "the spin slot occupies one byte");
        }
        require(changed == 1 && storage::decode_checkpoint(storage::encode_checkpoint(c)) == c, "last hotbar slot");
        second.spin_slot = offhand_slot;
        for (bool columns : {false, true}) {
            MemoryFilesystem files;
            const Path path = "/spin";
            {
                WorldDirectory writer(files, path, id, c.rules_id, world_id);
                require(!writer.recover().value(), "empty world");
                if (columns) writer.checkpoint_columns(c).value();
                else writer.checkpoint(c).value();
            }
            WorldDirectory reader(files, path, id, c.rules_id, world_id);
            const auto got = reader.recover();
            require(got && *got && (**got).checkpoint == c, got ? "full spin state" : got.error());
        }
        bool refused{};
        try { (void)storage::detail::encode_header(c, legacy); }
        catch (const std::invalid_argument&) { refused = true; }
        require(refused, "an earlier envelope cannot discard motion");
        for (auto& p : c.state.players) p.avatar->clear_motion();
        third.portal.cooldown = 0;
        require(storage::encode_checkpoint(c) == previous && digest(c.state) == sum, "old bytes and digest restored");
    }
}

CIRCUIT_TEST("player motion refuses a foreign spin weapon, stale timer, invalid speed or earlier rules") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        for (int k = 0; k < 18; ++k) {
            auto c = travelers(id);
            auto& a = *c.state.players.front().avatar;
            a.spin_ticks = 1;
            a.spin_slot = hotbar_first;
            a.spin_weapon = {items::trident, 1, 3};
            switch (k) {
            case 0: a.recent_motion.x = 512.001; break;
            case 1: a.recent_motion.y = std::numeric_limits<double>::quiet_NaN(); break;
            case 2: a.recent_motion.z = std::numeric_limits<double>::infinity(); break;
            case 3: a.spin_ticks = 21; break;
            case 4: a.spin_ticks = 0; break;
            case 5: a.spin_weapon = {}; break;
            case 6: a.spin_weapon.item = items::bow; break;
            case 7: a.spin_weapon.count = 2; break;
            case 8:
                a.spin_weapon.components = ComponentPatch::make(bundle.protocol == 769 ? 772 : 769,
                    {{0, {std::byte{10}, std::byte{0}}}}, {}, {});
                break;
            case 9: c.rules_id = player_rules; break;
            case 10: a.spin_slot = hotbar_first - 1; break;
            case 11: a.spin_slot = offhand_slot + 1; break;
            case 12: a.spin_slot = 0; break;
            case 13: a.spin_ticks = 0; a.spin_weapon = {}; break;
            case 14: a.spin_motion.z = 2.25; break;
            case 15: a.spin_ticks = 20; a.spin_motion.z = 194; break;
            case 16: a.spin_ticks = 20; a.spin_motion.x = std::numeric_limits<double>::quiet_NaN(); break;
            case 17: a.clear_motion(); a.spin_motion.y = -.005; break;
            }
            require(!storage::detail::saving_format(c), "reject incompatible motion before publication");
        }
    }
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
        for (const auto& [x, fine] : {std::pair{-5.5, true}, {4.5, true}, {5.5, false}, {-12.5, false}}) {
            auto other = a;
            other.position.x = x;
            require(gameplay::living::valid(other) == fine, "a sleeper lies in the bed or beside a vehicle near it");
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

CIRCUIT_TEST("vertical motion marker 138 preserves pending fall without a displacement or a spin") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = travelers(id);
        const auto old = storage::encode_checkpoint(c);
        const auto old_digest = digest(c.state);
        const auto bytes = storage::checkpoint_body(c).size();
        auto& first = *c.state.players.at(0).avatar;
        first.vertical_motion = -1.554418620911162;
        auto layout = storage::detail::saving_format(c).value();
        require(layout.vertical_motion && layout.player_motion, "fall extends player motion");
        layout.player_motion = false;
        require(!layout.valid(), "cannot omit motion byte");
        auto encoded = storage::encode_checkpoint(c);
        require(encoded.at(11) == std::byte{138} && encoded.at(15) == std::byte{132} &&
                storage::checkpoint_body(c).size() == bytes + 3 + sizeof(double) &&
                storage::decode_checkpoint(encoded) == c, "one fall among three players");
        require(digest(c.state) != old_digest, "fall affects state identity");
        encoded.erase(encoded.begin() + 8, encoded.begin() + 12);
        require(!storage::decode_checkpoint(encoded), "previous motion layout rejects an unmarked fall");
        c.state.players.at(1).avatar->recent_motion.z = .25;
        for (bool columns : {false, true}) {
            MemoryFilesystem files;
            const Path path = "/fall";
            {
                WorldDirectory writer(files, path, id, c.rules_id, world_id);
                if (columns) writer.checkpoint_columns(c).value();
                else writer.checkpoint(c).value();
            }
            WorldDirectory reader(files, path, id, c.rules_id, world_id);
            const auto got = reader.recover();
            require(got && *got && (**got).checkpoint == c, got ? "fall state recovered" : got.error());
        }
        for (double v : {1., -4.01, -std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()}) {
            first.vertical_motion = v;
            require(!storage::detail::saving_format(c), "invalid fall refused");
        }
        for (auto& p : c.state.players) p.avatar->clear_motion();
        require(storage::encode_checkpoint(c) == old && digest(c.state) == old_digest, "older bytes and digest restored");
    }
}
} // namespace
