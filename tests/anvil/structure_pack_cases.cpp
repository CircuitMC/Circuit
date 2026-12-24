// SPDX-License-Identifier: AGPL-3.0-only
#include "column_fixture.hpp"
#include "../support/scenario.hpp"
#include "../support/jigsaw_pack.hpp"
#include "../support/structure_fixture.hpp"
#include "../../src/server/anvil_density.hpp"
#include <fstream>
#include <iterator>

namespace {
using namespace circuit::test;
namespace anvil = circuit::server::anvil;
namespace fs = std::filesystem;
constexpr circuit::entity::Uuid space{276, 26};

CIRCUIT_TEST("flat structure worlds archive only the selected external pack and preserve its binary geometry") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        jigsaw::write(pack, bundle);
        const auto active = jigsaw::load(bundle, pack);
        const auto select = [&](const std::vector<std::string>& sets) {
            return anvil::WorldgenSource::select_structures(bundle, {{}, {pack.root}}, active,
                                                           jigsaw::layers, jigsaw::plain, sets);
        };
        const auto preset = select(jigsaw::sets).value();
        require(preset.flat_structures() && !preset.vanilla() && preset.matches(bundle), "flat external source");
        require(!select({"lab:absent"}) && !select({}), "every selected set requires a resource");
        WorldDump dump;
        dump.entity_namespace = space;
        dump.next_entity_id = 1;
        dump.level(structure_fixture::overworld).chunks.push_back({.pos = {}});
        anvil::ExportOptions out{.seed = jigsaw::seed, .floor_y = 63, .spawn = {0, 64, 0},
                                 .expected_entity_namespace = space};
        out.structures = {true, false, jigsaw::sets};
        out.write_dimensions = true;
        const anvil::ImportOptions in{.entity_namespace = space, .read_flat_biome = true,
                                      .read_dimensions = true, .read_structure_settings = true};
        column_fixture::Directory dir;
        const auto first = dir.root / "first";
        anvil::export_pack_world(dump, bundle, first, preset, out).value();
        auto reopened = anvil::import_pack_world(first, bundle, preset, in).value();
        require(reopened.report.structures == out.structures && reopened.report.flat_layers == jigsaw::layers &&
                reopened.report.flat_biome == jigsaw::plain && reopened.report.seed == jigsaw::seed,
                "the seed, flat profile and ordered selection survive import");
        const auto second = dir.root / "second";
        anvil::export_pack_world(reopened.state, bundle, second, preset, out).value();
        const auto read = [](const fs::path& path) {
            std::ifstream stream(path, std::ios::binary);
            require(stream.good(), "archived file exists");
            return std::string(std::istreambuf_iterator<char>(stream), {});
        };
        const auto archived = second / "datapacks" / pack.root.filename();
        for (const auto key : {jigsaw::template_name, jigsaw::frame, jigsaw::pool_name,
                              "data/lab/tags/worldgen/structure/frames.json"}) {
            const auto bytes = read(pack.root / key);
            require(!bytes.empty() && bytes == read(archived / key), "the original resource is byte exact");
        }
        auto different = out;
        different.structures.flat_sets.pop_back();
        const auto denied = dir.root / "denied";
        require(!anvil::export_pack_world(dump, bundle, denied, preset, different) && !fs::exists(denied),
                "a source and generator cannot name different sets");
        auto legacy = in;
        legacy.read_structure_settings = false;
        require(!anvil::import_pack_world(first, bundle, preset, legacy), "no implicit loss of structure settings");
        fs::create_directory(first / "datapacks" / "unselected");
        require(!preset.check_pack(bundle, first), "an extra companion directory changes the active pack list");
        std::ofstream(archived / jigsaw::template_name, std::ios::binary | std::ios::app).put('\0');
        require(!preset.check_pack(bundle, second) && !anvil::import_pack_world(second, bundle, preset, in),
                "a modified template is rejected before accepting a single column");
        std::ofstream(pack.root / jigsaw::template_name, std::ios::binary | std::ios::app).put('\0');
        require(!select(jigsaw::sets), "a modified source cannot be rebound to an earlier data pack fingerprint");
    }
}
} // namespace
