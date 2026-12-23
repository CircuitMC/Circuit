// SPDX-License-Identifier: AGPL-3.0-only
#include "column_fixture.hpp"
#include "../support/scenario.hpp"
#include "../support/trial_cells.hpp"
#include "../../src/server/anvil_density.hpp"
#include <fstream>

namespace circuit::test {
namespace {
CIRCUIT_TEST("a spatial trial archive binds named processors and their nested protection tags") {
    for (const auto* id : {"java-1.21.4","java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id,portal_rules);
        DensityPack pack;
        trial_sample::lamps(pack,bundle);
        const auto resources = trial_sample::resources(pack,bundle);
        const auto source = server::anvil::WorldgenSource::select(bundle,{{},{pack.root}},resources,"lab:hollow").value();
        for (const auto* key : {trial_sample::operator_rules,trial_sample::gate,"data/lab/tags/block/substrate.json"}) {
            column_fixture::Directory world;
            source.write_pack(world.root).value();
            source.check_pack(bundle,world.root).value();
            const auto path = world.root / "datapacks" / pack.root.filename() / key;
            require(std::filesystem::is_regular_file(path),"processor or block tag is present");
            std::ofstream(path,std::ios::app|std::ios::binary) << ' ';
            require(!source.check_pack(bundle,world.root),"changed operator definition is not the selected source");
        }
    }
}
} // namespace
} // namespace circuit::test
