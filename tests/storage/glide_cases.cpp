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
constexpr circuit::entity::Uuid world_id{48, 114};
constexpr auto ow = DimensionId::overworld;

storage::Checkpoint airborne(const char* id) {
    storage::Checkpoint c{id, std::string(portal_rules), 4, {}, {}};
    auto& s = c.state;
    s.entity_namespace = world_id;
    s.next_entity_id = 1;
    for (auto d : circuit::contracts::level_order) {
        auto& p = s.players.emplace_back();
        p.player = {831, static_cast<unsigned>(d) + 1};
        auto& a = p.avatar.emplace();
        a.dimension = d;
        a.position = {.5, 78, 3.5};
        s.level(d).chunks.push_back({{}, 1, ChunkLevel::unloaded, 34, 34});
    }
    auto& e = s.level(ow).entities.emplace_back(EntityKind::firework_rocket);
    e.id = {s.next_entity_id++};
    e.uuid = {211, 998};
    e.seeded = true;
    e.own_random = 44131;
    e.position = {.5, 78, 3.5};
    e.velocity = {.00025, .05, -.00025};
    auto& r = e.rocket();
    r.owner = s.players.front().player;
    r.projectile = {gameplay::items::firework_rocket, 5, 0, {}};
    r.lifetime = 24;
    return c;
}

CIRCUIT_TEST("glide markers 145 and 146 preserve independent player and rocket lifetimes") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = airborne(id);
        auto& a = *c.state.players.front().avatar;
        auto& r = c.state.level(ow).entities.front().rocket();
        const auto old = storage::encode_checkpoint(c);
        const auto hash = digest(c.state);
        require(old.at(11) == std::byte{128}, "no glide state in the old rocket record");
        a.glide.emplace();
        auto single = storage::encode_checkpoint(c);
        require(single.at(11) == std::byte{145} && single.at(15) == std::byte{132} &&
                storage::decode_checkpoint(single) == c && digest(c.state) != hash, "first player turn without movement");
        auto format = storage::detail::saving_format(c).value();
        format.player_motion = false;
        require(!format.valid(), "cannot omit motion parent marker");
        a.glide->wear_ticks = 19;
        a.glide->motion = {.125, -.2, 1.25};
        c.state.players.back().avatar->glide.emplace();
        c.state.players.back().avatar->vertical_motion = -3.5;
        const auto airborne_hash = digest(c.state);
        r.attached = true;
        require(digest(c.state) != airborne_hash, "the live attachment contributes to identity");
        auto packed = storage::encode_checkpoint(c);
        require(packed.at(11) == std::byte{146} && packed.at(15) == std::byte{145} &&
                packed.at(19) == std::byte{138} && storage::decode_checkpoint(packed) == c, "nested extension order");
        packed.erase(packed.begin() + 8, packed.begin() + 12);
        require(!storage::decode_checkpoint(packed), "unmarked attachment");
        format = storage::detail::saving_format(c).value();
        format.rockets = false;
        require(!format.valid(), "cannot omit rocket marker");
        for (bool columns : {false, true}) {
            MemoryFilesystem files;
            const Path path = "/wing";
            {
                storage::WorldDirectory writer(files, path, id, c.rules_id, world_id);
                if (columns) writer.checkpoint_columns(c).value();
                else writer.checkpoint(c).value();
            }
            storage::WorldDirectory reader(files, path, id, c.rules_id, world_id);
            const auto got = reader.recover();
            require(got && *got && (**got).checkpoint == c, got ? "airborne state recovered" : got.error());
        }
        for (auto& p : c.state.players) p.avatar->clear_motion();
        packed = storage::encode_checkpoint(c);
        require(packed.at(11) == std::byte{146} && packed.at(15) == std::byte{128} &&
                storage::decode_checkpoint(packed) == c, "rocket survives landing");
        r.attached = false;
        require(storage::encode_checkpoint(c) == old && digest(c.state) == hash, "legacy bytes and identity restored");
    }
}

CIRCUIT_TEST("glide markers reject malformed motion, missing owner and legacy worlds") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = airborne(id);
        auto& a = *c.state.players.front().avatar;
        auto& r = c.state.level(ow).entities.front().rocket();
        a.glide.emplace().wear_ticks = 20;
        require(!storage::detail::saving_format(c), "noncanonical wear phase");
        a.glide->wear_ticks = 0;
        for (double x : {11., std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
            a.glide->motion.x = x;
            require(!storage::detail::saving_format(c), "bad glide velocity");
        }
        a.glide->motion = {};
        r.attached = true;
        r.angled = true;
        require(!storage::detail::saving_format(c), "crossbow round cannot attach");
        r.angled = false;
        const auto owner = r.owner;
        r.owner = {};
        require(!storage::detail::saving_format(c), "attached round requires an owner");
        r.owner = owner;
        c.state.level(ow).entities.clear();
        c.rules_id = player_rules;
        require(!storage::detail::saving_format(c), "old rules cannot save a glide");
    }
}
} // namespace
