// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/protocol/framing.hpp>
#include <circuit/protocol/nbt.hpp>
#include <circuit/server/anvil.hpp>
#include <filesystem>
#include <fstream>
#include <optional>

namespace {
using circuit::contracts::BundleRegistry;
using circuit::contracts::VersionBundle;
using circuit::gameplay::FlatLayers;
using circuit::protocol::nbt::Tag;
using circuit::protocol::nbt::TagType;
using circuit::test::require;
namespace anvil = circuit::server::anvil;
namespace fs = std::filesystem;

struct TemporaryDirectory {
    fs::path path;
    TemporaryDirectory() {
        auto name = (fs::temp_directory_path() / "circuit-flat-XXXXXX").string();
        require(::mkdtemp(name.data()) != nullptr, "create temporary directory");
        path = name;
    }
    ~TemporaryDirectory() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

constexpr const char* versions[]{"java-1.21.4", "java-1.21.8"};

CIRCUIT_TEST("Anvil flat layers preserve gaps, layer boundaries and independent spawn positions") {
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        const FlatLayers gap{{"minecraft:bedrock", 1}, {"minecraft:stone", 13}, {"minecraft:air", 3},
                             {"minecraft:sandstone", 2}, {"minecraft:glass", 1}};
        const FlatLayers repeated{{"minecraft:stone", 1}, {"minecraft:stone", 2}, {"minecraft:obsidian", 1}};
        for (const auto& layers : {gap, repeated, FlatLayers{{"minecraft:dirt", bundle.world.height - 2}}}) {
            TemporaryDirectory dir;
            const auto target = dir.path / "saved";
            const anvil::ExportOptions options{.seed = 41, .spawn = {5, 9, -1}, .flat_layers = layers};
            const auto saved = anvil::export_world({}, bundle, target, options);
            require(saved.has_value(), saved ? "" : saved.error());
            const auto read = anvil::import_world(target, bundle);
            require(read && read->report.flat_layers == layers && read->report.spawn == options.spawn &&
                    read->report.seed == options.seed && read->report.unsupported.empty(), "save and read every layer");
        }
    }
}

CIRCUIT_TEST("Anvil flat layers retain both legacy stone floor shapes") {
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        for (int floor : {bundle.world.min_y, -61, 0}) {
            TemporaryDirectory dir;
            const auto target = dir.path / "old";
            require(anvil::export_world({}, bundle, target, {.floor_y = floor}).has_value(), "legacy export");
            FlatLayers layers;
            if (floor > bundle.world.min_y) layers.push_back({"minecraft:air", floor - bundle.world.min_y});
            layers.push_back({"minecraft:stone", 1});
            const auto read = anvil::import_world(target, bundle);
            require(read && read->report.flat_layers == layers, "air below a single stone layer");
        }
    }
}

CIRCUIT_TEST("Anvil flat layers fail before writing an invalid custom generator") {
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        TemporaryDirectory dir;
        const auto target = dir.path / "invalid";
        for (const FlatLayers& layers : {FlatLayers{{"minecraft:water", 1}}, FlatLayers{{"minecraft:air", 1}},
                                         FlatLayers{{"minecraft:stone", 0}}, FlatLayers{{"minecraft:stone", bundle.world.height}}}) {
            const auto saved = anvil::export_world({}, bundle, target, {.flat_layers = layers});
            require(!saved && !fs::exists(target) && !fs::exists(dir.path / "invalid.partial"), "no partial export");
        }
    }
}

// Construct level metadata independently of Circuit's writer. For a missing
// or unsupported generator, keep the old import behavior for saved terrain.
struct Generator {
    std::string type{"minecraft:flat"};
    std::optional<bool> structures{false};
    bool bonus{};
    Tag settings{Tag::compound()};

    Generator() {
        auto layers = Tag::list(TagType::compound);
        for (auto [block, height] : FlatLayers{{"minecraft:bedrock", 1}, {"minecraft:dirt", 2}, {"minecraft:grass_block", 1}}) {
            auto layer = Tag::compound();
            layer.set("height", Tag::int_(height));
            layer.set("block", Tag::string(block));
            layers.push(std::move(layer));
        }
        settings.set("layers", std::move(layers));
        settings.set("biome", Tag::string("minecraft:plains"));
        settings.set("lakes", Tag::boolean(false));
    }

    Tag world_gen() const {
        auto gen = Tag::compound();
        if (structures) gen.set("generate_features", Tag::boolean(*structures));
        gen.set("bonus_chest", Tag::boolean(bonus));
        auto& dimensions = gen.set("dimensions", Tag::compound());
        auto& overworld = dimensions.set("minecraft:overworld", Tag::compound());
        overworld.set("type", Tag::string("minecraft:overworld"));
        auto& generator = overworld.set("generator", Tag::compound());
        generator.set("type", Tag::string(type));
        generator.set("settings", settings);
        return gen;
    }
};

CIRCUIT_TEST("Anvil flat layers require explicit feature and structure settings on import") {
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        TemporaryDirectory dir;
        const auto check = [&](Tag gen, const FlatLayers& layers, bool warn) {
            gen.set("seed", Tag::long_(41));
            auto root = Tag::compound();
            auto& data = root.set("Data", Tag::compound());
            data.set("DataVersion", Tag::int_(bundle.data_version));
            data.set("WorldGenSettings", std::move(gen));
            circuit::protocol::Writer w;
            circuit::protocol::nbt::write_named(w, "", root);
            const auto bytes = circuit::protocol::deflate_bytes(w.bytes());
            std::ofstream(dir.path / "level.dat", std::ios::binary)
                .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            const auto read = anvil::import_world(dir.path, bundle);
            require(read && read->report.seed == 41 && read->report.unsupported.empty() &&
                    read->report.flat_layers == layers, "generator recognition does not reject saved terrain");
            require(std::ranges::any_of(read->report.notes, [](const auto& s) { return s.contains("generator"); }) == warn,
                    "report an omitted generator");
        };
        check(Tag::compound(), {}, false);
        Generator gen;
        check(gen.world_gen(), {}, true);
        gen.settings.set("features", Tag::boolean(false));
        check(gen.world_gen(), {}, true);
        gen.settings.set("structure_overrides", Tag::list(TagType::end));
        check(gen.world_gen(), {{"minecraft:bedrock", 1}, {"minecraft:dirt", 2}, {"minecraft:grass_block", 1}}, false);
        const auto unsupported = [&](auto change) {
            auto other = gen;
            change(other);
            check(other.world_gen(), {}, true);
        };
        unsupported([](auto& g) { g.type = "minecraft:noise"; });
        unsupported([](auto& g) { g.structures.reset(); });
        unsupported([](auto& g) { g.structures = true; });
        unsupported([](auto& g) { g.bonus = true; });
        unsupported([](auto& g) { g.settings.set("extra", Tag::int_(0)); });
        unsupported([](auto& g) { g.settings.set("features", Tag::boolean(true)); });
        unsupported([](auto& g) { g.settings.set("features", Tag::int_(0)); });
        unsupported([](auto& g) { g.settings.set("lakes", Tag::boolean(true)); });
        unsupported([](auto& g) { g.settings.set("biome", Tag::string("minecraft:desert")); });
        unsupported([](auto& g) {
            g.settings.set("structure_overrides", Tag::list(TagType::string)).push(Tag::string("minecraft:villages"));
        });
        unsupported([](auto& g) {
            auto water = Tag::compound();
            water.set("block", Tag::string("minecraft:water"));
            water.set("height", Tag::int_(1));
            g.settings.set("layers", Tag::list(TagType::compound)).push(std::move(water));
        });
        for (auto height : {Tag::long_(0x100000001LL), Tag::int_(-1), Tag::int_(INT32_MAX)}) {
            auto stone = Tag::compound();
            stone.set("block", Tag::string("minecraft:stone"));
            stone.set("height", std::move(height));
            unsupported([&](auto& g) { g.settings.set("layers", Tag::list(TagType::compound)).push(stone); });
        }
    }
}
} // namespace
