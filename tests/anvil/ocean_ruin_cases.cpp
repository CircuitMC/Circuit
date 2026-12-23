// SPDX-License-Identifier: AGPL-3.0-only
#include "column_fixture.hpp"
#include "../support/scenario.hpp"
#include "../support/ruin_pack.hpp"
#include "../support/structure_fixture.hpp"
#include <circuit/server/anvil.hpp>

namespace circuit::test {
namespace {
namespace reef = ruin_sample;

CIRCUIT_TEST("Anvil keeps settled and untouched ocean ruin pieces together with opaque unfinished work") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        reef::write(pack,bundle,true);
        const auto terrain = ship_sample::make(pack,bundle).value();
        const auto pass = terrain->structures();
        const auto result = pass->column(reef::east,ship_sample::empty).value();
        const auto& original = result.origins.at(reef::owner);
        protocol::Reader input(original.bytes());
        auto nbt = protocol::nbt::read_network(input).value();
        auto index = *nbt.find("structures");
        auto starts = *index.find("starts");
        auto frame = *starts.find("lab:frame");
        frame.set("references", reef::Tag::int_(4));
        starts.set("lab:frame",std::move(frame));
        index.set("starts",std::move(starts));
        nbt.set("structures",std::move(index));
        nbt.set("opaque",reef::Tag::long_array({7,8,-3}));
        const auto kept = PendingStructureColumn::read(bundle,DimensionId::overworld,
            reef::owner,structure_fixture::bytes(nbt)).value();
        WorldDump world;
        world.next_entity_id = 1;
        world.entity_namespace = entity::Uuid{276, 1179};
        auto& level = world.level(DimensionId::overworld);
        level.chunks.push_back({.pos = {}});
        level.pending_structures.emplace(reef::owner, kept);
        column_fixture::Directory dir;
        const auto folder = dir.root / "archive";
        server::anvil::export_world(world,bundle,folder,{.expected_entity_namespace = world.entity_namespace}).value();
        const auto reload = server::anvil::import_world(folder,bundle,{.entity_namespace = world.entity_namespace}).value();
        const auto& received = reload.state.overworld().pending_structures.at(reef::owner);
        const auto phases = reef::levels(received.structures());
        require(phases[0] == 90 && phases[3] == 48 && phases[5] == 48 && phases[6] == 90 &&
                received.structures().start("lab:frame")->references == 4 && received == kept,
                "an opaque stage remains byte-identical across region compression");
        require(!pass->resume(reef::owner,received,ship_sample::empty),
                "preservation cannot grant permission to regenerate unrecognised work");
    }
}
} // namespace
} // namespace circuit::test
