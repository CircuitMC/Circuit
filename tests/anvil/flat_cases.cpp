// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/protocol/framing.hpp>
#include <circuit/protocol/nbt.hpp>
#include <circuit/server/anvil.hpp>
#include <cstdint>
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

void write_level(const fs::path& path, const VersionBundle& bundle, Tag data) {
    data.set("DataVersion", Tag::int_(bundle.data_version));
    auto root = Tag::compound();
    root.set("Data", std::move(data));
    circuit::protocol::Writer w;
    circuit::protocol::nbt::write_named(w, "", root);
    const auto bytes = circuit::protocol::deflate_bytes(w.bytes());
    std::ofstream(path / "level.dat", std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

CIRCUIT_TEST("Anvil level accepts missing and integral spawn coordinates without narrowing") {
    using circuit::contracts::BlockPos;
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        TemporaryDirectory dir;
        const auto check = [&](Tag data, BlockPos expected) {
            write_level(dir.path, bundle, std::move(data));
            const auto read = anvil::import_world(dir.path, bundle);
            require(read && read->report.spawn == expected, "subtract one from the feet coordinate only");
        };
        auto data = Tag::compound();
        check(data, {0, 0, 0});
        data.set("SpawnX", Tag::byte(-9));
        data.set("SpawnZ", Tag::short_(32000));
        check(data, {-9, 0, 32000});
        data.set("SpawnY", Tag::long_(-60));
        check(data, {-9, -61, 32000});

        for (auto ground : {INT32_MIN, INT32_MAX - 1}) {
            const BlockPos spawn{INT32_MIN, ground, INT32_MAX};
            const auto target = dir.path / std::to_string(ground);
            require(anvil::export_world({}, bundle, target, {.spawn = spawn}).has_value(), "write extreme ground");
            const auto read = anvil::import_world(target, bundle);
            require(read && read->report.spawn == spawn, "round trip signed coordinate limits");
        }
    }
}

CIRCUIT_TEST("Anvil level rejects malformed and out-of-range spawn coordinates") {
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        TemporaryDirectory dir;
        const auto reject = [&](const char* key, Tag value) {
            auto data = Tag::compound();
            data.set(key, std::move(value));
            write_level(dir.path, bundle, std::move(data));
            for (auto policy : {anvil::Unsupported::reject, anvil::Unsupported::substitute}) {
                const auto read = anvil::import_world(dir.path, bundle, {.unsupported = policy});
                require(!read && read.error().contains(key), "invalid coordinate identified in both import modes");
            }
        };
        for (auto key : {"SpawnX", "SpawnY", "SpawnZ"}) {
            reject(key, Tag::long_(4294967296LL));
            reject(key, Tag::long_(2147483648LL));
            reject(key, Tag::long_(-2147483649LL));
            reject(key, Tag::long_(INT64_MIN));
            reject(key, Tag::double_(1.0));
            reject(key, Tag::string("0"));
        }
        reject("SpawnY", Tag::int_(INT32_MIN));
    }
}

CIRCUIT_TEST("Anvil level refuses an unrepresentable spawn before export") {
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        TemporaryDirectory dir;
        for (const auto& layers : {FlatLayers{}, FlatLayers{{"minecraft:stone", 1}}}) {
            const auto saved = anvil::export_world({}, bundle, dir.path / "bad",
                                                    {.spawn = {1, INT32_MAX, -2}, .flat_layers = layers});
            require(!saved && saved.error().contains("SpawnY") && fs::is_empty(dir.path), "no partial world");
        }
    }
}

CIRCUIT_TEST("Anvil level bounds the legacy floor only when it is used") {
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        TemporaryDirectory dir;
        const auto bottom = bundle.world.min_y;
        const auto top = bottom + bundle.world.height - 1;
        for (auto floor : {INT32_MAX, INT32_MIN, bottom - 1, top + 1}) {
            const auto saved = anvil::export_world({}, bundle, dir.path / "bad", {.floor_y = floor});
            require(!saved && saved.error().contains("floor") && fs::is_empty(dir.path), "reject before creating a partial world");
        }
        for (auto floor : {bottom, top - 1, top})
            require(anvil::export_world({}, bundle, dir.path / std::to_string(floor), {.floor_y = floor}).has_value(),
                    "the entire old floor range remains writable");
        const FlatLayers layers{{"minecraft:stone", 1}};
        const auto target = dir.path / "layers";
        require(anvil::export_world({}, bundle, target, {.floor_y = INT32_MAX, .flat_layers = layers}).has_value(),
                "explicit layers ignore floor height");
        const auto read = anvil::import_world(target, bundle);
        require(read && read->report.flat_layers == layers, "no legacy floor in explicit layers");
    }
}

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
            auto data = Tag::compound();
            data.set("WorldGenSettings", std::move(gen));
            write_level(dir.path, bundle, std::move(data));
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

CIRCUIT_TEST("Anvil fixed biome import requires an explicit reader and supported flat layers") {
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        TemporaryDirectory dir;
        Generator gen;
        gen.settings.set("features", Tag::boolean(false));
        gen.settings.set("structure_overrides", Tag::list(TagType::end));
        gen.settings.set("biome", Tag::string("minecraft:desert"));
        const auto write = [&](const Generator& source) {
            auto data = Tag::compound();
            data.set("WorldGenSettings", source.world_gen());
            write_level(dir.path, bundle, std::move(data));
        };
        write(gen);
        const auto legacy = anvil::import_world(dir.path, bundle);
        require(legacy && legacy->report.flat_layers.empty() && legacy->report.flat_biome == "minecraft:plains" &&
                std::ranges::any_of(legacy->report.notes, [](const auto& s) { return s.contains("generator"); }),
                "legacy readers warn and omit the whole non-plains generator");
        const auto read = anvil::import_world(dir.path, bundle, {.read_flat_biome = true});
        const FlatLayers layers{{"minecraft:bedrock", 1}, {"minecraft:dirt", 2}, {"minecraft:grass_block", 1}};
        require(read && read->report.flat_layers == layers && read->report.flat_biome == "minecraft:desert",
                "read the complete flat generator even without saved columns");

        const auto reject = [&](std::string key, Tag value) {
            auto invalid = gen;
            invalid.settings.set(std::move(key), std::move(value));
            write(invalid);
            for (auto policy : {anvil::Unsupported::reject, anvil::Unsupported::substitute}) {
                const auto result = anvil::import_world(dir.path, bundle, {.unsupported = policy, .read_flat_biome = true});
                require(!result && result.error().contains("level.dat"), "refuse to lose a fixed biome");
            }
        };
        const auto invalid_export = [&](anvil::ExportOptions options) {
            const auto target = dir.path / "invalid";
            const auto saved = anvil::export_world({}, bundle, target, options);
            require(!saved && !fs::exists(target) && !fs::exists(dir.path / "invalid.partial"), "no partial biome export");
        };
        for (auto name : {"", "desert", "other:desert", "minecraft:Desert", "minecraft:missing"}) {
            reject("biome", Tag::string(name));
            invalid_export({.flat_layers = layers, .flat_biome = name});
        }
        reject("biome", Tag::int_(0));
        reject("features", Tag::boolean(true));
        reject("lakes", Tag::boolean(true));
        reject("layers", Tag::list(TagType::compound));
        reject("structure_overrides", Tag::string("minecraft:villages"));
        invalid_export({.flat_biome = "minecraft:desert"});
        invalid_export({.flat_layers = {{"minecraft:stone", 383}}, .flat_biome = "minecraft:desert"});
    }
}
} // namespace
