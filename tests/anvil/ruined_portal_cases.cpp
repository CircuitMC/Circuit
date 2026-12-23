// SPDX-License-Identifier: AGPL-3.0-only
#include "column_fixture.hpp"
#include "../support/scenario.hpp"
#include "../support/portal_pack.hpp"
#include "../support/structure_fixture.hpp"
#include <circuit/server/anvil.hpp>

namespace circuit::test {
namespace {
namespace rupo = portal_sample;

CIRCUIT_TEST("Anvil retains the complete ruined portal configuration and requires it for continuation") {
    for (auto id : {"java-1.21.4","java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id,portal_rules);
        DensityPack pack;
        rupo::write(pack,bundle,rupo::setup("on_land_surface"),{16,16,16});
        const auto terrain = ship_sample::make(pack,bundle).value();
        const auto program = terrain->structures();
        const auto owner = program->initial({}).value();
        protocol::Reader input(owner.bytes());
        auto root = protocol::nbt::read_network(input).value();
        auto indices = *root.find("structures");
        auto starts = *indices.find("starts");
        auto frame = *starts.find("lab:frame");
        auto piece = rupo::piece(owner.structures());
        auto fields = *piece.find("Properties");
        fields.set("cold",rupo::Tag::boolean(true));
        piece.set("Properties",std::move(fields));
        frame.set("Children",rupo::Tag::list(rupo::TagType::compound)).push(std::move(piece));
        starts.set("lab:frame",std::move(frame));
        indices.set("starts",std::move(starts));
        root.set("structures",std::move(indices));
        const auto changed = PendingStructureColumn::read(bundle,DimensionId::overworld,{},
            structure_fixture::bytes(root)).value();
        WorldDump world;
        world.next_entity_id = 1;
        world.entity_namespace = entity::Uuid{276,1185};
        auto& level = world.level(DimensionId::overworld);
        level.chunks.push_back({.pos={1,0}});
        level.pending_structures.emplace(ChunkPos{},changed);
        column_fixture::Directory dir;
        const auto path = dir.root / "archive";
        server::anvil::export_world(world,bundle,path,{.expected_entity_namespace=world.entity_namespace}).value();
        const auto loaded = server::anvil::import_world(path,bundle,{.entity_namespace=world.entity_namespace}).value();
        const auto& copy = loaded.state.overworld().pending_structures.at({});
        require(copy==changed && rupo::piece(copy.structures()).find("Properties")->find("cold")->integer()==1,
                "a cold flag survives lossless import even when it disagrees with the local biome");
        require(!program->resume({},copy,ship_sample::empty) &&
                program->resume({},owner,ship_sample::empty).has_value(),
                "only a compatible configuration can complete the column");
    }
}
} // namespace
} // namespace circuit::test
