// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/entity/identity.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/storage/world_directory.hpp>
#include <set>

namespace {
using namespace circuit::test;
namespace storage = circuit::storage;
namespace protocol = circuit::protocol;
using namespace storage::detail;
constexpr ChunkKey home{DimensionId::overworld, {}};
constexpr PlayerKey owner{0x1122334455667788ULL, 0x99aabbccddeeff00ULL};

storage::Checkpoint tridents(const char* version) {
    storage::Checkpoint world{version, std::string(portal_rules), 72, {}, {}};
    world.state.entity_namespace = circuit::entity::Uuid{31, 54};
    world.state.next_entity_id = 2;
    auto& level = world.state.level(home.dimension);
    level.chunks.push_back({home.pos, 1, ChunkLevel::unloaded, 34, 34});
    auto& t = level.entities.emplace_back(EntityKind::trident);
    t.assign_spawn_id({1});
    t.uuid = {38, 91};
    t.seeded = true;
    t.own_random = 719391;
    t.position = {4.25, 72.125, 0.5};
    t.velocity = {.0625, -.05, 2.5};
    auto& flight = t.trident();
    flight.owner = owner;
    flight.projectile = {items::trident, 1, 193};
    flight.pickup = 1;
    flight.left_owner = flight.launched = true;
    flight.yaw = -0.0f;
    flight.pitch = -34.25f;
    return world;
}

CIRCUIT_TEST("dragon flight samples and steering survive column handoff under marker 180") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = tridents(id);
        const auto before = storage::encode_checkpoint(c);
        auto& level = c.state.level(home.dimension);
        auto& actor = level.entities.emplace_back(EntityKind::ender_dragon);
        actor.assign_spawn_id({2});
        c.state.next_entity_id = 3;
        actor.uuid = {256, 88};
        actor.position = {4.5, 70., .5};
        actor.tick_count = 44;
        auto& d = actor.dragon();
        d.phase = circuit::gameplay::DragonPhase::strafe;
        d.target = {0x8000000000000000ULL, 15};
        d.healing = {236, 1};
        d.has_waypoint = true;
        d.waypoint = {14.5, 81.25, -40};
        for (int i = 0; i < 43; ++i) {
            d.yaw = -90.f + i;
            d.remember(50. + i * .5);
        }
        auto encoded = storage::encode_checkpoint(c);
        require(encoded.at(11) == std::byte{180} && storage::decode_checkpoint(encoded) == c &&
                d.past(5, 0).height == 68.5, "wrapped samples");
        auto copy = c;
        d.turn = 0.25f;
        require(copy != c && digest(c.state) != digest(copy.state), "copy owns its own history");
        encoded.erase(encoded.begin() + 8, encoded.begin() + 12);
        require(!storage::decode_checkpoint(encoded), "cannot discard the dragon marker");
        MemoryFilesystem files;
        const Path path = "/dragon";
        {
            storage::WorldDirectory out(files, path, id, c.rules_id, *c.state.entity_namespace);
            out.checkpoint_columns(c).value();
        }
        storage::WorldDirectory in(files, path, id, c.rules_id, *c.state.entity_namespace);
        const auto restored = in.recover();
        require(restored && *restored && (**restored).checkpoint == c, "restored dragon");
        d.samples = 33;
        require(!saving_format(c), "corrupt sample count");
        level.entities.pop_back();
        c.state.next_entity_id = 2;
        require(storage::encode_checkpoint(c) == before, "last dragon removes the prefix");
    }
}

CIRCUIT_TEST("End crystals retain their beam, orientation and flags under marker 174") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = tridents(id);
        const auto before = storage::encode_checkpoint(c);
        auto& level = c.state.level(home.dimension);
        auto& gem = level.entities.emplace_back(EntityKind::end_crystal);
        gem.assign_spawn_id({2});
        c.state.next_entity_id = 3;
        gem.uuid = {256, 88};
        gem.position = {4.5, 70., .5};
        gem.tick_count = 5;
        gem.seeded = true;
        gem.crystal() = {BlockPos{-43, -10, 29}, 125.5f, -3, false, true};
        auto encoded = storage::encode_checkpoint(c);
        require(encoded.at(11) == std::byte{174} && encoded.at(15) == std::byte{131} &&
                storage::decode_checkpoint(encoded) == c, "End crystal and trident");
        encoded.erase(encoded.begin() + 8, encoded.begin() + 12);
        require(!storage::decode_checkpoint(encoded), "cannot discard End crystal marker");
        const auto sum = digest(c.state);
        gem.crystal().beam.reset();
        require(digest(c.state) != sum, "beam target is part of the simulation");
        for (bool columns : {false, true}) {
            MemoryFilesystem files;
            const Path path = "/crystal";
            {
                storage::WorldDirectory out(files, path, id, c.rules_id, *c.state.entity_namespace);
                if (columns) out.checkpoint_columns(c).value();
                else out.checkpoint(c).value();
            }
            storage::WorldDirectory in(files, path, id, c.rules_id, *c.state.entity_namespace);
            const auto restored = in.recover();
            require(restored && *restored && (**restored).checkpoint == c, "restored beamless crystal");
        }
        gem.crystal().beam = BlockPos{0, 2048, 0};
        require(!saving_format(c), "bad beam height");
        gem.crystal().beam.reset();
        gem.seeded = false;
        require(!saving_format(c), "unseeded crystal");
        level.entities.pop_back();
        c.state.next_entity_id = 2;
        require(storage::encode_checkpoint(c) == before, "last End crystal removes the prefix");
    }
}

CIRCUIT_TEST("lightning marker 140 retains flash timing and its random stream in full and column saves") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = tridents(id);
        const auto before = storage::encode_checkpoint(c);
        auto& level = c.state.level(home.dimension);
        auto& bolt = level.entities.emplace_back(EntityKind::lightning_bolt);
        bolt.assign_spawn_id({2});
        c.state.next_entity_id = 3;
        bolt.uuid = {256, 88};
        bolt.position = {4.5, 70., .5};
        bolt.tick_count = 5;
        bolt.lightning() = {125.5f, -3, 2};
        auto encoded = storage::encode_checkpoint(c);
        require(encoded.at(11) == std::byte{140} && encoded.at(15) == std::byte{131} &&
                storage::decode_checkpoint(encoded) == c, "pending flash between bursts");
        encoded.erase(encoded.begin() + 8, encoded.begin() + 12);
        require(!storage::decode_checkpoint(encoded), "cannot discard lightning marker");
        const auto sum = digest(c.state);
        ++bolt.lightning().life;
        require(digest(c.state) != sum, "flash clock belongs to the simulation");
        for (bool columns : {false, true}) {
            MemoryFilesystem files;
            const Path path = "/bolt";
            {
                storage::WorldDirectory out(files, path, id, c.rules_id, *c.state.entity_namespace);
                if (columns) out.checkpoint_columns(c).value();
                else out.checkpoint(c).value();
            }
            storage::WorldDirectory in(files, path, id, c.rules_id, *c.state.entity_namespace);
            const auto restored = in.recover();
            require(restored && *restored && (**restored).checkpoint == c, "restored discharge");
        }
        const auto saved = bolt;
        for (int i = 0; i < 7; ++i) {
            switch (i) {
            case 0: bolt.lightning().yaw = 360; break;
            case 1: bolt.lightning().flashes = 4; break;
            case 2: bolt.lightning().life = -10; break;
            case 3: bolt.lightning().flashes = 0; break;
            case 4: bolt.velocity.z = 1; break;
            case 5: bolt.seeded = false; break;
            default: bolt.lightning() = {}; break;
            }
            require(!saving_format(c), "reject an impossible discharge");
            bolt = saved;
        }
        level.entities.pop_back();
        c.state.next_entity_id = 2;
        require(storage::encode_checkpoint(c) == before, "last removal restores legacy bytes");
    }
}

CIRCUIT_TEST("trident marker 131 preserves player and mob ownership, impacts, stack wear and return state") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = tridents(id);
        auto& level = c.state.level(home.dimension);
        auto& t = level.entities.front().trident();
        const auto version = BundleRegistry::select_for_replay(id, portal_rules).value()->protocol;
        t.projectile.components = ComponentPatch::make(version, {{0, {std::byte{10}, std::byte{0}}}}, {}, {});
        t.last_impact = blocks::repeater(Direction::west, 4);
        t.life = 1092;
        t.fire = -1;
        t.shake = 7;
        t.in_ground = true;
        t.embedded_ticks = 5;
        const auto initial = storage::encode_checkpoint(c);
        require(initial.at(11) == std::byte{131} && initial.at(15) == std::byte{55}, "tridents are independent of arrow history");
        const auto restored = storage::decode_checkpoint(initial);
        require(restored == c && storage::encode_checkpoint(*restored) == initial &&
                digest(restored->state) == digest(c.state), "players, wear, components and release-specific block");
        t.embedded_ticks = 0;
        t.returning = t.dealt_damage = true;
        t.in_ground = false;
        t.life = 0;
        const auto column = encode_column(level, 55);
        require(decode_column(column, home, 55) == level && !decode_column(column, home, 54), "return in a cold column");
        MemoryFilesystem fs;
        const Path root = "/tridents";
        ColumnIndex found;
        std::set<std::string> damaged;
        bool unsupported{};
        const auto all = stage_columns(fs, root, 1, c, {}, nullptr, damaged).value();
        const std::set<ChunkKey> none;
        const auto next = stage_columns(fs, root, 1, c, all.columns, &none, damaged).value();
        require(next.columns == all.columns && load_columns(fs, root, 1, next.bytes, 55, found, unsupported, damaged) == c &&
                !unsupported && found == all.columns, "unchanged columns reuse their original bytes");
        t.returning = false;
        t.owner = {};
        t.mob_owner = {owner.hi, owner.lo};
        t.pickup = 0;
        auto& next_shot = level.entities.emplace_back(EntityKind::arrow);
        next_shot.assign_spawn_id({c.state.next_entity_id++});
        next_shot.uuid = {38, 92};
        next_shot.position = {2.25, 72, 2};
        next_shot.seeded = true;
        auto& shot = next_shot.arrow().shot.emplace();
        shot.owner = owner;
        shot.weapon = {items::bow, 1, 5};
        shot.has_origin = true;
        require(!circuit::entity::restore_occupied_uuids(c.state), "the same UUID cannot identify both shooters");
        shot.owner = {owner.hi, owner.lo + 1};
        const auto both = storage::encode_checkpoint(c);
        require(both.at(11) == std::byte{131} && both.at(15) == std::byte{130} && both.at(19) == std::byte{90} &&
                storage::decode_checkpoint(both) == c, "mob UUID and bow player remain separate identities");
        level.entities.erase(level.entities.begin());
        const auto old = storage::encode_checkpoint(c);
        require(old.at(11) == std::byte{130}, "last trident removal restores the earlier layout");
        auto redundant = saving_format(c).value();
        redundant.tridents = true;
        require(!storage::decode_checkpoint(encode_header(c, redundant)), "unused marker is not accepted");
    }
}

CIRCUIT_TEST("trident columns reject damaged payloads, unsupported owners and inconsistent history") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = tridents(id);
        auto& level = c.state.level(home.dimension);
        auto& e = level.entities.front();
        auto& t = e.trident();
        t.last_impact = blocks::stone();
        const auto original = t;
        const auto version = BundleRegistry::select_for_replay(id, portal_rules).value()->protocol;
        for (int k = 0; k < 15; ++k) {
            t = original;
            switch (k) {
            case 0: t.owner = {}; break;
            case 1: t.mob_owner = {7, 28}; break;
            case 2: t.projectile.item = items::arrow; break;
            case 3: t.projectile.count = 2; break;
            case 4: t.projectile.components = ComponentPatch::make(version == 769 ? 772 : 769, {{0, {std::byte{10}, std::byte{0}}}}, {}, {}); break;
            case 5: t.launched = false; break;
            case 6: t.returning = true; break;
            case 7: t.shake = 8; break;
            case 8: t.life = -1; break;
            case 9: t.fire = 32768; break;
            case 10: t.pickup = 3; break;
            case 11: t.last_impact = blocks::cave_air(); break;
            case 12: t.last_impact = BlockState::unloaded_sentinel(); break;
            case 13: t.embedded_ticks = 1; break;
            case 14: t.in_ground = true; t.embedded_ticks = 6; break;
            }
            require(!saving_format(c), "invalid trident must fail before saving");
        }
        t = original;
        c.rules_id = player_rules;
        require(!saving_format(c), "tridents require v15");
        c.rules_id = portal_rules;
        auto missing = saving_format(c).value();
        missing.tridents = false;
        bool refused{};
        try { (void)encode_header(c, missing); }
        catch (const std::invalid_argument&) { refused = true; }
        require(refused, "cannot write a trident into an earlier envelope");
        const auto column = encode_column(level, 55);
        const auto prefix = protocol::Writer{}.u8(35).uuid({owner.hi, owner.lo}).f32(-0.0f).f32(-34.25f).take();
        const auto row = std::ranges::search(column, prefix);
        const auto end = std::ranges::search(column, protocol::as_bytes("ticks"));
        require(!row.empty() && !end.empty() && end.begin() - row.begin() > 36, "unambiguous trident fields");
        const auto at = row.begin() - column.begin();
        for (int k = 0; k < 10; ++k) {
            auto damaged = column;
            switch (k) {
            case 0: damaged.at(at) |= std::byte{128}; break;
            case 1: damaged.at(at) |= std::byte{64}; break;
            case 2: std::fill_n(damaged.begin() + at + 1, 16, std::byte{}); break;
            case 3: damaged.at(at + 25) = std::byte{255}; break;
            case 4: damaged.at(at + 29) = std::byte{8}; break;
            case 5: damaged.at(at + 30) = std::byte{3}; break;
            case 6: std::fill_n(damaged.begin() + (end.begin() - column.begin()) - 5, 4, std::byte{}); break;
            case 7: damaged.at(11) = std::byte{130}; break;
            case 8: damaged.erase(damaged.begin() + 8, damaged.begin() + 12); break;
            case 9: damaged.at(at + 31) = std::byte{6}; break;
            }
            require(!decode_column(damaged, home, 55), "corrupt column rejected before restoring a trident");
        }
    }
}
CIRCUIT_TEST("trident tags preserve ordered command strings within UTF and aggregate budgets") {
    using circuit::gameplay::EntityTags;
    std::vector<std::string> names;
    for (std::size_t i = 0; i < EntityTags::max_count; ++i)
        names.emplace_back(1024, 'x').replace(0, std::to_string(i).size(), std::to_string(i));
    const auto tags = EntityTags::make(names);
    require(tags && std::ranges::equal(tags->values(), names), "exactly 1 MiB in 1024 distinct tags");
    names.back().push_back('y');
    require(!EntityTags::make(names), "aggregate byte budget");
    names.back().clear();
    names.push_back("another");
    require(!EntityTags::make(std::move(names)), "count budget independent of bytes");
    const auto boundary = std::string(32767, '\0') + 'x';
    require(EntityTags::make({boundary}).has_value() && !EntityTags::make({boundary + 'y'}),
            "modified UTF encodes a null in two bytes");
    const auto wide = std::string(65529, 'x') + "\xf0\x9f\x8c\x8d";
    require(EntityTags::make({wide}).has_value() && !EntityTags::make({wide + 'y'}),
            "a supplementary symbol occupies six bytes in NBT");
    require(!EntityTags::make({"one", "two", "one"}) && !EntityTags::make({"\xc0\x80"}) &&
            !EntityTags::make({"\xed\xa0\x80"}) && !EntityTags::make({std::string(65536, 'x')}),
            "duplicates, invalid Unicode and oversized strings");
}

CIRCUIT_TEST("trident marker 131 distinguishes a deliberate ownerless throw and preserves ordered tags") {
    using circuit::gameplay::EntityTags;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = tridents(id);
        auto& level = c.state.level(home.dimension);
        auto& t = level.entities.front().trident();
        const auto original = storage::encode_checkpoint(c);
        const auto sum = digest(c.state);
        const auto names = EntityTags::make({"z", "a", std::string("a\0b", 3), "\xf0\x9f\x8c\x8d"}).value();
        t.tags = names;
        require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c && digest(c.state) != sum, "owned tags");
        t.owner = {};
        t.pickup = 0;
        t.ownerless = true;
        const auto marked = storage::encode_checkpoint(c);
        const auto loaded = storage::decode_checkpoint(marked);
        require(loaded == c && storage::encode_checkpoint(*loaded) == marked && digest(loaded->state) == digest(c.state),
                "explicitly unowned with no invented UUID");
        const auto tagged = digest(c.state);
        t.tags = EntityTags::make({"a", "z", std::string("a\0b", 3), "\xf0\x9f\x8c\x8d"}).value();
        require(tagged != digest(c.state) && loaded->state.overworld().entities.front().trident().tags == names,
                "tag order affects identity without changing the saved copy");
        t.tags = {};
        require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c, "ownerless and no tags");
        t.tags = EntityTags::make({"tagA", "tagB"}).value();
        const auto column = encode_column(level, 55);
        require(decode_column(column, home, 55) == level, "ownerless column");
        const auto prefix = protocol::Writer{}.u8(131).u8(3).f32(-0.0f).f32(-34.25f).take();
        const auto tail = protocol::Writer{}.varint(2).string("tagA").string("tagB").take();
        auto pos = std::ranges::search(column, prefix);
        auto tags = std::ranges::search(column, tail);
        require(!pos.empty() && !tags.empty() && pos.end() < tags.begin(), "present extension and ordered strings");
        const auto at = pos.begin() - column.begin();
        const auto last = tags.begin() - column.begin();
        for (int i = 0; i < 7; ++i) {
            auto damaged = column;
            switch (i) {
            case 0: damaged.at(at + 1) = std::byte{}; break;
            case 1: damaged.at(at + 1) |= std::byte{4}; break;
            case 2: damaged.at(at) |= std::byte{64}; break;
            case 3: damaged.at(last) = std::byte{}; break;
            case 4: damaged.at(last + 10) = std::byte{'A'}; break;
            case 5: damaged.at(last + 10) = std::byte{0xff}; break;
            case 6: damaged.at(last + 6) = std::byte{127}; break;
            }
            require(!decode_column(damaged, home, 55), "bad trident marker, count, text or string length");
        }
        for (std::uint8_t pickup : {1, 2}) {
            t.pickup = pickup;
            require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c &&
                    decode_column(encode_column(level, 55), home, 55) == level, "unowned pickup mode survives");
        }
        t.pickup = 3;
        require(!saving_format(c), "unknown unowned pickup mode");
        t.pickup = 0;
        t.mob_owner = {39, 47};
        require(!saving_format(c), "ownerless with a mob UUID");
        t.mob_owner = {};
        t.returning = t.dealt_damage = true;
        require(!saving_format(c), "return flight needs an owner");
        t.returning = t.dealt_damage = false;
        t.tags = {};
        t.owner = owner;
        t.pickup = 1;
        require(!saving_format(c), "ownerless with a player key");
        t.ownerless = false;
        require(storage::encode_checkpoint(c) == original && digest(c.state) == sum, "legacy owned bytes and digest");
    }
}


CIRCUIT_TEST("a pending gateway visit and an idle gate independently activate their checkpoint layouts") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = tridents(id);
        const auto original = storage::encode_checkpoint(c);
        auto& level = c.state.level(home.dimension);
        constexpr BlockPos pos{4, 72, 0};
        level.blocks.emplace_back(pos, registry_block("end_gateway").raw());
        auto& box = level.block_entities.emplace_back(pos, BlockEntity{}).second;
        box.kind = BlockType::other;
        box.gateway.emplace();
        level.next_block_entity_order = 1;
        const auto idle = storage::encode_checkpoint(c);
        require(idle.at(11) == std::byte{181} && storage::decode_checkpoint(idle) == c, "fresh gate");
        box.gateway->age = 2399;
        box.gateway->exit = BlockPos{1028, 80, -1};
        box.gateway->exact = true;
        auto& actor = level.entities.front();
        actor.gateway_cell = pos;
        auto pending = storage::encode_checkpoint(c);
        require(pending.at(11) == std::byte{182} && pending.at(15) == std::byte{181} &&
                storage::decode_checkpoint(pending) == c, "contact before the next entity turn");
        pending.erase(pending.begin() + 8, pending.begin() + 12);
        require(!storage::decode_checkpoint(pending), "unmarked visit");
        MemoryFilesystem files;
        const Path path = "/gateway";
        {
            storage::WorldDirectory out(files, path, id, c.rules_id, *c.state.entity_namespace);
            out.checkpoint_columns(c).value();
        }
        storage::WorldDirectory in(files, path, id, c.rules_id, *c.state.entity_namespace);
        const auto after = in.recover();
        require(after && *after && (**after).checkpoint == c, "resume from the same entrance");
        actor.gateway_cell.reset();
        actor.gateway_wait = 300;
        box.gateway->cooldown = 40;
        require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c, "two independent timers");
        box.gateway->cooldown = 41;
        require(!saving_format(c), "gateway pulse cannot wrap");
        box.gateway->cooldown = 0;
        actor.gateway_wait = 301;
        require(!actor.valid_transit(), "visitor timer cannot wrap");
        actor.gateway_wait = 0;
        level.blocks.clear();
        level.block_entities.clear();
        level.next_block_entity_order = 0;
        require(storage::encode_checkpoint(c) == original, "neither layout survives its last owner");
    }
}
} // namespace
