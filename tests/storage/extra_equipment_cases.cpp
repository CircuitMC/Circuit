// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/storage/world_directory.hpp>

namespace {
using namespace circuit::test;
namespace storage = circuit::storage;
constexpr circuit::entity::Uuid world{173, 91};

storage::Checkpoint ready(const char* id) {
    storage::Checkpoint c{id, std::string(portal_rules), 9, {}, {}};
    c.state.entity_namespace = world;
    c.state.next_entity_id = 1;
    for (auto dimension : circuit::contracts::level_order) {
        auto& level = c.state.level(dimension);
        for (unsigned n = 1; n < 3; ++n) {
            auto& p = c.state.players.emplace_back();
            p.player = {10 + static_cast<unsigned>(dimension), n};
            auto& a = p.avatar.emplace();
            a.position = {.5, 63, .5};
            a.dimension = dimension;
            level.presences.push_back({p.player, a.position});
        }
        level.chunks.push_back({{}, 1, ChunkLevel::unloaded, 34, 34});
    }
    canonicalize(c.state);
    return c;
}

CIRCUIT_TEST("dispenser equipment and section order remain sparse across checkpoint and column recovery") {
    for (const auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = ready(id);
        const auto original = storage::encode_checkpoint(c);
        const auto original_hash = digest(c.state);
        auto& extra = c.state.players.front().extra_equipment;
        extra[0] = {items::leather_horse_armor, 1};
        extra[1] = {items::saddle, 1};
        const bool modern = c.bundle_id == "java-1.21.8";
        if (modern) {
            const auto body = storage::encode_checkpoint(c);
            require(body.at(11) == std::byte{153} && storage::decode_checkpoint(body) == c &&
                    digest(c.state) != original_hash, "body and saddle without order marker");
        } else {
            require(!storage::detail::saving_format(c), "protocol 769 has no player body or saddle slot");
            extra = {};
        }
        for (auto& level : c.state.levels) level.presences.front().arrival = UINT64_MAX;
        auto ordered = storage::encode_checkpoint(c);
        require(ordered.at(11) == std::byte{154} && (ordered.at(15) == std::byte{153}) == modern &&
                storage::decode_checkpoint(ordered) == c && digest(c.state) != original_hash, "each independent marker");
        for (bool columns : {false, true}) {
            MemoryFilesystem fs;
            const Path path = "/ordered";
            {
                storage::WorldDirectory writer(fs, path, id, c.rules_id, world);
                if (columns) writer.checkpoint_columns(c).value();
                else writer.checkpoint(c).value();
            }
            storage::WorldDirectory reader(fs, path, id, c.rules_id, world);
            const auto loaded = reader.recover();
            require(loaded && *loaded && (**loaded).checkpoint == c, loaded ? "order and equipment recovered" : loaded.error());
        }
        extra = {};
        c.rules_id = player_rules;
        require(!storage::detail::saving_format(c), "section ordering cannot leak into old rules");
        c.rules_id = portal_rules;
        for (auto& level : c.state.levels) level.presences.front().arrival = 0;
        require(storage::encode_checkpoint(c) == original && digest(c.state) == original_hash, "no redundant marker or digest change");
    }
}

CIRCUIT_TEST("dispenser equipment refuses invalid counts, wrong component releases and missing wearer") {
    auto c = ready("java-1.21.8");
    auto& p = c.state.players.front();
    auto& stack = p.extra_equipment[1];
    stack = {items::saddle, 2};
    require(!storage::detail::saving_format(c), "too many saddles");
    stack = {items::saddle, 1, 0, ComponentPatch::make(769, {}, {28}, {})};
    require(!storage::detail::saving_format(c), "foreign patch");
    stack = {items::saddle, 1};
    p.avatar.reset();
    require(!storage::detail::saving_format(c), "offline owner still needs a saved body");
}

CIRCUIT_TEST("dispenser equipment stores bare mob order without adding an equipment record") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = ready(game);
        c.state.time = 39;
        c.state.next_entity_id = 2;
        auto& level = c.state.level(DimensionId::overworld);
        auto& e = level.entities.emplace_back(EntityKind::zombie);
        e.assign_spawn_id({1});
        e.uuid = {8, 1};
        e.position = {.25, 63, .5};
        e.last_tick = 34;
        e.seeded = true;
        e.zombie().can_pick_up_loot = true;
        const auto plain = storage::encode_checkpoint(c);
        const auto old = digest(c.state);
        e.undead().set_arrival(UINT64_MAX);
        const auto ranked = storage::encode_checkpoint(c);
        require(!e.undead().loadout.present() && ranked.at(11) == std::byte{154} &&
                storage::decode_checkpoint(ranked) == c && digest(c.state) != old, "a single ranked mob");
        MemoryFilesystem fs;
        const Path path = "/ordered-mob";
        {
            storage::WorldDirectory writer(fs, path, game, c.rules_id, world);
            writer.checkpoint_columns(c).value();
        }
        storage::WorldDirectory reader(fs, path, game, c.rules_id, world);
        const auto loaded = reader.recover();
        require(loaded && *loaded && (**loaded).checkpoint == c, loaded ? "rank recovered" : loaded.error());
        auto copy = e;
        auto gear = copy.undead().loadout.get();
        gear.equipment[5] = {items::iron_helmet, 1};
        require(copy.undead().loadout.set(gear) && copy.undead().arrival() == UINT64_MAX &&
                !e.undead().loadout.present(), "gear update preserves rank and leaves snapshots alone");
        copy.undead().set_arrival(0);
        require(copy.undead().loadout.get() == gear && e.undead().arrival() == UINT64_MAX, "rank update preserves gear");
        level.presences.front().arrival = UINT64_MAX;
        require(!storage::detail::saving_format(c), "duplicate rank across mob and player");
        level.presences.front().arrival = 0;
        e.zombie().can_pick_up_loot = false;
        require(!storage::detail::saving_format(c), "rank on an ineligible mob");
        e.zombie().can_pick_up_loot = true;
        e.undead().set_arrival(0);
        require(storage::encode_checkpoint(c) == plain && digest(c.state) == old, "legacy bytes without a rank");
    }
}
} // namespace
