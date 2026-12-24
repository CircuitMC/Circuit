// SPDX-License-Identifier: AGPL-3.0-only
#include "column_fixture.hpp"
#include "../support/scenario.hpp"
#include "../support/spatial_jigsaw.hpp"
#include "../../src/server/anvil_density.hpp"
#include <fstream>
#include <iterator>

namespace {
using namespace circuit::test;
namespace anvil = circuit::server::anvil;

CIRCUIT_TEST("a spatial generator archive keeps raw structure templates and tags with its terrain resources") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        jigsaw::spatial(pack, bundle);
        const auto active = jigsaw::load(bundle, pack);
        const auto selected = anvil::WorldgenSource::select(bundle, {{}, {pack.root}}, active, "lab:hollow").value();
        const StructureSettings enabled{true, false, {}};
        const auto worldgen = selected.generator(jigsaw::seed, false, enabled);
        require(selected.spatial() && selected.matches_generator(jigsaw::seed, worldgen, false, enabled) &&
                !selected.matches_generator(jigsaw::seed, worldgen, false, {}),
                "noise placement must retain the generate_features bit");
        for (const auto key : {jigsaw::template_name, jigsaw::pool_name, jigsaw::frame,
                               "data/lab/tags/worldgen/structure/frames.json", pack.settings}) {
            column_fixture::Directory world;
            selected.write_pack(world.root).value();
            selected.check_pack(bundle, world.root).value();
            const auto archived = world.root / "datapacks" / pack.root.filename() / key;
            const auto read = [](const auto& path) {
                std::ifstream stream(path, std::ios::binary);
                return std::string(std::istreambuf_iterator<char>(stream), {});
            };
            const auto bytes = read(archived);
            require(!bytes.empty() && bytes == read(pack.root / key), "original bytes preserved");
            std::ofstream(archived, std::ios::binary | std::ios::app) << ' ';
            require(!selected.check_pack(bundle, world.root), "a changed resource cannot stand in for the original");
        }
        pack.files["data/lab/recipe/other.json"] = "{}";
        pack.save();
        require(!anvil::WorldgenSource::select(bundle, {{}, {pack.root}}, jigsaw::load(bundle, pack), "lab:hollow"),
                "the extracted structure subset cannot conceal an unrelated pack file");
    }
}
}
