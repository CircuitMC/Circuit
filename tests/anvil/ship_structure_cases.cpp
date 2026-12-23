// SPDX-License-Identifier: AGPL-3.0-only
#include "column_fixture.hpp"
#include "../support/scenario.hpp"
#include "../support/ship_pack.hpp"
#include "../support/structure_fixture.hpp"
#include <circuit/server/anvil.hpp>

namespace {
using namespace circuit::test;
namespace ship = circuit::test::ship_sample;
namespace file = circuit::test::column_fixture;
namespace anvil = circuit::server::anvil;
constexpr circuit::entity::Uuid namespace_id{276, 205};

CIRCUIT_TEST("a neighbouring ship slice keeps the original Anvil work and reference count in an unfinished owner") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        DensityPack pack;
        ship::populate(pack, bundle, true, -64);
        const auto pass = ship::make(pack, bundle).value()->structures();
        const auto partial = pass->initial({}).value();
        circuit::protocol::Reader input(partial.bytes());
        auto nbt = circuit::protocol::nbt::read_network(input).value();
        auto index = *nbt.find("structures");
        auto starts = *index.find("starts");
        auto root = *starts.find("lab:frame");
        root.set("references", ship::Tag::int_(3));
        starts.set("lab:frame", std::move(root));
        index.set("starts", std::move(starts));
        nbt.set("structures", std::move(index));
        nbt.set("unhandled", ship::Tag::int_array({-4,9,40}));
        WorldDump world;
        world.entity_namespace = namespace_id;
        world.next_entity_id = 1;
        world.level(DimensionId::overworld).chunks.push_back({.pos = {}});
        file::Directory dir;
        const auto source = dir.root / "source", target = dir.root / "target";
        const anvil::ExportOptions out{.expected_entity_namespace = namespace_id};
        const anvil::ImportOptions in{.entity_namespace = namespace_id};
        anvil::export_world(world, bundle, source, out).value();
        file::write(source, nbt);
        auto live = anvil::import_world(source, bundle, in).value();
        auto& old = live.state.level(DimensionId::overworld).pending_structures.at({});
        const auto reindexed = old.structures().shift_ships(bundle, {{"lab:frame",45}}).value();
        require(ship::y(reindexed) == 45 && reindexed.start("lab:frame")->references == 3,
                "shift the retained piece after the adjacent slice");
        old = old.with_index(bundle, reindexed).value();
        anvil::export_world(live.state, bundle, target, out).value();
        const auto copied = file::read(target);
        require(*copied.find("unhandled") == *nbt.find("unhandled") &&
                *copied.find("Status") == *nbt.find("Status"), "exact status and unknown data");
        const auto again = anvil::import_world(target, bundle, in).value();
        require(again.state.overworld().pending_structures.at({}) == old,
                "the saved compound remains a resumable structure index");
    }
}
} // namespace
