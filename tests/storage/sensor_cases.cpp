// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "format_records.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/vibration.hpp>
#include <circuit/storage/world_directory.hpp>

namespace {
using namespace circuit::contracts;
using namespace circuit::gameplay;
using namespace circuit::storage::detail;
using circuit::test::require;
namespace storage = circuit::storage;

CIRCUIT_TEST("vibration listener state uses marker 172") {
    constexpr BlockPos at{-4, 67, 8};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto dimension : level_order) for (bool tuned : {true, false}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        const auto type = registry::find_block(bundle.schema.content_release, tuned ? "calibrated_sculk_sensor" : "sculk_sensor").value();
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
        require(prior.at(11) != std::byte{172} && decode_column(prior, key, 55) == circuit::test::column_payload(column), "opaque prior form");
        vibration::Sensor sensor{.calibrated = tuned, .last = 13};
        auto& player = image.state.players.emplace_back();
        player.player = {811, 3};
        auto& avatar = player.avatar.emplace();
        avatar.dimension = dimension;
        avatar.position = {-3.5, 68, 8.5};
        avatar.stride = {1.75f, 2, true};
        require(storage::decode_checkpoint(storage::encode_checkpoint(image)) == image, "stride alone selects 172");
        for (unsigned stage : {0, 1, 2}) {
            if (stage) {
                auto& p = sensor.pending.emplace();
                p.signal = {vibration::Event::projectile_land, {-.5, 67.25, 8.5}, {17, 19}, {31, 47}};
                p.distance = 3.01f;
                if (stage == 1) p.tick = 14;
                else p.delay = 3;
            }
            be.sensor = vibration::SensorRecord(sensor);
            auto bytes = encode_column(column, 55);
            require(bytes.at(11) == std::byte{172} && decode_column(bytes, key, 55) == circuit::test::column_payload(column),
                    "idle, selected and travelling records");
            bytes.at(11) = std::byte{171};
            require(!decode_column(bytes, key, 55), "marker required");
            require(storage::decode_checkpoint(storage::encode_checkpoint(image)) == image, "stride and sensor");
            auto wrong = sensor;
            wrong.calibrated = !tuned;
            be.sensor = vibration::SensorRecord(wrong);
            require(!column.valid_bound_inventories(false, false), "crossed sensor type");
        }
        sensor.pending->tick = 34;
        be.sensor = vibration::SensorRecord(sensor);
        require(!be.valid_sensor(), "selection cannot also be travelling");
        sensor.pending->tick = 0;
        sensor.pending->distance = sensor.radius() + .125f;
        be.sensor = vibration::SensorRecord(sensor);
        require(!be.valid_sensor(), "maximum radius");
        be.sensor = {};
        require(encode_column(column, 55) == prior, "unchanged legacy bytes");
    }
}
} // namespace
