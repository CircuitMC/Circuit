// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "format_records.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/catalyst.hpp>
#include <circuit/storage/world_directory.hpp>

namespace {
using namespace circuit::contracts;
using namespace circuit::gameplay;
using namespace circuit::storage::detail;
using circuit::test::require;
namespace storage = circuit::storage;

CIRCUIT_TEST("catalyst marker 178 binds ordered active cursors without changing prior column bytes") {
    constexpr BlockPos at{-4, 67, 8};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto dimension : level_order) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        const auto type = registry::find_block(bundle.schema.content_release, "sculk_catalyst").value();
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
        require(prior.at(11) != std::byte{178} && decode_column(prior, key, 55) == circuit::test::column_payload(column), "opaque prior form");
        catalyst::Cursors work;
        for (int stage = 0; stage < 4; ++stage) {
            if (stage) work.push_back({{-3,66,9},static_cast<std::uint16_t>(400 + stage),1,1,
                                      stage == 1 ? std::optional<std::uint8_t>{} : stage == 2 ? 0 : 63});
            be.catalyst = catalyst::Record(work);
            auto bytes = encode_column(column, 55);
            require(bytes.at(11) == std::byte{178} && decode_column(bytes, key, 55) == circuit::test::column_payload(column),
                    "idle, absent, empty and six remembered faces");
            bytes.at(11) = std::byte{177};
            require(!decode_column(bytes, key, 55), "marker required");
            require(storage::decode_checkpoint(storage::encode_checkpoint(image)) == image, "exact cursor order and timing");
        }
        const auto invalid = [&](auto mutate) {
            auto records = work;
            mutate(records);
            be.catalyst = catalyst::Record(records);
            require(!be.valid_catalyst() && !column.valid_bound_inventories(false, false), "malformed sculk payload");
        };
        invalid([](auto& a) { a[0].charge = 0; });
        invalid([](auto& a) { a[1].charge = 1001; });
        invalid([](auto& a) { a.back().faces = 64; });
        invalid([](auto& a) { a.back().pos.y = 4096; });
        invalid([](auto& a) { a.resize(33, a.front()); });
        be.catalyst = catalyst::Record(work);
        column.blocks[0].second = blocks::stone().raw();
        require(!column.valid_bound_inventories(false, false), "catalyst requires matching block");
        column.blocks[0].second = state.raw();
        be.catalyst = {};
        require(encode_column(column, 55) == prior, "unchanged opaque form");
    }
}
} // namespace
