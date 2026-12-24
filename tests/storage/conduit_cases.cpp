// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "format_records.hpp"
#include <circuit/gameplay/conduit.hpp>
#include <circuit/storage/world_directory.hpp>

namespace {
using namespace circuit::contracts;
using namespace circuit::gameplay;
using namespace circuit::storage::detail;
using circuit::test::require;
namespace storage = circuit::storage;

CIRCUIT_TEST("conduit marker 189 preserves dormant targets and independent ambient deadlines") {
    constexpr BlockPos at{-4, 67, 8};
    constexpr circuit::entity::Uuid id{0xffc9aa2010024abcULL, 0x8f7c77ff32493302ULL};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto dimension : level_order) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        const auto type = registry::find_block(bundle.schema.content_release, "conduit").value();
        const auto state = BlockState::registered(registry::block(type).default_state);
        const ChunkKey key{dimension, chunk_of(at)};
        storage::Checkpoint image{game, std::string(portal_rules), 14, {}, {}};
        image.state.entity_namespace = circuit::entity::Uuid{14, 99};
        image.state.next_entity_id = 1;
        auto& level = image.state.level(dimension);
        level.chunks.push_back({key.pos, 1, ChunkLevel::unloaded, 34, 34});
        level.blocks.emplace_back(at, state.raw());
        level.next_block_entity_order = 1;
        auto& box = level.block_entities.emplace_back(at, BlockEntity{}).second;
        box.kind = BlockType::other;
        const auto prior = encode_column(level, 55);
        require(prior.at(11) != std::byte{189} && decode_column(prior, key, 55) == circuit::test::column_payload(level), "opaque prior form");
        for (bool active : {false, true}) for (bool linked : {false, true}) {
            conduit::State core{.short_after = active ? 0x8000000000001301ULL : 0ULL, .active = active};
            if (linked) core.target = id;
            box.conduit = conduit::Record(core);
            auto bytes = encode_column(level, 55);
            require(bytes.at(11) == std::byte{189} && decode_column(bytes, key, 55) == circuit::test::column_payload(level),
                    "both high UUID halves and the unsigned deadline");
            bytes.at(11) = std::byte{188};
            require(!decode_column(bytes, key, 55), "marker required");
            require(storage::decode_checkpoint(storage::encode_checkpoint(image)) == image, "exact core state");
        }
        box.slots.emplace_back();
        require(!box.valid_conduit() && !level.valid_bound_inventories(false, false), "no hidden inventory");
        box.slots.clear();
        level.blocks[0].second = blocks::stone().raw();
        require(!level.valid_bound_inventories(false, false), "conduit data requires a matching block");
        level.blocks[0].second = state.raw();
        box.conduit = {};
        require(encode_column(level, 55) == prior, "opaque column unchanged");
    }
}
} // namespace
