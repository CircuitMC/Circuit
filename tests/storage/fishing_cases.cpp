// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "memory_fs.hpp"
#include <circuit/protocol/codec.hpp>
#include <circuit/storage/world_directory.hpp>
#include <algorithm>

namespace {
using namespace circuit::contracts;
using namespace circuit::gameplay;
using namespace circuit::storage::detail;
using circuit::test::require;
namespace storage = circuit::storage;

CIRCUIT_TEST("fishing marker 149 preserves in-progress lines across column and journal checkpoints") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (const auto dimension : level_order) {
            storage::Checkpoint c{game, std::string(portal_rules), 41, {}, {}};
            constexpr circuit::entity::Uuid ns{14, 55};
            c.state.entity_namespace = ns;
            c.state.time = 39;
            c.state.next_entity_id = 2;
            auto& level = c.state.level(dimension);
            const ChunkKey key{dimension, {-1, 0}};
            level.chunks.push_back({key.pos, 1, ChunkLevel::unloaded, 34, 34});
            const auto previous = encode_column(level, 55);
            auto& e = level.entities.emplace_back(EntityKind::fishing_bobber);
            e.assign_spawn_id({1});
            e.uuid = {8, 1};
            e.position = {-.25, 64, .5};
            e.last_tick = 34;
            e.tick_count = 57;
            e.seeded = true;
            e.own_random = 0x7322f9b11137ULL;
            e.velocity = {.125, -.03125, .5};
            auto& line = e.fishing();
            line.owner = {2, 9};
            line.yaw = -77.25f;
            line.pitch = 43.f;
            line.luck = 2;
            line.lure = 3;
            line.left_owner = true;
            line.target_player = {5, 7};
            line.state = FishingState::hooked;
            const auto hit = encode_column(level, 55);
            require(hit.at(11) == std::byte{149} && hit.at(15) == std::byte{55} &&
                    decode_column(hit, key, 55) == level, "player attachment uses its own marker");
            line.target_player = {};
            line.state = FishingState::bobbing;
            line.open_water = false;
            line.angle = 141.125f;
            line.nibble = 32;
            line.out_of_water = 2;
            const auto image = storage::encode_checkpoint(c);
            const auto bytes = encode_column(level, 55);
            const auto restored = storage::decode_checkpoint(image);
            require(restored == c && storage::encode_checkpoint(*restored) == image &&
                    decode_column(bytes, key, 55) == level, "bite and line random survive both paths");
            auto corrupt = bytes;
            corrupt.at(11) = std::byte{148};
            require(!decode_column(corrupt, key, 55), "prior marker must reject a line");
            auto needle = circuit::protocol::Writer{}.f32(line.angle).u16(0).u16(0).u16(32).take();
            auto at = std::ranges::search(bytes, needle);
            require(!at.empty(), "angle and independent timers");
            const auto flags = static_cast<std::size_t>(at.begin() - bytes.begin()) + 17;
            require(bytes.at(flags) == std::byte{1}, "an above-water line retains its old flag");
            line.submerged = true;
            corrupt = bytes;
            corrupt.at(flags) = std::byte{3};
            require(encode_column(level, 55) == corrupt && decode_column(corrupt, key, 55) == level,
                    "water contact is the only additional bit");
            line.submerged = false;
            for (auto offset : {5, 7, 9, 12, 15, 17}) {
                corrupt = bytes;
                corrupt.at((at.begin() - bytes.begin()) + offset) = std::byte{255};
                require(!decode_column(corrupt, key, 55), "reserved phase, invalid dry count or concurrent timers");
            }
            circuit::test::MemoryFilesystem fs;
            const storage::Path root{"/fishing-world"};
            storage::WorldDirectory(fs, root, game, c.rules_id, ns).checkpoint_columns(c).value();
            auto disk = fs.crashed();
            auto recovered = storage::WorldDirectory(disk, root, game, c.rules_id, ns).recover().value().value();
            require(recovered.notes.empty() && recovered.checkpoint == c, "recover an active line before further inputs");
            c.rules_id = player_rules;
            require(!saving_format(c), "an older rule set cannot carry a line");
            level.entities.clear();
            require(encode_column(level, 55) == previous, "no marker without a line");
        }
    }
}
} // namespace
