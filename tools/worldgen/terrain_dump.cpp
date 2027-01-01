// SPDX-License-Identifier: AGPL-3.0-only
// Compiles a world preset from the operator's official jar and writes the
// generated columns of an area, without a simulation. tools/worldgen/compare.py
// reads the result next to region files of an official server.
#include "../../src/server/density_preset.hpp"
#include "../../src/server/feature_program.hpp"
#include "../../src/server/generation_guard.hpp"
#include "../../src/server/server_data.hpp"
#include "../../src/server/structure_program.hpp"
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

using namespace circuit;

namespace {
std::string state_text(gameplay::BlockState state) {
    const auto raw = gameplay::physics::registry_state_of(state);
    if (!raw) throw std::runtime_error("generated state is outside the registry");
    auto text = std::string(gameplay::registry::game_name(*gameplay::registry::block_of(*raw)));
    auto properties = gameplay::registry::properties(*raw);
    std::ranges::sort(properties);
    for (std::size_t i = 0; i < properties.size(); ++i)
        text += (i ? "," : "[") + properties[i].first + "=" + properties[i].second;
    if (!properties.empty()) text += "]";
    return text;
}

template<class T> void put(std::ofstream& out, const std::vector<T>& values) {
    out.write(reinterpret_cast<const char*>(values.data()), static_cast<std::streamsize>(values.size() * sizeof(T)));
}

// Compile every placed feature and structure of the stack on its own, and
// name each one that is refused. A preset reports only its first refusal.
int survey(const contracts::VersionBundle& bundle, const data::DataPacks& packs) {
    unsigned refused{};
    const auto report = [&](std::string_view kind, const std::string& name, const char* reason) {
        ++refused;
        std::cout << kind << ' ' << name << ": " << reason << '\n';
    };
    using contracts::DimensionId;
    for (const auto level : contracts::level_order) {
        auto projected = bundle;
        projected.world = bundle.shape(level);
        const std::vector<std::string> stone{"minecraft:stone"};
        const auto cells = static_cast<std::size_t>(projected.world.height) * 256;
        const auto ground = gameplay::Terrain::create(projected, 1, stone,
            [cells](contracts::ChunkPos) { return gameplay::Terrain::Cells(cells, 1); }).value();
        if (const auto* features = packs.resources("worldgen/placed_feature"); features && level == DimensionId::overworld)
            for (const auto& [name, body] : *features) try {
                auto plan = server::features::prepare_features(projected, ground, {}, 1);
                const server::features::Compiler compiler{projected, packs, plan};
                (void)compiler.placed(compiler.resource("worldgen/placed_feature", name), server::features::Mask{}.set());
            } catch (const std::exception& error) { report("feature", name, error.what()); }
        const auto* biomes = packs.resources("worldgen/biome");
        const auto* sets = packs.resources("worldgen/structure_set");
        if (!biomes || !sets) continue;
        std::vector<std::string> names;
        for (const auto& [name, body] : *biomes) {
            const auto* tag = packs.tag("worldgen/biome", level == DimensionId::overworld ? "minecraft:is_overworld" :
                level == DimensionId::the_nether ? "minecraft:is_nether" : "minecraft:is_end");
            if (tag && std::ranges::contains(*tag, name)) names.push_back(name);
        }
        if (names.empty()) continue;
        for (const auto& [name, body] : *sets) {
            // Without an override the registry reads all sets at once.
            const auto registry = server::compile_structure_registry(packs, 1, level, names,
                [&](int, int, int) { return std::string_view(names.front()); }, {}, {});
            if (!registry) { report("sets", name, registry.error().c_str()); break; }
            const auto& sets_of = registry->layout->sets();
            const auto found = std::ranges::find(sets_of, name, &gameplay::StructureSet::name);
            if (found == sets_of.end() || !found->active) continue;
            for (const auto& member : found->members) try {
                std::vector<std::string> allowed;
                for (const auto& biome : names) if (member.allows(biome)) allowed.push_back(biome);
                if (allowed.empty()) continue;
                auto alone = *found;
                alone.members = {member};
                alone.exclude.clear();
                alone.exclusion_radius = 0;
                auto single = *registry;
                single.layout = gameplay::StructureLayout::compile(1, level, {alone},
                    [&](int, int, int) { return std::string_view(allowed.front()); }, {}).value();
                (void)server::jigsaw::resolve(projected, packs, single, allowed, std::nullopt, projected.world);
            } catch (const std::exception& error) { report("structure", member.name, error.what()); }
        }
    }
    std::cout << refused << " refused\n";
    return refused ? 1 : 0;
}

int run(std::map<std::string, std::string> args, const std::vector<std::filesystem::path>& extra) {
    const auto version = args["version"];
    const auto selected = contracts::BundleRegistry::select_for_replay("java-" + version, contracts::portal_rules);
    if (!selected) throw std::invalid_argument("unknown version " + version);
    const auto& bundle = **selected;
    data::PackOptions options{args["jar"], extra, args["reports"]};
    const auto start = std::chrono::steady_clock::now();
    const auto elapsed = [&] {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    };
    const auto loaded = server::load_server_data(bundle, options);
    if (!loaded) throw std::runtime_error("data packs: " + loaded.error());
    std::cerr << "data loaded after " << elapsed() << " s\n";
    if (args.contains("survey")) return survey(bundle, *loaded->packs);
    if (!args.contains("seed")) throw std::invalid_argument("missing --seed");
    const auto seed = static_cast<std::uint64_t>(std::stoll(args["seed"]));
    const auto preset = args.contains("preset") ? args["preset"] : std::string("minecraft:normal");
    const auto terrain = server::read_spatial_preset(bundle, *loaded->packs, preset, seed, true,
        gameplay::ClimateTies::column, args["structures"] != "false",
        args.contains("revision") ? static_cast<server::GeneratorRevision>(std::stoi(args["revision"])) : server::GeneratorRevision::latest);
    if (!terrain) throw std::runtime_error("refused: " + terrain.error());
    std::cerr << "preset compiled after " << elapsed() << " s\n";
    if (!args.contains("area")) return 0;
    const auto level = contracts::dimension_by_name("minecraft:" + (args.contains("dimension") ? args["dimension"] : "overworld"));
    if (!level) throw std::invalid_argument("unknown dimension");
    const auto* field = (*terrain)->select(*level);
    if (!field) throw std::runtime_error("the preset has no such dimension");
    int x0{}, z0{}, x1{}, z1{};
    if (std::sscanf(args["area"].c_str(), "%d,%d,%d,%d", &x0, &z0, &x1, &z1) != 4) throw std::invalid_argument("area");
    std::ofstream out(args["out"], std::ios::binary);
    const auto shape = field->shape();
    const auto palette = field->palette();
    // A text header, then for each column its position, block indices (y, z, x)
    // and biome indices (y, z, x by quarters), all in host byte order.
    out << "circuit-terrain 1\n" << shape.min_y << ' ' << shape.height << '\n' << palette.size() << '\n';
    for (const auto state : palette) out << state_text(state) << '\n';
    const auto& biomes = field->biomes();
    if (!biomes) throw std::runtime_error("the dimension has no biome field");
    out << biomes->palette().size() << '\n';
    for (const auto& name : biomes->palette()) out << name << '\n';
    out << "data\n";
    unsigned count{};
    for (int z = z0; z <= z1; ++z) for (int x = x0; x <= x1; ++x) {
        const std::vector<std::int32_t> at{x, z};
        put(out, at);
        gameplay::Terrain::FluidUpdates pending;
        const auto blocks = field->column({x, z}, &pending);
        put(out, blocks);
        if (args.contains("digest")) {
            // The sum that the cases of earlier generator revisions expect.
            std::uint64_t digest = 14695981039346656037u;
            for (const auto cell : blocks)
                digest = (digest ^ static_cast<std::uint32_t>(gameplay::physics::registry_state_of(palette[cell]).value())) * 1099511628211u;
            std::cout << version << ' ' << args["dimension"] << ' ' << x << ' ' << z << ' ' << digest << '\n';
        }
        const auto cells = biomes->column({x, z});
        put(out, std::vector<std::uint16_t>(cells.begin(), cells.end()));
        if (++count % 64 == 0) std::cerr << count << " columns after " << elapsed() << " s\n";
    }
    if (!out.flush()) throw std::runtime_error("cannot write the dump");
    std::cerr << count << " columns after " << elapsed() << " s\n";
    // Without a part that failed the comparison would blame its rules.
    if (const auto lost = server::parts_left_out()) throw std::runtime_error(std::to_string(lost) + " parts of the world were left out");
    return 0;
}
} // namespace

int main(int argc, char** argv) {
    try {
        std::map<std::string, std::string> args;
        std::vector<std::filesystem::path> packs;
        for (int i = 1; i < argc; ++i) {
            const std::string_view text(argv[i]);
            const auto split = text.find('=');
            if (!text.starts_with("--") || split == text.npos) throw std::invalid_argument("expected --name=value");
            const std::string name(text.substr(2, split - 2)), value(text.substr(split + 1));
            if (name == "pack") packs.emplace_back(value);
            else args[name] = value;
        }
        for (const auto* name : {"version", "jar", "reports"})
            if (!args.contains(name)) throw std::invalid_argument(std::string("missing --") + name);
        return run(std::move(args), packs);
    } catch (const std::exception& error) {
        std::cerr << "terrain-dump: " << error.what() << '\n';
        return 1;
    }
}
