// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "format_records.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/sign.hpp>
#include <circuit/storage/world_directory.hpp>

namespace {
using namespace circuit::contracts;
using namespace circuit::gameplay;
using namespace circuit::storage::detail;
using circuit::test::require;
namespace storage = circuit::storage;

CIRCUIT_TEST("marker 170 binds sign faces and the editing lock to the right mount") {
    constexpr BlockPos at{-4, 67, 8};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto dimension : level_order) for (bool hanging : {true, false}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        const auto type = registry::find_block(bundle.schema.content_release, hanging ? "cherry_wall_hanging_sign" : "mangrove_sign").value();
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
        require(prior.at(11) != std::byte{170} && decode_column(prior, key, 55) == circuit::test::column_payload(column), "opaque prior form");
        SignText record{.hanging = hanging, .editor = {14, 45}};
        record.front.lines = {"top", "A \"quotation\"", "", "last line"};
        record.back.lines = {"\xE2\x98\x83", "2", "3", std::string(384, 'x')};
        record.back.glowing = true;
        record.front.color = 14;
        for (bool waxed : {false, true}) {
            if (waxed) {
                record.editor = {};
                record.waxed = true;
            }
            be.sign = SignRecord(record);
            auto bytes = encode_column(column, 55);
            require(bytes.at(11) == std::byte{170} && decode_column(bytes, key, 55) == circuit::test::column_payload(column),
                    "both faces, optional editor and wax");
            bytes[11] = std::byte{169};
            require(!decode_column(bytes, key, 55), "unmarked sign");
            require(storage::decode_checkpoint(storage::encode_checkpoint(image)) == image, "native sign image");
            column.blocks.front().second = blocks::stone().raw();
            require(!column.valid_bound_inventories(false, false), "foreign host");
            column.blocks.front().second = state.raw();
            auto changed = record;
            changed.hanging = !hanging;
            be.sign = SignRecord(changed);
            require(!column.valid_bound_inventories(false, false), "hanging and ordinary records cannot cross");
        }
        record.editor = {12, 2};
        be.sign = SignRecord(record);
        require(!be.valid_sign(), "no editing lock when waxed");
        record.editor = {};
        record.back.lines[3] += '!';
        be.sign = SignRecord(record);
        require(!be.valid_sign(), "UTF-16 limit");
        record.back.lines[3].clear();
        be.sign = SignRecord(record);
        be.campfire.emplace();
        require(!be.valid_sign(), "exclusive block entity");
        be.campfire.reset();
        be.sign = {};
        require(encode_column(column, 55) == prior, "restored old record");
    }
}
} // namespace
