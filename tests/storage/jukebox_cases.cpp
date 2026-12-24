// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "format_records.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/jukebox.hpp>
#include <circuit/storage/world_directory.hpp>

namespace {
using namespace circuit::contracts;
using namespace circuit::gameplay;
using namespace circuit::storage::detail;
using circuit::test::require;
namespace storage = circuit::storage;

CIRCUIT_TEST("jukebox column 157 separates no record, paused inventory and a playing clock") {
    constexpr BlockPos at{-4, 67, 8};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto dimension : level_order) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        const auto block = registry::find_block(bundle.schema.content_release, "jukebox").value();
        const std::array props{registry::Property{"has_record", "true"}};
        const auto empty = BlockState::registered(registry::block(block).default_state);
        const auto full = BlockState::registered(registry::state_of(block, props).value());
        const ChunkKey key{dimension, chunk_of(at)};
        storage::Checkpoint image{game, std::string(portal_rules), 14, {}, {}};
        image.state.entity_namespace = circuit::entity::Uuid{14, 99};
        image.state.next_entity_id = 1;
        auto& column = image.state.level(dimension);
        column.chunks.push_back({key.pos, 1, ChunkLevel::unloaded, 34, 34});
        column.blocks.emplace_back(at, empty.raw());
        column.next_block_entity_order = 1;
        auto& be = column.block_entities.emplace_back(at, BlockEntity{}).second;
        be.kind = BlockType::other;
        const auto prior = encode_column(column, 55);
        require(prior.at(11) != std::byte{157} && decode_column(prior, key, 55) == circuit::test::column_payload(column), "opaque data stays on its old format");
        be.slots.resize(1);
        be.jukebox_ticks = -1;
        const auto check = [&] {
            const auto bytes = encode_column(column, 55);
            require(bytes.at(11) == std::byte{157} && decode_column(bytes, key, 55) == circuit::test::column_payload(column), "native column round trip");
            auto invalid = bytes;
            invalid.at(11) = std::byte{156};
            require(!decode_column(invalid, key, 55), "a previous reader cannot treat a new clock as inventory");
            const auto encoded = storage::encode_checkpoint(image);
            require(storage::decode_checkpoint(encoded) == image, "whole world round trip");
        };
        check();
        column.blocks.front().second = full.raw();
        be.slots.front() = {items::music_disc_11, 1};
        for (std::int64_t elapsed : {-1, 0, 19, 1440}) {
            be.jukebox_ticks = elapsed;
            check();
        }
        be.jukebox_ticks = -2;
        require(!be.valid_jukebox(), "no other negative time");
        be.jukebox_ticks = 0;
        be.slots.front().count = 2;
        require(!be.valid_jukebox(), "a record cannot be a stack");
        be.slots.front() = {};
        require(!be.valid_jukebox(), "playback requires a record");
        be.slots.clear();
        be.jukebox_ticks.reset();
        column.blocks.front().second = empty.raw();
        require(encode_column(column, 55) == prior, "the old form remains byte-identical");
    }
}
} // namespace
