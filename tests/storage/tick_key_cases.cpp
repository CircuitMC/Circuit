// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <stdexcept>

namespace {
using namespace circuit::test;
namespace storage = circuit::storage;

CIRCUIT_TEST("coarse scheduled keys keep checkpoint 55 and ordinary column bytes") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {player_rules, portal_rules}) {
            storage::Checkpoint c{id, std::string(rules), 5, {}, {}};
            c.state.next_entity_id = 1;
            c.state.entity_namespace = circuit::entity::Uuid{7, 1};
            const ChunkKey key{DimensionId::overworld, {}};
            auto& l = c.state.level(key.dimension);
            l.chunks.push_back({key.pos, 1, ChunkLevel::unloaded});
            l.ticks.push_back({TickList::block, {{0, 3, 0}, BlockType::other, 41, 1, 0}});
            l.next_suborder = 1;
            const auto bytes = storage::encode_checkpoint(c);
            const auto column = storage::detail::encode_column(l, 55);
            auto detached = l;
            detached.next_suborder = 0; // Counters belong to the complete level header.
            require(bytes.at(11) == std::byte{55} && storage::decode_checkpoint(bytes) == c, "plain player history");
            require(storage::detail::decode_column(column, key, 55) == detached, "coarse job has no inferred identity");
            l.ticks.front().tick.registry_target = 0;
            require(storage::encode_checkpoint(c) == bytes && storage::detail::encode_column(l, 55) == column,
                    "a zero target preserves both encodings");
        }
    }
}

CIRCUIT_TEST("reserved precise scheduled targets cannot be published as ordinary history") {
    storage::Checkpoint c{"java-1.21.8", std::string(portal_rules), 5, {}, {}};
    c.state.next_entity_id = 1;
    c.state.entity_namespace = circuit::entity::Uuid{7, 1};
    auto& l = c.state.level(DimensionId::overworld);
    l.chunks.push_back({{}, 1, ChunkLevel::unloaded});
    l.ticks.push_back({TickList::block, {{}, BlockType::other, 7, 0, 0, registry_tick_target(registry_block("sand"))}});
    l.next_suborder = 1;
    const auto fails = [](auto encode) {
        try {
            encode();
        } catch (const std::invalid_argument& ex) {
            return std::string_view(ex.what()).contains("scheduled target");
        }
        return false;
    };
    require(!storage::detail::saving_format(c) && fails([&] { (void)storage::encode_checkpoint(c); }) &&
                fails([&] { (void)storage::detail::encode_column(l, 55); }), "no checkpoint or column writer can drop a key");
}
} // namespace
