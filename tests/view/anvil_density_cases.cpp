// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/anvil_density.hpp"
#include "../support/density_pack.hpp"
#include <circuit/protocol/nbt.hpp>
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

CIRCUIT_TEST("Anvil biome sources preserve mixed air sections and reject a column from another biome field") {
    using namespace server::anvil;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_simulation(id);
        DensityPack pack, temp;
        const auto select = [&] {
            pack.save();
            const data::PackOptions options{{}, {pack.root}};
            const auto active = data::DataPacks::load(bundle, options, {}).value();
            return WorldgenSource::select(bundle, options, active, "lab:hollow").value();
        };
        const auto plains = select();
        constexpr auto fixed = R"({"type":"minecraft:fixed","biome":"minecraft:plains"})";
        constexpr auto grid = R"({"type":"minecraft:checkerboard","scale":30,"biomes":[
            "minecraft:plains","minecraft:desert","minecraft:forest"]})";
        pack.replace(pack.preset, fixed, grid);
        for (auto name : {"forest", "desert"})
            pack.files[std::string("data/minecraft/worldgen/biome/") + name + ".json"] = pack.files[pack.plains];
        const auto checker = select();
        const auto source = checker.biomes(bundle, 138).value();
        const auto cells = source->column({-1, 0});
        require(cells[0] == 2 && cells[1] == 0 && cells[2] == 1, "first section spans multiple squares");
        gameplay::WorldDump state{};
        state.next_entity_id = 1;
        auto& level = state.level(contracts::DimensionId::overworld);
        level.chunks.push_back({{-1, 0}, 1, gameplay::ChunkLevel::border, 33, 34, 0, 0});
        level.blocks.emplace_back(contracts::BlockPos{-1, 48, 2}, gameplay::blocks::glass().raw());
        ExportOptions out;
        out.seed = 138;
        out.spawn = {0, 47, 0};
        const auto target = temp.root / "save", uniform = temp.root / "uniform";
        require(export_pack_world(state, bundle, target, checker, out).has_value(), "export checkerboard");
        const auto actual = import_pack_world(target, bundle, checker);
        require(actual && actual->report.seed == 138 && actual->state.overworld().blocks == level.blocks,
                "read mixed palette and verify the edit");
        require(export_pack_world(state, bundle, uniform, plains, out).has_value(), "export the same column with one biome");
        const auto name = "region/r.-1.0.mca";
        fs::copy_file(uniform / name, target / name, fs::copy_options::overwrite_existing);
        ImportOptions permissive;
        permissive.unsupported = Unsupported::substitute;
        require(!import_pack_world(target, bundle, checker) && !import_pack_world(target, bundle, checker, permissive),
                "a substituted or edited biome cannot disappear silently");
    }
}

CIRCUIT_TEST("Anvil climate parameters carry scalar and interval values and their original biome order") {
    using namespace server::anvil;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_simulation(id);
        DensityPack pack, temp;
        pack.replace(pack.preset, R"({"type":"minecraft:fixed","biome":"minecraft:plains"})",
                     R"({"type":"minecraft:multi_noise","biomes":[
              {"biome":"minecraft:forest","parameters":{"temperature":0,"humidity":0,"continentalness":0,
                   "erosion":0,"depth":[-1,-0.05],"weirdness":0,"offset":0.125}},
              {"biome":"minecraft:plains","parameters":{"temperature":0,"humidity":0,"continentalness":0,
                   "erosion":0,"depth":1,"weirdness":0,"offset":0}}]})");
        pack.replace(pack.settings, R"("depth":0)", R"("depth":"lab:y")");
        pack.files["data/minecraft/worldgen/biome/forest.json"] = pack.files[pack.plains];
        pack.save();
        const data::PackOptions options{{}, {pack.root}};
        const auto active = data::DataPacks::load(bundle, options, {}).value();
        const auto selected = WorldgenSource::select(bundle, options, active, "lab:hollow").value();
        const auto gen = selected.generator(91);
        const auto* def = gen.find("dimensions")->find("minecraft:overworld")->find("generator")->find("biome_source");
        const auto& regions = def->find("biomes")->items();
        require(regions.size() == 2 && regions.front().find("biome")->text() == "minecraft:forest" &&
                regions.front().find("parameters")->find("depth")->items().size() == 2 &&
                regions.front().find("parameters")->find("offset")->real() == .125 &&
                regions.back().find("parameters")->find("depth")->real() == 1, "data-driven climate source");
        gameplay::WorldDump state{};
        state.next_entity_id = 1;
        auto& level = state.level(contracts::DimensionId::overworld);
        level.chunks.push_back({{0, 0}, 1, gameplay::ChunkLevel::border, 33, 34, 0, 0});
        ExportOptions out;
        out.seed = 91;
        out.spawn = {0, 47, 0};
        const auto target = temp.root / "save";
        require(export_pack_world(state, bundle, target, selected, out).has_value(), "export climate intervals");
        require(import_pack_world(target, bundle, selected).has_value(), "reconstruct the same vertical transition");
    }
}

CIRCUIT_TEST("wooded density exports keep both the height field and its named vegetation providers") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        DensityPack pack, dest;
        pack.spatial();
        pack.forest();
        pack.save();
        const data::PackOptions options{{}, {pack.root}};
        const auto select = [&] {
            return WorldgenSource::select(b, options, data::DataPacks::load(b, options, {}).value(), "lab:hollow");
        };
        auto source = select().value();
        const auto gen = source.generator(41);
        const auto* over = gen.find("dimensions")->find("minecraft:overworld")->find("generator");
        require(over->find("type")->text() == "minecraft:noise" && over->find("settings")->text() == "lab:hollow",
                "trees are part of the noise preset, not a flat world");
        source.write_pack(dest.root).value();
        const auto root = dest.root / "datapacks" / pack.root.filename();
        require(source.check_pack(b, dest.root).has_value() && fs::is_regular_file(root / pack.placement) &&
                fs::is_regular_file(root / pack.tree) && fs::is_regular_file(root / pack.shape), "complete round trip");
        std::ofstream(root / pack.placement) << "{}";
        require(!source.check_pack(b, dest.root), "changed tree placement");
        pack.files["data/lab/worldgen/placed_feature/unrelated.json"] = pack.files.at(pack.placement);
        pack.save();
        require(!select(), "no unrelated or untracked feature files");
    }
}

CIRCUIT_TEST("Anvil spatial depth preserves both explicit surface fields while rejecting unrelated built-in names") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_simulation(id);
        DensityPack pack, output;
        pack.spatial();
        pack.replace(pack.settings, R"({"type":"minecraft:sequence","sequence":[]})",
            R"({"type":"minecraft:condition","if_true":{"type":"minecraft:stone_depth","surface_type":"floor",
                "offset":1,"add_surface_depth":true,"secondary_depth_range":4},
                "then_run":{"type":"minecraft:block","result_state":{"Name":"minecraft:granite"}}})");
        constexpr auto primary = "data/minecraft/worldgen/noise/surface.json";
        constexpr auto secondary = "data/minecraft/worldgen/noise/surface_secondary.json";
        pack.files[primary] = R"({"firstOctave":-3,"amplitudes":[1,0,0.375]})";
        pack.files[secondary] = R"({"firstOctave":-4,"amplitudes":[0.625,0.25]})";
        const auto select = [&] {
            pack.save();
            const data::PackOptions options{{}, {pack.root}};
            auto active = data::DataPacks::load(bundle, options, {}).value();
            return WorldgenSource::select(bundle, options, active, "lab:hollow");
        };
        const auto source = select().value();
        source.write_pack(output.root).value();
        const auto root = output.root / "datapacks" / pack.root.filename();
        require(fs::is_regular_file(root / primary) && fs::is_regular_file(root / secondary) &&
                source.check_pack(bundle, output.root).has_value(), "carry the two fields unchanged");
        std::ofstream(root / secondary, std::ios::app) << ' ';
        require(!source.check_pack(bundle, output.root), "every byte contributes to the pack identity");
        pack.files["data/minecraft/worldgen/noise/unrelated.json"] = pack.files[secondary];
        require(!select(), "worldgen conversion does not allow arbitrary built-in names");
    }
}

CIRCUIT_TEST("custom density worlds reject terrain history that would change neighbouring chunks") {
    using namespace server::anvil;
    using protocol::nbt::Tag;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_simulation(id);
        DensityPack pack, temp;
        pack.save();
        const data::PackOptions options{{}, {pack.root}};
        const auto active = data::DataPacks::load(bundle, options, {}).value();
        const auto preset = WorldgenSource::select(bundle, options, active, "lab:hollow").value();
        gameplay::WorldDump state{};
        state.next_entity_id = 1;
        state.level(contracts::DimensionId::overworld).chunks.push_back({{}, 1, gameplay::ChunkLevel::border, 33, 34, 0, 0});
        const auto target = temp.root / "save";
        require(export_pack_world(state, bundle, target, preset, {}).has_value(), "export registered density source");
        const auto write = [&](const Tag& root) {
            // One uncompressed chunk at slot zero, immediately after the two header sectors.
            protocol::Writer data;
            protocol::nbt::write_named(data, "", root);
            const auto bytes = data.take();
            require(bytes.size() < 4091, "one sector");
            protocol::Writer head;
            head.i32(0x201);
            auto region = head.take();
            region.resize(8192);
            protocol::Writer body;
            body.i32(static_cast<std::int32_t>(bytes.size() + 1)).u8(3);
            const auto prefix = body.take();
            region.insert(region.end(), prefix.begin(), prefix.end());
            region.insert(region.end(), bytes.begin(), bytes.end());
            region.resize(12288);
            std::ofstream stream(target / "region/r.0.0.mca", std::ios::binary | std::ios::trunc);
            stream.write(reinterpret_cast<const char*>(region.data()), static_cast<std::streamsize>(region.size()));
            require(stream.good(), "write source chunk");
        };
        ImportOptions relaxed;
        relaxed.unsupported = Unsupported::substitute;
        for (auto status : {"minecraft:noise", "minecraft:full"}) {
            auto clean = Tag::compound();
            clean.set("Status", Tag::string(status));
            clean.set("DataVersion", Tag::int_(bundle.data_version));
            clean.set("xPos", Tag::int_(0));
            clean.set("zPos", Tag::int_(0));
            for (auto marker : {"blending_data", "below_zero_retrogen", "starts", "References"}) {
                auto root = clean;
                const bool legacy = std::string_view(marker) == "blending_data" || std::string_view(marker) == "below_zero_retrogen";
                if (legacy) root.set(marker, Tag::compound());
                else {
                    auto entries = Tag::compound(), structures = Tag::compound();
                    entries.set("minecraft:village", Tag::compound());
                    structures.set(marker, std::move(entries));
                    root.set("structures", std::move(structures));
                }
                write(root);
                const auto input = import_pack_world(target, bundle, preset, relaxed);
                require(!input && input.error().contains(legacy ? "legacy terrain blending" : "structure terrain"),
                        "even the substitution reader must preserve a generator boundary");
            }
        }
    }
}

CIRCUIT_TEST("woodland Anvil export preserves both sides of a biome boundary and its placed feature") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        DensityPack pack, dest;
        pack.spatial();
        constexpr auto other = "data/minecraft/worldgen/biome/forest.json";
        pack.files[other] = pack.files[pack.plains];
        pack.forest();
        pack.replace(pack.preset, R"({"type":"minecraft:fixed","biome":"minecraft:plains"})",
                     R"({"type":"minecraft:checkerboard","scale":0,"biomes":["minecraft:forest","minecraft:plains"]})");
        pack.replace(pack.placement, R"("WORLD_SURFACE_WG"}])", R"("WORLD_SURFACE_WG"},{"type":"minecraft:biome"}])");
        pack.save();
        const data::PackOptions options{{}, {pack.root}};
        const auto source = WorldgenSource::select(b, options, data::DataPacks::load(b, options, {}).value(), "lab:hollow").value();
        const auto field = source.biomes(b, 41).value();
        require(field->palette().size() == 2 && field->palette().front() == "minecraft:forest", "palette order");
        source.write_pack(dest.root).value();
        const auto root = dest.root / "datapacks" / pack.root.filename();
        require(source.check_pack(b, dest.root).has_value() && fs::is_regular_file(root / pack.placement) &&
                fs::is_regular_file(root / pack.tree) && fs::is_regular_file(root / other), "retain feature and both biomes");
        std::ofstream(root / other) << pack.files[pack.plains];
        require(!source.check_pack(b, dest.root), "a change in membership cannot be ignored");
    }
}

CIRCUIT_TEST("woodland Anvil export keeps a matching plain description and normalizes a multi-release manifest") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        for (bool multi : {false, true}) {
            DensityPack pack, dest;
            pack.forest();
            const auto format = std::to_string(b.schema.data_pack_format);
            if (!multi) pack.files["pack.mcmeta"] =
                R"({ "pack": { "description": "North grove", "pack_format": )" + format + " } }\n";
            const auto original = pack.files.at("pack.mcmeta");
            pack.save();
            const data::PackOptions options{{}, {pack.root}};
            const auto source = WorldgenSource::select(b, options, data::DataPacks::load(b, options, {}).value(), "lab:hollow").value();
            pack.files["pack.mcmeta"] = "{}";
            pack.save();
            source.write_pack(dest.root).value();
            std::ifstream data(dest.root / "datapacks" / pack.root.filename() / "pack.mcmeta", std::ios::binary);
            const std::string saved{std::istreambuf_iterator<char>(data), std::istreambuf_iterator<char>()};
            require(source.check_pack(b, dest.root).has_value(), "reopen the captured pack");
            if (multi) require(saved != original && saved.find("\"pack_format\":" + format) != std::string::npos,
                               "export a release-specific manifest");
            else require(saved == original, "retain the original description, spacing and order");
        }
    }
}

CIRCUIT_TEST("woodland checkerboards export the explicit default scale and accept the older omitted value only") {
    using protocol::nbt::Tag;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        DensityPack pack;
        pack.files["data/minecraft/worldgen/biome/desert.json"] = pack.files[pack.plains];
        pack.forest();
        pack.replace(pack.preset, R"({"type":"minecraft:fixed","biome":"minecraft:plains"})",
                     R"({"type":"minecraft:checkerboard","scale":2,
                         "biomes":["minecraft:plains","minecraft:desert","minecraft:desert"]})");
        const auto select = [&] {
            pack.save();
            const data::PackOptions options{{}, {pack.root}};
            const auto active = data::DataPacks::load(bundle, options, {}).value();
            return WorldgenSource::select(bundle, options, active, "lab:hollow").value();
        };
        const auto source = select();
        const auto original = source.generator(41);
        const auto& dimension = *original.find("dimensions")->find("minecraft:overworld");
        const auto& generator = *dimension.find("generator");
        const auto& grid = *generator.find("biome_source");
        require(grid.find("scale") && *grid.find("scale") == Tag::int_(2) &&
                grid.find("biomes")->items().size() == 3 && source.matches_generator(41, original),
                "the external world writes scale 2 and the repeated palette slot");
        auto modified = [&](Tag value) {
            auto gen = generator, world = dimension, dims = Tag::compound(), root = original;
            gen.set("biome_source", std::move(value));
            world.set("generator", std::move(gen));
            dims.set("minecraft:overworld", std::move(world));
            root.set("dimensions", std::move(dims));
            return root;
        };
        auto old = Tag::compound();
        old.set("type", *grid.find("type"));
        old.set("biomes", *grid.find("biomes"));
        const auto omitted = modified(old);
        require(source.matches_generator(41, omitted) && !source.matches_generator(42, omitted), "exact older profile");
        for (auto bad : {Tag::int_(1), Tag::byte(2), Tag::string("2")}) {
            old.set("scale", std::move(bad));
            require(!source.matches_generator(41, modified(old)), "do not coerce scale");
        }
        pack.replace(pack.preset, R"("scale":2)", R"("scale":1)");
        require(!select().matches_generator(41, omitted), "a nondefault profile requires its scale");
    }
}
} // namespace
