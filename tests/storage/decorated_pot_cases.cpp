// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "format_records.hpp"
#include "../support/scenario.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/decorated_pot.hpp>
#include <circuit/storage/world_directory.hpp>

namespace {
using namespace circuit::contracts;
using namespace circuit::gameplay;
using namespace circuit::storage::detail;
using circuit::test::require;
namespace storage = circuit::storage;

CIRCUIT_TEST("a linked guardian survives column marker 286 and configured command playback") {
    constexpr BlockPos at{-4, 67, 8};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto dimension : level_order) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        const auto block = registry::find_block(bundle.schema.content_release, "creaking_heart").value();
        const ChunkKey key{dimension, chunk_of(at)};
        storage::Checkpoint image{game, std::string(portal_rules), 14, {}, {}};
        image.state.entity_namespace = circuit::entity::Uuid{14, 99};
        image.state.next_entity_id = 1;
        auto& column = image.state.level(dimension);
        column.chunks.push_back({key.pos, 1, ChunkLevel::unloaded, 34, 34});
        const auto state = BlockState::registered(registry::block(block).default_state);
        column.blocks.emplace_back(at, state.raw());
        column.next_block_entity_order = 1;
        auto& tile = column.block_entities.emplace_back(at, BlockEntity{}).second;
        tile.kind = BlockType::other;
        auto& h = tile.heart.edit();
        h.high = 0x8877665544332211ULL;
        h.low = 0xff10a70e60218492ULL;
        h.power = 7;
        h.pulse = 68;
        h.check = 4;
        auto bytes = encode_column(column, 55);
        require(bytes.at(10) == std::byte{1} && bytes.at(11) == std::byte{30} &&
                decode_column(bytes, key, 55) == circuit::test::column_payload(column), "marker and cold image");
        bytes[11] = std::byte{29};
        require(!decode_column(bytes, key, 55), "wrong marker");
        require(storage::decode_checkpoint(storage::encode_checkpoint(image)) == image, "whole checkpoint");
        ReplayLog log{game,std::string(portal_rules),14,{},std::string(bundle.rules->block_registry)};
        SetBlock put{at,state.raw(),{},true};
        put.heart = tile.heart;
        put.heart.edit() = Heart{h.high,h.low};
        circuit::test::Admissions admit;
        log.ticks.push_back({1,admit({put})});
        const auto data = encode_replay(log).value();
        require(decode_replay(data).value() == log, "heart command preserves the persistent guardian UUID");
        auto copy = tile;
        copy.heart.edit().power = 16;
        require(!copy.valid_heart() && tile.valid_heart() && tile.heart->pulse == 68,"isolated heart snapshots");
        copy = tile;
        copy.heart.edit().high = copy.heart.edit().low = 0;
        require(!copy.valid_heart(),"a vacant heart cannot have power or a pending response");
    }
}

CIRCUIT_TEST("resident timers survive column marker 280 and configured command playback") {
    constexpr BlockPos at{-4, 67, 8};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto dimension : level_order) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        const auto block = registry::find_block(bundle.schema.content_release, "beehive").value();
        const ChunkKey key{dimension, chunk_of(at)};
        storage::Checkpoint image{game, std::string(portal_rules), 14, {}, {}};
        image.state.entity_namespace = circuit::entity::Uuid{14, 99};
        image.state.next_entity_id = 1;
        auto& column = image.state.level(dimension);
        column.chunks.push_back({key.pos, 1, ChunkLevel::unloaded, 34, 34});
        const auto state = BlockState::registered(registry::block(block).default_state);
        column.blocks.emplace_back(at, state.raw());
        column.next_block_entity_order = 1;
        auto& tile = column.block_entities.emplace_back(at, BlockEntity{}).second;
        tile.kind = BlockType::other;
        auto& hive = tile.hive.edit();
        hive.flower = BlockPos{79, 84, -34};
        hive.bees.emplace_back().ticks = 599;
        hive.bees.emplace_back().ticks = 601;
        auto& b = hive.bees.emplace_back();
        b.minimum = 2400;
        b.fields = apiary::Bee::regular | apiary::Bee::tags_field;
        b.tags = {"mount","saved"};
        b.nectar = true;
        b.ticks = 1217;
        auto bytes = encode_column(column, 55);
        require(bytes.at(10) == std::byte{1} && bytes.at(11) == std::byte{24} &&
                decode_column(bytes, key, 55) == circuit::test::column_payload(column), "marker and cold image");
        bytes[11] = std::byte{23};
        require(!decode_column(bytes, key, 55), "wrong marker");
        require(storage::decode_checkpoint(storage::encode_checkpoint(image)) == image, "whole checkpoint");
        ReplayLog log{game,std::string(portal_rules),14,{},std::string(bundle.rules->block_registry)};
        SetBlock put{at,state.raw(),{},true};
        put.hive = tile.hive;
        circuit::test::Admissions admit;
        log.ticks.push_back({1,admit({put})});
        const auto data = encode_replay(log).value();
        require(decode_replay(data).value() == log, "hive command preserves resident fields");
        auto copy = tile;
        copy.hive.edit().bees.emplace_back();
        require(!copy.valid_hive() && tile.valid_hive(), "no fourth resident or alias back into prior snapshots");
        auto payload = apiary::encode(tile.hive);
        payload.pop_back();
        require(!apiary::decode(payload), "truncated occupant rejected");
    }
}

CIRCUIT_TEST("a named bee with effects needs column marker 321 and replay tag 324") {
    constexpr BlockPos at{-4, 67, 8};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        const auto block = registry::find_block(bundle.schema.content_release, "bee_nest").value();
        const ChunkKey key{DimensionId::overworld, chunk_of(at)};
        storage::Checkpoint image{game, std::string(portal_rules), 14, {}, {}};
        image.state.entity_namespace = circuit::entity::Uuid{14, 99};
        image.state.next_entity_id = 1;
        auto& column = image.state.level(DimensionId::overworld);
        column.chunks.push_back({key.pos, 1, ChunkLevel::unloaded, 34, 34});
        const auto state = BlockState::registered(registry::block(block).default_state);
        column.blocks.emplace_back(at, state.raw());
        column.next_block_entity_order = 1;
        auto& tile = column.block_entities.emplace_back(at, BlockEntity{}).second;
        tile.kind = BlockType::other;
        auto& b = tile.hive.edit().bees.emplace_back();
        b.minimum = 2400;
        b.fields = apiary::Bee::regular | apiary::Bee::extra_field;
        b.name = circuit::test::named(items::name_tag, 1, "Buzz", 0, bundle.protocol).components;
        b.name_visible = b.glowing = true;
        b.frozen = 77;
        b.effects = {{9, {{1, 4000, false, false, false}, {0, -1, true, true, true}}}, {23, {{0, 12, false, true, true}}}};
        require(tile.valid_hive(), "a complete resident");
        auto bytes = encode_column(column, 55);
        require(bytes.at(10) == std::byte{1} && bytes.at(11) == std::byte{65} &&
                decode_column(bytes, key, 55) == circuit::test::column_payload(column), "marker 321 and cold image");
        bytes[11] = std::byte{64};
        require(!decode_column(bytes, key, 55), "wrong marker");
        require(storage::decode_checkpoint(storage::encode_checkpoint(image)) == image, "whole checkpoint");
        ReplayLog log{game, std::string(portal_rules), 14, {}, std::string(bundle.rules->block_registry)};
        SetBlock put{at, state.raw(), {}, true};
        put.hive = tile.hive;
        circuit::test::Admissions admit;
        log.ticks.push_back({1, admit({put})});
        require(decode_replay(encode_replay(log).value()).value() == log, "the command keeps the resident");
        auto payload = apiary::encode(tile.hive);
        for (std::size_t n = 1; n <= payload.size(); ++n)
            require(!apiary::decode(std::span(payload).first(payload.size() - n)), "truncated occupant rejected");
        auto wrong = tile;
        wrong.hive.edit().bees.front().fields &= ~apiary::Bee::extra_field;
        require(!wrong.valid_hive(), "fields without their bit");
        wrong = tile;
        wrong.hive.edit().bees.front().effects.front().levels.back().amplifier = 1;
        require(!wrong.valid_hive(), "levels of an effect descend");
    }
}

CIRCUIT_TEST("column marker 238 protects brush progress and the undisclosed loot source") {
    constexpr BlockPos at{-4, 67, 8};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto dimension : level_order) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        const auto block = registry::find_block(bundle.schema.content_release, "suspicious_sand").value();
        const ChunkKey key{dimension, chunk_of(at)};
        storage::Checkpoint image{game, std::string(portal_rules), 14, {}, {}};
        image.state.entity_namespace = circuit::entity::Uuid{14, 99};
        image.state.next_entity_id = 1;
        auto& column = image.state.level(dimension);
        column.chunks.push_back({key.pos, 1, ChunkLevel::unloaded, 34, 34});
        column.blocks.emplace_back(at, BlockState::registered(registry::block(block).default_state).raw());
        column.next_block_entity_order = 1;
        auto& tile = column.block_entities.emplace_back(at, BlockEntity{}).second;
        tile.kind = BlockType::other;
        const auto check = [&](Excavation e) {
            tile.treasure = Brushable{std::move(e)};
            auto bytes = encode_column(column, 55);
            require(bytes.at(11) == std::byte{238} && decode_column(bytes, key, 55) == circuit::test::column_payload(column), "exact native image");
            bytes[11] = std::byte{237};
            require(!decode_column(bytes, key, 55), "unmarked excavation");
            require(storage::decode_checkpoint(storage::encode_checkpoint(image)) == image, "whole checkpoint");
        };
        check({});
        check({{}, "minecraft:archaeology/trail_ruins_common", -77497756});
        check({{items::diamond, 1}, {}, 0, 3, Direction::west, 9, 39});
        auto bad = *tile.treasure;
        bad.table = "minecraft:archaeology/desert_pyramid";
        tile.treasure = Brushable{bad};
        require(!tile.valid_treasure(), "cannot keep both a resolved stack and a table");
        bad.table.clear();
        bad.face.reset();
        tile.treasure = Brushable{bad};
        require(!tile.valid_treasure(), "no progress without a side");
        check({});
        column.blocks.front().second = blocks::stone().raw();
        require(!column.valid_bound_inventories(false, false), "reject an unrelated host");
    }
}

CIRCUIT_TEST("decorated pot column 162 preserves four distinct faces, occupancy and host constraints") {
    constexpr BlockPos at{-4, 67, 8};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto dimension : level_order) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        const auto block = registry::find_block(bundle.schema.content_release, "decorated_pot").value();
        const auto pot = BlockState::registered(registry::block(block).default_state);
        const ChunkKey key{dimension, chunk_of(at)};
        storage::Checkpoint image{game, std::string(portal_rules), 14, {}, {}};
        image.state.entity_namespace = circuit::entity::Uuid{14, 99};
        image.state.next_entity_id = 1;
        auto& column = image.state.level(dimension);
        column.chunks.push_back({key.pos, 1, ChunkLevel::unloaded, 34, 34});
        column.blocks.emplace_back(at, pot.raw());
        column.next_block_entity_order = 1;
        auto& be = column.block_entities.emplace_back(at, BlockEntity{}).second;
        be.kind = BlockType::other;
        const auto prior = encode_column(column, 55);
        require(prior.at(11) != std::byte{162} && decode_column(prior, key, 55) == circuit::test::column_payload(column),
                "opaque block entities keep the old format");
        const auto check = [&] {
            const auto bytes = encode_column(column, 55);
            require(bytes.at(11) == std::byte{162} && decode_column(bytes, key, 55) == circuit::test::column_payload(column),
                    "native column preserves the object");
            auto invalid = bytes;
            invalid[11] = std::byte{161};
            require(!decode_column(invalid, key, 55), "older columns cannot hide four side labels");
            require(storage::decode_checkpoint(storage::encode_checkpoint(image)) == image,
                    "world checkpoint round trip");
        };
        be.slots.resize(1);
        be.pot_sherds = brick_sides;
        check();
        be.pot_sherds = PotSides{items::angler_pottery_sherd, items::brick,
                                 items::miner_pottery_sherd, items::heart_pottery_sherd};
        be.slots[0] = {items::egg, 16};
        check();
        column.blocks.front().second = blocks::stone().raw();
        require(!column.valid_bound_inventories(false, false), "reject a missing host");
        column.blocks.front().second = pot.raw();
        be.slots[0].count = 17;
        require(!be.valid_pot(), "the slot obeys the stack limit");
        be.slots[0] = {};
        be.jukebox_ticks = -1;
        require(!be.valid_pot(), "mutually exclusive records");
        be.jukebox_ticks.reset();
        (*be.pot_sherds)[1] = 0;
        require(!be.valid_pot(), "each side is a real item");
        be.pot_sherds = brick_sides;
        be.slots.clear();
        require(!be.valid_pot(), "a pot always holds exactly one slot");
        be.pot_sherds.reset();
        require(encode_column(column, 55) == prior, "the old form remains byte-identical");
    }
}
} // namespace
