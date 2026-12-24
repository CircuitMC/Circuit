// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../../src/gameplay/internal.hpp"
#include "../support/check.hpp"
#include "format_records.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/campfire.hpp>
#include <circuit/storage/world_directory.hpp>

namespace {
using namespace circuit::contracts;
using namespace circuit::gameplay;
using namespace circuit::storage::detail;
using circuit::test::require;
namespace storage = circuit::storage;

CIRCUIT_TEST("maps retain named banners and parked frames across checkpoints") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        storage::Checkpoint image{game, std::string(portal_rules), 14, {}, {}};
        image.state.entity_namespace = circuit::entity::Uuid{14, 99};
        image.state.next_entity_id = 1;
        auto& walker = image.state.players.emplace_back();
        walker.player = {4, 33};
        auto& avatar = walker.avatar.emplace();
        avatar.position = {3.5, 63., .5};
        avatar.footsteps = {{3,63,0},1};
        image.state.last_map_id = 0;
        auto& chart = image.state.maps.emplace_back();
        const MapBanner named{{0,-60,2}, 14, Blob({std::byte{8}, std::byte{0}, std::byte{1}, std::byte{65}})};
        const MapBanner second{{1,-60,2}, 5};
        require(circuit::gameplay::detail::can_pin(chart, named), "banner in range");
        circuit::gameplay::detail::pin_banner(chart, named);
        circuit::gameplay::detail::pin_banner(chart, named);
        require(chart.banners.empty(), "same pin toggles");
        circuit::gameplay::detail::pin_banner(chart, named);
        circuit::gameplay::detail::pin_banner(chart, second);
        chart.track_frame({{4,-59,3},-90,25}, false);
        chart.track_frame({{4,-59,3},-90,87}, false);
        chart.track_frame({{4,-59,3},-90,25}, true);
        require(chart.frames.size() == 1 && chart.frames.front().entity == 87, "old frame cannot detach a replacement");
        require(locked_map(chart).banners == chart.banners && locked_map(chart).frames.empty() &&
                zoomed_map(chart).banners.empty() && zoomed_map(chart).frames.empty(), "map post-processing");
        const auto encoded = storage::encode_checkpoint(image);
        const auto restored = storage::decode_checkpoint(encoded);
        require(restored && restored->state.maps == image.state.maps &&
                restored->state.players == image.state.players && storage::encode_checkpoint(*restored) == encoded,
                "saved pin positions, names, rotations and frame identity");
        chart.banners.push_back(second);
        require(!chart.valid_markers(), "duplicate positions rejected");
    }
}

CIRCUIT_TEST("campfire marker 165 binds signed per-slot timers to a matching host") {
    constexpr BlockPos at{-4, 67, 8};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto dimension : level_order) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        const auto type = registry::find_block(bundle.schema.content_release, "soul_campfire").value();
        const auto state = BlockState::registered(registry::block(type).default_state);
        const ChunkKey key{dimension, chunk_of(at)};
        storage::Checkpoint image{game, std::string(portal_rules), 14, {}, {}};
        image.state.entity_namespace = circuit::entity::Uuid{14, 99};
        image.state.next_entity_id = 1;
        auto& column = image.state.level(dimension);
        column.chunks.push_back({key.pos, 1, ChunkLevel::unloaded, 34, 34});
        column.blocks.emplace_back(at, state.raw());
        column.next_block_entity_order = 1;
        auto& be = column.block_entities.emplace_back(at, BlockEntity{}).second;
        be.kind = BlockType::other;
        const auto prior = encode_column(column, 55);
        require(prior.at(11) != std::byte{165} && decode_column(prior, key, 55) == circuit::test::column_payload(column), "opaque prior form");
        be.slots.resize(4);
        be.campfire.emplace();
        for (bool full : {false, true}) {
            if (full) {
                be.slots[1] = {items::cod, 2};
                be.slots[3] = {items::beef, 1};
                be.campfire->progress = {600, 5, INT32_MIN, INT32_MAX};
                be.campfire->total = {600, 600, -3, 1};
            }
            auto bytes = encode_column(column, 55);
            require(bytes.at(11) == std::byte{165} && decode_column(bytes, key, 55) == circuit::test::column_payload(column), "column and clocks");
            bytes[11] = std::byte{164};
            require(!decode_column(bytes, key, 55), "no unmarked cooking state");
            require(storage::decode_checkpoint(storage::encode_checkpoint(image)) == image, "same native image");
        }
        column.blocks.front().second = blocks::stone().raw();
        require(!column.valid_bound_inventories(false, false), "campfire on a foreign block");
        column.blocks.front().second = state.raw();
        be.slots[1].count = 65;
        require(!be.valid_campfire(), "stack limit");
        be.slots[1] = {};
        be.jukebox_ticks = -1;
        require(!be.valid_campfire(), "mutually exclusive payloads");
        be.jukebox_ticks.reset();
        be.slots.clear();
        require(!be.valid_campfire(), "missing slots");
        be.campfire.reset();
        require(encode_column(column, 55) == prior, "prior byte form unchanged");
    }
}
} // namespace
