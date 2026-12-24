// SPDX-License-Identifier: AGPL-3.0-only
#include "column_fixture.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/bell.hpp>
#include <circuit/server/anvil.hpp>
#include <circuit/storage/world_directory.hpp>

namespace {
using namespace circuit::test;
namespace fixture = circuit::test::column_fixture;
namespace anvil = circuit::server::anvil;
namespace storage = circuit::storage;
using fixture::Tag;

CIRCUIT_TEST("bell checkpoints retain pending faces while an Anvil round trip preserves the powered mount") {
    constexpr BlockPos at{0, 0, 0};
    constexpr circuit::entity::Uuid space{15, 14};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        const auto type = registry::find_block(bundle.schema.content_release, "bell").value();
        const std::vector<registry::Property> props{{"attachment", "floor"}, {"facing", "east"}, {"powered", "true"}};
        const auto mounted = BlockState::registered(registry::state_of(type, props).value());
        storage::Checkpoint image{game, std::string(portal_rules), 14, {}, {}};
        auto& world = image.state;
        world.entity_namespace = space;
        world.next_entity_id = 1;
        auto& level = world.level(DimensionId::overworld);
        level.chunks.push_back({{0, 0}, 1, ChunkLevel::unloaded, 34, 34});
        level.blocks.emplace_back(at, mounted.raw());
        level.next_block_entity_order = 1;
        level.block_entities.emplace_back(at, BlockEntity{}).second.kind = BlockType::other;
        level.block_events.push_back({at, BlockType::other, 3, 4});
        level.block_events.push_back({at, BlockType::other, 3, 5});
        require(storage::decode_checkpoint(storage::encode_checkpoint(image)) == image, "two pending directions survive");
        level.block_events.clear();
        const anvil::ExportOptions out{.expected_entity_namespace = space};
        const anvil::ImportOptions in{.entity_namespace = space, .read_flat_biome = true};
        fixture::Directory dir;
        const auto path = dir.root / "stored";
        const auto saved = anvil::export_world(world, bundle, path, out);
        require(saved.has_value(), saved ? "" : saved.error());
        const auto column = fixture::read(path);
        const auto& row = column.find("block_entities")->items().at(0);
        require(row.find("id") && *row.find("id") == Tag::string("minecraft:bell") && !row.find("Items"), "ordinary bell tag");
        const auto loaded = anvil::import_world(path, bundle, in);
        require(loaded && loaded->state.overworld().blocks == level.blocks &&
                loaded->state.overworld().block_entities.size() == 1, "powered state and mounting survive");
        const auto second = dir.root / "again";
        require(anvil::export_world(loaded->state, bundle, second, out).has_value() &&
                circuit::protocol::nbt::canonical(fixture::read(second).find("block_entities")->items().at(0)) ==
                circuit::protocol::nbt::canonical(row), "retain the imported bell record");
    }
}
} // namespace
