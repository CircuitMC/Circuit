// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "format_records.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/decorated_pot.hpp>
#include <circuit/storage/world_directory.hpp>

namespace {
using namespace circuit::contracts;
using namespace circuit::gameplay;
using namespace circuit::storage::detail;
using circuit::test::require;
namespace storage = circuit::storage;

CIRCUIT_TEST("sealed chest marker 159 round trips signed seeds and disappears after opening") {
    constexpr BlockPos at{-4, 67, 8};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto dimension : level_order) {
        const ChunkKey key{dimension, chunk_of(at)};
        storage::Checkpoint image{game, std::string(portal_rules), 14, {}, {}};
        image.state.entity_namespace = circuit::entity::Uuid{14, 99};
        image.state.next_entity_id = 1;
        auto& column = image.state.level(dimension);
        column.chunks.push_back({key.pos, 1, ChunkLevel::unloaded, 34, 34});
        column.blocks.emplace_back(at, blocks::chest().raw());
        column.next_block_entity_order = 1;
        auto& be = column.block_entities.emplace_back(at, BlockEntity{}).second;
        be.kind = BlockType::chest;
        be.slots.resize(27);
        const auto prior = encode_column(column, 55);
        require(prior.at(11) != std::byte{159}, "ordinary empty inventories use the old representation");
        for (const auto seed : {INT64_MIN, std::int64_t{-57}, std::int64_t{1}, INT64_MAX}) {
            be.loot = {DeferredLoot::Table::spawn_bonus_chest, seed};
            require(be.valid_loot(), "nonzero signed seed");
            const auto bytes = encode_column(column, 55);
            require(bytes.at(11) == std::byte{159} && decode_column(bytes, key, 55) == circuit::test::column_payload(column), "column round trip");
            auto bad = bytes;
            bad.at(11) = std::byte{158};
            require(!decode_column(bad, key, 55), "wrong layout");
            bad = bytes;
            bad.pop_back();
            require(!decode_column(bad, key, 55), "truncation");
            const auto encoded = storage::encode_checkpoint(image);
            require(storage::decode_checkpoint(encoded) == image, "checkpoint round trip");
        }
        for (const auto kind : {BlockType::chest, BlockType::barrel}) {
            be.kind = kind;
            column.blocks.front().second = (kind == BlockType::chest ? blocks::chest() : blocks::barrel(Direction::north)).raw();
            be.loot = {DeferredLoot::Table::named, -17, "lab:chests/treasure"};
            require(be.valid_loot(), "sealed named inventory");
            auto bytes = encode_column(column, 55);
            require(bytes.at(11) == std::byte{168} && decode_column(bytes, key, 55) == circuit::test::column_payload(column), "named column");
            const auto image_bytes = storage::encode_checkpoint(image);
            require(storage::decode_checkpoint(image_bytes) == image, "named checkpoint");
            bytes.at(11) = std::byte{167};
            require(!decode_column(bytes, key, 55), "missing named marker");
            be.loot.key = "lab:UPPER";
            require(!be.valid_loot(), "malformed id");
            be.loot.key = std::string(DeferredLoot::bonus_name);
            require(!be.valid_loot(), "noncanonical id");
        }
        const auto& rules = **BundleRegistry::select_for_replay(game, portal_rules);
        const auto type = registry::find_block(rules.schema.content_release, "decorated_pot").value();
        const auto pot = BlockState::registered(registry::block(type).default_state);
        for (auto block : {blocks::hopper(), blocks::shulker_box(Direction::up), blocks::dispenser(Direction::north),
                           blocks::dispenser(Direction::south, true), pot}) {
            be = {};
            column.blocks.front().second = block.raw();
            be.kind = block.type();
            if (block == pot) be.pot_sherds = brick_sides;
            be.slots.resize(block == pot ? 1 : container_size(be.kind));
            be.loot = {DeferredLoot::Table::named, -471, "lab:structure/treasure"};
            if (block.is(BlockType::hopper)) be.cooldown = -1;
            require(be.valid_loot(), "valid unopened structure inventory");
            auto bytes = encode_column(column, 55);
            require(bytes.at(11) == std::byte{203} && decode_column(bytes, key, 55) == circuit::test::column_payload(column),
                    "extended inventory marker and deferred draw");
            const auto saved = storage::encode_checkpoint(image);
            require(storage::decode_checkpoint(saved) == image, "unopened container and its physical host");
            bytes.at(11) = std::byte{202};
            require(!decode_column(bytes, key, 55), "the extended inventory cannot lose its marker");
            be.slots.front() = {items::apple, 3};
            require(!be.valid_loot(), "competing items and loot are invalid");
            be.loot = {};
            bytes = encode_column(column, 55);
            require(bytes.at(11) != std::byte{203} && decode_column(bytes, key, 55) == circuit::test::column_payload(column),
                    "contents survive without a second draw");
        }
        be = {};
        be.slots.resize(27);
        be.kind = BlockType::chest;
        column.blocks.front().second = blocks::chest().raw();
        be.loot = {DeferredLoot::Table::spawn_bonus_chest, 1};
        be.loot.seed = 0;
        require(!be.valid_loot(), "zero would draw new entropy");
        be.loot = {DeferredLoot::Table::none, 1};
        require(!be.valid_loot(), "orphan seed");
        be.loot = {DeferredLoot::Table::spawn_bonus_chest, 1};
        be.slots.front() = {items::stick, 1};
        require(!be.valid_loot(), "cannot keep competing contents");
        be.slots.front() = {};
        column.blocks.front().second = blocks::stone().raw();
        require(!column.valid_bound_inventories(false, false), "missing host");
        column.blocks.front().second = blocks::chest().raw();
        be.loot = {};
        require(encode_column(column, 55) == prior, "restores the exact old empty representation");
    }
}
} // namespace
