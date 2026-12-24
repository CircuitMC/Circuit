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

CIRCUIT_TEST("marker 175 binds shrieker state and player warnings") {
    constexpr BlockPos at{-4, 67, 8};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto dimension : level_order) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        const auto type = registry::find_block(bundle.schema.content_release, "sculk_shrieker").value();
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
        vibration::Shrieker listener{.warning = 3};
        auto& player = image.state.players.emplace_back();
        player.player = {811, 3};
        auto& avatar = player.avatar.emplace();
        avatar.dimension = dimension;
        avatar.position = {-3.5, 67.5, 8.5};
        player.profile.warning_ticks = 5;
        player.profile.warning_level = 3;
        player.profile.warning_cooldown = 195;
        for (unsigned stage : {0, 1, 2}) {
            if (stage) {
                auto& p = listener.pending.emplace();
                p.signal = {vibration::Event::tendrils, {-.5, 67.5, 8.5}, {17, 19}, {}};
                p.distance = 3.f;
                if (stage == 1) p.tick = 14;
                else p.delay = 3;
            }
            be.shrieker = vibration::ShriekerRecord(listener);
            auto bytes = encode_column(column, 55);
            require(bytes.at(11) == std::byte{175} && decode_column(bytes, key, 55) == circuit::test::column_payload(column),
                    "idle, selected and travelling records");
            bytes.at(11) = std::byte{174};
            require(!decode_column(bytes, key, 55), "marker required");
            require(storage::decode_checkpoint(storage::encode_checkpoint(image)) == image, "listener and player");
        }
        auto invalid = [&](auto edit) {
            auto bad = listener;
            edit(bad);
            be.shrieker = vibration::ShriekerRecord(bad);
            require(!be.valid_shrieker(), "invalid shrieker payload");
        };
        invalid([](auto& s) { s.warning = 5; });
        invalid([](auto& s) { s.pending->tick = 27; });
        invalid([](auto& s) { s.pending->distance = 8.1f; });
        invalid([](auto& s) { s.pending->delay = 9; });
        invalid([](auto& s) { s.pending->signal.source = {}; });
        invalid([](auto& s) { s.pending->signal.projectile_owner = {15, 7}; });
        invalid([](auto& s) { s.pending->signal.event = vibration::Event::projectile_land; });
        be.shrieker = vibration::ShriekerRecord(listener);
        const auto sensor = registry::find_block(bundle.schema.content_release, "sculk_sensor").value();
        column.blocks[0].second = BlockState::registered(registry::block(sensor).default_state).raw();
        require(!column.valid_bound_inventories(false, false), "shrieker bound to sensor");
        column.blocks[0].second = state.raw();
        be.shrieker = {};
        require(encode_column(column, 55) == prior, "unchanged legacy column bytes");
    }
}
} // namespace
