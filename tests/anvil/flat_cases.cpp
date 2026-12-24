// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/protocol/framing.hpp>
#include <circuit/protocol/nbt.hpp>
#include <circuit/server/anvil.hpp>
#include <bit>
#include <cstdint>
#include <limits>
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

CIRCUIT_TEST("Anvil preserves registered flat rows without a numeric state or a replacement floor") {
    const FlatLayers rows{{"minecraft:polished_tuff", 15}, {"minecraft:waxed_exposed_copper", 1},
                          {"minecraft:green_concrete", 1}, {"minecraft:dead_fire_coral_block", 4}};
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        TemporaryDirectory dir;
        const auto target = dir.path / "registered";
        const anvil::ExportOptions options{.seed = 41, .spawn = {1, -43, -1}, .flat_layers = rows};
        const auto result = anvil::export_world({}, bundle, target, options);
        require(result.has_value(), result ? "" : result.error());
        const auto read = anvil::import_world(target, bundle);
        require(read && read->report.unsupported.empty() && read->report.spawn == options.spawn &&
                read->report.flat_layers == rows && read->report.seed == 41, "layer order and generator metadata");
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

Generator empty_flat(bool explicit_list) {
    Generator gen;
    gen.settings.set("layers", Tag::list(TagType::compound));
    gen.settings.set("biome", Tag::string("minecraft:the_void"));
    gen.settings.set("features", Tag::boolean(false));
    if (explicit_list) gen.settings.set("structure_overrides", Tag::list(TagType::string));
    return gen;
}

Tag empty_level(const Generator& gen) {
    auto data = Tag::compound();
    data.set("WorldGenSettings", gen.world_gen()).set("seed", Tag::long_(41));
    data.set("SpawnX", Tag::int_(8));
    data.set("SpawnY", Tag::int_(-64));
    data.set("SpawnZ", Tag::int_(8));
    data.set("SpawnAngle", Tag::float_(0));
    return data;
}

CIRCUIT_TEST("Anvil void presets require an explicit reader and preserve both structure list forms") {
    using circuit::contracts::BlockPos;
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        for (bool explicit_list : {false, true}) {
            TemporaryDirectory dir;
            write_level(dir.path, bundle, empty_level(empty_flat(explicit_list)));
            for (auto policy : {anvil::Unsupported::reject, anvil::Unsupported::substitute}) {
                for (bool fixed : {false, true}) for (bool empty : {false, true}) {
                    if (fixed && empty) continue;
                    const auto read = anvil::import_world(dir.path, bundle,
                        {.unsupported = policy, .read_flat_biome = fixed, .read_empty_flat = empty});
                    require(!read && read.error().contains("level.dat"), "an omitted preset would create a floor");
                }
            }
            const auto read_void = [&](const fs::path& source) {
                auto read = anvil::import_world(source, bundle, {.read_flat_biome = true, .read_empty_flat = true});
                require(read.has_value(), read ? "" : read.error());
                const auto& r = read->report;
                require(r.void_preset && r.void_preset->explicit_structure_overrides == explicit_list &&
                        r.flat_layers.empty() && r.flat_biome == "minecraft:the_void" && r.seed == 41 &&
                        r.spawn == BlockPos{8, bundle.world.min_y - 1, 8} && r.unsupported.empty() &&
                        std::ranges::none_of(r.notes, [](const auto& s) { return s.contains("generator"); }),
                        "zero layers, matching structure override, biome and feet at min_y");
                return r;
            };
            const auto source = read_void(dir.path);
            for (auto floor : {anvil::ExportOptions{}.floor_y, source.spawn.y}) {
                const auto target = dir.path / std::to_string(floor);
                const auto saved = anvil::export_world({}, bundle, target, {.seed = source.seed, .floor_y = floor,
                    .spawn = source.spawn, .flat_biome = source.flat_biome, .void_preset = source.void_preset});
                require(saved.has_value(), saved ? "" : saved.error());
                read_void(target);
            }
        }
    }
}

CIRCUIT_TEST("Anvil void presets refuse lossy generator and spawn changes under either policy") {
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        TemporaryDirectory dir;
        const auto reject = [&](Tag level) {
            write_level(dir.path, bundle, std::move(level));
            for (auto policy : {anvil::Unsupported::reject, anvil::Unsupported::substitute}) {
                const auto read = anvil::import_world(dir.path, bundle,
                    {.unsupported = policy, .read_flat_biome = true, .read_empty_flat = true});
                require(!read && read.error().contains("level.dat"), "unsupported empty flat generator or spawn");
            }
        };
        const auto invalid = [&](auto change) {
            auto gen = empty_flat(true);
            change(gen);
            reject(empty_level(gen));
        };
        invalid([](auto& g) { g.type = "minecraft:noise"; });
        invalid([](auto& g) { g.structures.reset(); });
        invalid([](auto& g) { g.structures = true; });
        invalid([](auto& g) { g.bonus = true; });
        invalid([](auto& g) { g.settings.set("extra", Tag::int_(0)); });
        invalid([](auto& g) { g.settings.set("features", Tag::boolean(true)); });
        invalid([](auto& g) { g.settings.set("lakes", Tag::int_(0)); });
        invalid([](auto& g) { g.settings.set("layers", Tag::string("")); });
        invalid([](auto& g) { g.settings.set("biome", Tag::string("minecraft:plains")); });
        invalid([](auto& g) { g.settings.set("biome", Tag::string("minecraft:desert")); });
        invalid([](auto& g) { g.settings.set("structure_overrides", Tag::compound()); });
        invalid([](auto& g) {
            g.settings.set("structure_overrides", Tag::list(TagType::string)).push(Tag::string("minecraft:villages"));
        });
        auto seed = empty_level(empty_flat(true));
        seed.set("WorldGenSettings", empty_flat(true).world_gen()).set("seed", Tag::string("41"));
        reject(std::move(seed));
        const auto bad_spawn = [&](const char* key, Tag value) {
            auto data = empty_level(empty_flat(false));
            data.set(key, std::move(value));
            reject(std::move(data));
        };
        bad_spawn("SpawnAngle", Tag::float_(90));
        bad_spawn("SpawnAngle", Tag::string("0"));
        bad_spawn("SpawnY", Tag::int_(-63));
        bad_spawn("SpawnX", Tag::int_(30000000));
        bad_spawn("SpawnZ", Tag::int_(-30000001));
    }
}

CIRCUIT_TEST("Anvil void export rejects ambiguous inputs and keeps nonempty terrain in the same biome") {
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        TemporaryDirectory dir;
        const auto reject = [&](auto change) {
            anvil::ExportOptions options{.spawn = {8, bundle.world.min_y - 1, 8}, .flat_biome = "minecraft:the_void",
                                         .void_preset = circuit::gameplay::VoidPreset{}};
            change(options);
            const auto saved = anvil::export_world({}, bundle, dir.path / "invalid", options);
            require(!saved && fs::is_empty(dir.path), "no partial void world");
        };
        reject([](auto& o) { o.void_preset.reset(); });
        reject([](auto& o) { o.flat_biome = "minecraft:plains"; });
        reject([](auto& o) { o.flat_layers = {{"minecraft:stone", 1}}; });
        reject([](auto& o) { o.spawn.y = -64; });
        reject([](auto& o) { o.spawn.y = INT32_MAX; });
        reject([](auto& o) { o.spawn.x = 30000000; });
        reject([](auto& o) { o.floor_y = -64; });
        const anvil::ExportOptions layers{.flat_layers = {{"minecraft:stone", 4}}, .flat_biome = "minecraft:the_void"};
        const auto target = dir.path / "layers";
        require(anvil::export_world({}, bundle, target, layers).has_value(), "ordinary nonempty layers");
        for (bool empty : {false, true}) {
            const auto read = anvil::import_world(target, bundle, {.read_flat_biome = true, .read_empty_flat = empty});
            require(read && read->report.flat_layers == layers.flat_layers && !read->report.void_preset &&
                    read->report.flat_biome == layers.flat_biome, "biome alone never implies an empty generator");
        }
    }
}

CIRCUIT_TEST("Anvil void columns keep edits and require the selected biome even for air") {
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        TemporaryDirectory dir;
        circuit::gameplay::WorldDump state;
        auto& level = state.level(circuit::contracts::DimensionId::overworld);
        level.chunks.push_back({.pos = {0, 0}, .level = circuit::gameplay::ChunkLevel::unloaded});
        const auto bedrock = circuit::gameplay::expand_flat_layers(bundle, FlatLayers{{"minecraft:bedrock", 1}});
        require(bedrock.has_value(), "resolve the marker block");
        level.blocks.emplace_back(circuit::contracts::BlockPos{2, -64, 3}, bedrock->front().raw());
        const auto target = dir.path / "edited";
        const auto saved = anvil::export_world(state, bundle, target, {.spawn = {8, -65, 8},
            .flat_biome = "minecraft:the_void", .void_preset = circuit::gameplay::VoidPreset{}});
        require(saved && saved->chunks == 1, "export one saved column");
        const auto read = anvil::import_world(target, bundle, {.read_flat_biome = true, .read_empty_flat = true});
        require(read && read->report.void_preset && read->report.chunks == 1 && read->report.blocks == 1 &&
                read->state.overworld().blocks == level.blocks, "preserve exactly one edited block without a floor");

        level.blocks.clear();
        const auto conflict = dir.path / "conflict";
        require(anvil::export_world(state, bundle, conflict).has_value(), "save a column of air with plains biomes");
        write_level(conflict, bundle, empty_level(empty_flat(false)));
        for (auto policy : {anvil::Unsupported::reject, anvil::Unsupported::substitute}) {
            const auto result = anvil::import_world(conflict, bundle,
                {.unsupported = policy, .read_flat_biome = true, .read_empty_flat = true});
            if (policy == anvil::Unsupported::reject)
                require(!result && result.error().contains("biome"), "the saved air column contradicts the preset");
            else require(result && result->report.chunks == 1 && result->report.losses.size() == 1 &&
                         result->report.losses[0].place == "minecraft:overworld chunk 0 0" &&
                         result->report.losses[0].kind == "biomes of a chunk", "the contradiction is named");
        }
    }
}

CIRCUIT_TEST("level.dat keeps the world border and what is left of its move") {
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, circuit::contracts::portal_rules);
        TemporaryDirectory dir;
        // The values that both official servers saved in the middle of a move.
        circuit::contracts::WorldBorder saved;
        saved.x = 12.25;
        saved.z = -6.5;
        saved.damage = 0.35f;
        saved.buffer = 2.5;
        saved.warning_blocks = 11;
        saved.warning_seconds = 22;
        saved.rest(1000.5);
        saved.move(3000, 100000);
        saved.advance(117);
        circuit::gameplay::WorldDump world;
        world.border = saved;
        anvil::export_world(world, bundle, dir.path / "moving").value();
        auto expected = saved;
        expected.rest(saved.size());
        expected.move(3000, 99883);
        const auto loaded = anvil::import_world(dir.path / "moving", bundle).value().state.border;
        require(loaded == expected && std::abs(loaded.size() - 1002.839415) < 1e-6, "resume with the remaining time");
        const auto read = [&](auto edit) {
            auto level = Tag::compound();
            edit(level);
            write_level(dir.path / "edited", bundle, std::move(level));
            return anvil::import_world(dir.path / "edited", bundle);
        };
        fs::create_directories(dir.path / "edited");
        require(read([](Tag&) {}).value().state.border == circuit::contracts::WorldBorder{}, "defaults for missing fields");
        const auto odd = read([](Tag& level) {
            level.set("BorderCenterX", Tag::double_(4e7));
            level.set("BorderSize", Tag::double_(0.1));
            level.set("BorderSizeLerpTarget", Tag::double_(0));
            level.set("BorderDamagePerBlock", Tag::double_(-1));
            level.set("BorderSafeZone", Tag::double_(-2));
        }).value().state.border;
        require(odd.x == 29999984 && odd.size() == 0.1 && !odd.moving() && odd.damage == -1 && odd.buffer == -2, "as both servers load them");
        const auto extreme = read([](Tag& level) {
            level.set("BorderSize", Tag::double_(2e9));
            level.set("BorderSizeLerpTarget", Tag::double_(-3));
            level.set("BorderSizeLerpTime", Tag::long_(INT64_MAX));
            level.set("BorderDamagePerBlock", Tag::double_(1e300));
        }).value().state.border;
        require(extreme.valid() && extreme.size() == 1e9 && extreme.to == 0 && extreme.moving(), "extreme values do not refuse a world");
        const auto negative = read([](Tag& level) { level.set("BorderSize", Tag::double_(-50)); });
        require(!negative && negative.error().contains("border"), "refuse what stops the official servers");
    }
}

CIRCUIT_TEST("Anvil spawn angle keeps every Float bit and rejects numeric narrowing") {
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        TemporaryDirectory dir;
        int index = 0;
        for (const auto angle : {0.f, -0.f, 45.f, -67.25f, 721.f, std::numeric_limits<float>::max()}) {
            const auto target = dir.path / std::to_string(++index);
            anvil::export_world({}, bundle, target, {.spawn_angle = angle}).value();
            const auto loaded = anvil::import_world(target, bundle).value();
            require(std::bit_cast<std::uint32_t>(loaded.report.spawn_angle) == std::bit_cast<std::uint32_t>(angle),
                    "preserve the stored heading without normalizing it");
        }
        const auto write_angle = [&](Tag value) {
            auto level = Tag::compound();
            level.set("SpawnAngle", std::move(value));
            write_level(dir.path, bundle, std::move(level));
        };
        write_angle(Tag::double_(-45.125));
        require(anvil::import_world(dir.path, bundle).value().report.spawn_angle == -45.125f,
                "an exactly representable double is safe to import");
        write_angle(Tag::int_(90));
        require(anvil::import_world(dir.path, bundle).value().report.spawn_angle == 90.f, "exact integral heading");
        for (auto bad : {Tag::string("90"), Tag::int_(16777217), Tag::long_(INT64_MAX), Tag::long_(INT64_MIN + 1),
                         Tag::double_(0.1), Tag::double_(1e100), Tag::float_(std::numeric_limits<float>::infinity()),
                         Tag::float_(std::numeric_limits<float>::quiet_NaN())}) {
            write_angle(std::move(bad));
            for (auto policy : {anvil::Unsupported::reject, anvil::Unsupported::substitute}) {
                const auto loaded = anvil::import_world(dir.path, bundle, {.unsupported = policy});
                require(!loaded && loaded.error().contains("SpawnAngle"), "a corrupt heading cannot be replaced with zero");
            }
        }
        const auto target = dir.path / "invalid";
        const auto written = anvil::export_world({}, bundle, target, {.spawn_angle = std::numeric_limits<float>::infinity()});
        require(!written && written.error().contains("SpawnAngle") && !fs::exists(target), "reject before publication");
    }
}


CIRCUIT_TEST("Anvil reports and writes the hardcore flag of level.dat") {
    for (auto id : versions) {
        const auto& b = **BundleRegistry::select_for_replay(id, circuit::contracts::portal_rules);
        TemporaryDirectory input, out;
        write_level(input.path, b, Tag::compound());
        const auto plain = anvil::import_world(input.path, b);
        require(plain && !plain->state.host_rules.hardcore, "an absent flag is false");
        for (const bool flag : {false, true}) {
            const auto path = out.path / (flag ? "hard" : "plain");
            auto world = plain->state;
            world.host_rules.hardcore = flag;
            const auto saved = anvil::export_world(world, b, path);
            require(saved.has_value(), saved ? "export" : saved.error());
            const auto again = anvil::import_world(path, b);
            require(again && again->state.host_rules.hardcore == flag, "the flag returns");
        }
    }
}

CIRCUIT_TEST("Anvil default game mode preserves all four v15 values and rejects malformed data") {
    for (auto id : versions) {
        const auto& b = **BundleRegistry::select_for_replay(id, circuit::contracts::portal_rules);
        const auto& legacy = **BundleRegistry::select_for_replay(id, circuit::contracts::player_rules);
        TemporaryDirectory input, out;
        write_level(input.path, b, Tag::compound());
        auto read = anvil::import_world(input.path, b);
        require(read && !read->state.default_game_mode, "missing GameType uses the server fallback");
        for (int mode = 0; mode < 4; ++mode) {
            auto data = Tag::compound();
            data.set("GameType", Tag::int_(mode));
            write_level(input.path, b, std::move(data));
            read = anvil::import_world(input.path, b);
            require(read && read->state.default_game_mode == mode, "active default");
            const auto path = out.path / std::to_string(mode);
            auto saved = anvil::export_world(read->state, b, path);
            require(saved.has_value(), saved ? "export" : saved.error());
            const auto again = anvil::import_world(path, b);
            require(again && again->state.default_game_mode == mode, "export retains mode");
            const auto old = anvil::import_world(input.path, legacy);
            require(old && !old->state.default_game_mode, "legacy layout is unchanged");
            require(!anvil::export_world(read->state, legacy, out.path / "legacy") &&
                    !fs::exists(out.path / "legacy"), "no implicit loss on downgrade");
        }
        read->state.default_game_mode = 4;
        require(!anvil::export_world(read->state, b, out.path / "bad") && !fs::exists(out.path / "bad"),
                "no partial output from an invalid state");
        for (const auto& bad : {Tag::int_(-1), Tag::int_(4), Tag::byte(2), Tag::string("1")}) {
            auto data = Tag::compound();
            data.set("GameType", bad);
            write_level(input.path, b, std::move(data));
            const auto result = anvil::import_world(input.path, b);
            require(!result && result.error().contains("level.dat: default game mode"), "reject invalid or mistyped values");
        }
    }
}


CIRCUIT_TEST("Anvil preserves End fight identity and the remaining gateways across a seed change") {
    for (auto id : versions) {
        const auto& b = **BundleRegistry::select_for_replay(id, circuit::contracts::portal_rules);
        const auto& old = **BundleRegistry::select_for_replay(id, circuit::contracts::player_rules);
        TemporaryDirectory input, out;
        auto saved = Tag::compound();
        saved.set("NeedsStateScanning", Tag::boolean(false));
        saved.set("DragonKilled", Tag::boolean(true));
        saved.set("PreviouslyKilled", Tag::boolean(true));
        saved.set("Dragon", Tag::int_array({-1, 0, 1, -2}));
        saved.set("Gateways", Tag::int_array({17, 8, 2}));
        saved.set("ExitPortalLocation", Tag::int_array({-3, 62, 5}));
        const auto read = [&](const Tag& fight) {
            auto root = Tag::compound();
            root.set("DragonFight", fight);
            write_level(input.path, b, std::move(root));
            return anvil::import_world(input.path, b);
        };
        const auto first = read(saved);
        require(first && first->state.end_fight && first->state.end_fight->dragon ==
                circuit::entity::Uuid{0xffffffff00000000ULL, 0x1fffffffeULL} &&
                first->state.end_fight->gateways == std::vector<std::uint8_t>{17,8,2}, "signed UUID words");
        auto result = anvil::export_world(first->state, b, out.path / "complete", {.seed = 9});
        require(result.has_value(), result ? "export" : result.error());
        auto again = anvil::import_world(out.path / "complete", b);
        require(again && again->state.end_fight == first->state.end_fight, "gateway order and portal retained");
        require(!anvil::export_world(first->state, old, out.path / "legacy"), "no implicit downgrade");
        saved.set("IsRespawning", Tag::boolean(true));
        auto mid = read(saved);
        require(mid && mid->state.end_fight && mid->state.end_fight->find_crystals, "reacquire offerings");
        for (auto bad : {Tag::int_array({0,0}), Tag::int_array({20}), Tag::int_array({-1}), Tag::int_(8)}) {
            auto invalid = saved;
            invalid.set("Gateways", std::move(bad));
            require(!read(invalid), "invalid ordered gateway pool");
        }
    }
}
} // namespace

CIRCUIT_TEST("Anvil zero-layer platform data requires a feature-aware reader even in substitute mode") {
    for (auto id : versions) for (const bool list : {false, true}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        auto generator = empty_flat(list);
        generator.settings.set("features", Tag::boolean(true));
        auto data = empty_level(generator);
        data.set("SpawnY", Tag::int_(-60));
        TemporaryDirectory dir;
        write_level(dir.path, bundle, std::move(data));
        for (const auto policy : {anvil::Unsupported::reject, anvil::Unsupported::substitute}) {
            for (const bool read_empty : {false, true}) for (const bool feature : {false, true}) {
                const auto read = anvil::import_world(dir.path, bundle,
                    {.unsupported = policy, .read_flat_biome = true, .read_empty_flat = read_empty, .read_void_platform = feature});
                if (read_empty && feature) {
                    require(read && read->report.void_preset == circuit::gameplay::VoidPreset{list, true} &&
                            read->report.spawn == circuit::contracts::BlockPos{8, -61, 8},
                            "preserve the start platform and the list form");
                } else require(!read && read.error().contains("level.dat"), "no silent feature downgrade");
            }
        }
        const auto refuse = [&](Tag level) {
            TemporaryDirectory bad;
            write_level(bad.path, bundle, std::move(level));
            const auto read = anvil::import_world(bad.path, bundle,
                {.read_flat_biome = true, .read_empty_flat = true, .read_void_platform = true});
            require(!read && read.error().contains("level.dat"), "invalid spawn or non-boolean feature flag");
        };
        refuse(empty_level(generator));
        for (const auto& flag : {Tag::int_(1), Tag::byte(2)}) {
            generator.settings.set("features", flag);
            auto invalid = empty_level(generator);
            invalid.set("SpawnY", Tag::int_(-60));
            refuse(invalid);
        }
    }
}
