// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/anvil_density.hpp"
#include "../support/density_pack.hpp"
#include <fstream>

namespace {
using namespace circuit;
using server::anvil::WorldgenSource;
using test::DensityPack;
using test::require;
namespace fs = std::filesystem;

CIRCUIT_TEST("Anvil density sources carry the exact custom generator and only the selected pack JSON") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_simulation(id);
        DensityPack pack, output;
        pack.strata();
        pack.save();
        std::ofstream(pack.root / "scratch.log") << "outside pack data";
        const data::PackOptions options{{}, {pack.root}};
        auto active = data::DataPacks::load(bundle, options, {}).value();
        auto source = WorldgenSource::select(bundle, options, active, "lab:hollow").value();
        require(source.entry() == "file/" + pack.root.filename().string(), "file pack identity");
        const auto gen = source.generator(static_cast<std::uint64_t>(-41));
        require(gen.find("seed")->integer() == -41 && gen.find("generate_features")->integer() == 0 &&
                gen.find("dimensions")->keys().size() == 1, "one custom dimension without structures");
        const auto* over = gen.find("dimensions")->find("minecraft:overworld")->find("generator");
        require(over->find("settings")->text() == "lab:hollow" && over->find("type")->text() == "minecraft:noise" &&
                over->find("biome_source")->find("biome")->text() == "minecraft:plains", "named fixed biome settings");
        source.write_pack(output.root).value();
        const auto root = output.root / "datapacks" / pack.root.filename();
        require(!fs::exists(root / "scratch.log") && source.check_pack(bundle, output.root).has_value(),
                "worldgen resources round trip without unrelated files");
        require(!source.write_pack(output.root), "never overwrite an existing pack directory");
        std::ofstream(root / pack.shape, std::ios::app) << ' ';
        require(!source.check_pack(bundle, output.root), "a different shape file fails the content check");
        require(!WorldgenSource::select(bundle, options, active, "lab:other"), "different preset");
        pack.files[pack.gradient] += ' ';
        pack.save();
        require(!WorldgenSource::select(bundle, options, active, "lab:hollow"), "a changed input cannot be selected");
    }
}

CIRCUIT_TEST("Anvil density conversion rejects links and non-worldgen resources even when the graph is supported") {
    const auto& bundle = **contracts::BundleRegistry::select_for_simulation("java-1.21.8");
    DensityPack pack;
    pack.save();
    const data::PackOptions options{{}, {pack.root}};
    const auto select = [&] {
        auto active = data::DataPacks::load(bundle, options, {}).value();
        return WorldgenSource::select(bundle, options, active, "lab:hollow");
    };
    auto source = select().value();
    DensityPack output;
    fs::create_directory_symlink(pack.root, output.root / "datapacks");
    require(!source.check_pack(bundle, output.root) && !source.write_pack(output.root), "cannot follow an existing link");
    fs::create_symlink(pack.root / pack.shape, pack.root / "data/alias");
    require(!select(), "linked path in a pack");
    fs::remove(pack.root / "data/alias");
    pack.files["data/lab/recipe/other.json"] = "{}";
    pack.save();
    require(!select(), "export cannot silently drop a recipe");
}

CIRCUIT_TEST("Anvil density conversion pins the selected pack and never writes a flat generator") {
    using namespace server::anvil;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_simulation(id);
        DensityPack pack, temp;
        pack.save();
        const data::PackOptions options{{}, {pack.root}};
        const auto active = data::DataPacks::load(bundle, options, {}).value();
        const auto preset = WorldgenSource::select(bundle, options, active, "lab:hollow").value();
        gameplay::WorldDump state{};
        state.next_entity_id = 1;
        auto& level = state.level(contracts::DimensionId::overworld);
        level.chunks.push_back({{-1, 0}, 1, gameplay::ChunkLevel::border, 33, 34, 0, 0});
        level.blocks.emplace_back(contracts::BlockPos{-1, 102, 2}, gameplay::blocks::glass().raw());
        ExportOptions out;
        out.seed = static_cast<std::uint64_t>(-9537);
        out.spawn = {0, 47, 0};
        const auto target = temp.root / "save";
        const auto exported = export_pack_world(state, bundle, target, preset, out);
        require(exported && exported->chunks == 1, "export with the complete pack");
        const auto actual = import_pack_world(target, bundle, preset);
        require(actual && actual->report.seed == out.seed && actual->report.spawn == out.spawn &&
                actual->state.overworld().blocks == level.blocks && actual->report.flat_layers.empty(),
                "load the custom generator with the saved block");
        ImportOptions ordinary;
        ordinary.read_flat_biome = true;
        require(!import_world(target, bundle, ordinary), "server import cannot continue a named preset as a flat floor");
        std::ofstream(target / "datapacks" / pack.root.filename() / pack.gradient, std::ios::app) << ' ';
        ordinary.unsupported = Unsupported::substitute;
        require(!import_pack_world(target, bundle, preset, ordinary), "no substitution of changed pack bytes");
        out.flat_layers.push_back({"minecraft:stone", 1});
        const auto bad = temp.root / "other";
        require(!export_pack_world(state, bundle, bad, preset, out) && !fs::exists(bad), "reject two generators");
    }
}
} // namespace
