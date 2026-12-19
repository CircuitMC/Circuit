// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_density.hpp"
#include "density_json.hpp"
#include "density_preset.hpp"
#include "flat_tree.hpp"
#include <algorithm>
#include <bit>
#include <circuit/protocol/codec.hpp>
#include <fstream>
#include <format>
#include <set>
#include <system_error>

namespace circuit::server::anvil {
namespace {
namespace fs = std::filesystem;
using namespace density_json;
using protocol::nbt::Tag;
using protocol::nbt::TagType;
using Files = std::map<std::string, std::string>;

void check_name(std::string_view name) {
    if (name.empty() || name.size() > 128 || name.front() == '.' ||
        name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-") != name.npos)
        unsupported("invalid worldgen directory name");
}

// Bound the original input before a standalone load. Outside data/ only
// the pack metadata affects generation. No overlay or filter is implicit.
std::string check_directory(const fs::path& root, int format) {
    const auto meta = root / "pack.mcmeta";
    if (fs::is_symlink(root) || !fs::is_directory(root) || fs::is_symlink(meta) || !fs::is_regular_file(meta) ||
        fs::is_symlink(root / "data") || !fs::is_directory(root / "data"))
        unsupported("expected a directory pack without links");
    const auto size = fs::file_size(meta);
    if (!size || size > 1024 * 1024) unsupported("pack metadata size");
    std::string text(size, '\0');
    std::ifstream input(meta, std::ios::binary);
    if (!input.read(text.data(), static_cast<std::streamsize>(size)) || input.peek() != std::char_traits<char>::eof())
        unsupported("cannot read pack metadata");
    const auto info = Json::parse(text);
    if (!info || info->kind() != Kind::object || info->members().size() != 1 || !info->find("pack"))
        unsupported("worldgen conversion needs a plain pack");
    std::size_t entries = 4096;
    std::uintmax_t left = 8 * 1024 * 1024;
    for (const auto& item : fs::recursive_directory_iterator(root / "data")) {
        if (!entries || item.is_symlink()) unsupported("too many worldgen entries or symlink");
        --entries;
        if (item.is_directory()) continue;
        if (!item.is_regular_file() || item.path().extension() != ".json") unsupported("non-JSON worldgen file");
        const auto bytes = item.file_size();
        if (!bytes || bytes > 256 * 1024 || bytes > left) unsupported("worldgen pack size");
        left -= bytes;
    }

    // Retain a simple, release-specific manifest verbatim. A pack that
    // needs a range or a richer description still uses a fresh manifest
    // for the selected release, as in earlier exports.
    const auto& pack = *info->find("pack");
    if (pack.kind() == Kind::object && pack.members().size() == 2) {
        const auto* version = pack.find("pack_format");
        const auto* description = pack.find("description");
        if (version && version->kind() == Kind::number && version->as_number() == format &&
            description && description->kind() == Kind::string) return text;
    }
    return {};
}

data::DataPacks standalone(const contracts::VersionBundle& bundle, const fs::path& root, std::string* manifest = nullptr) {
    auto description = check_directory(root, bundle.schema.data_pack_format);
    if (manifest) *manifest = std::move(description);
    auto packs = data::DataPacks::load(bundle, {{}, {root}}, {});
    if (!packs) unsupported(packs.error());
    return std::move(*packs);
}

Files snapshot(const data::DataPacks& pack, bool trees, const BiomeSource& source) {
    Files result;
    std::set<std::string> placements, features;
    const auto fetch = [&](std::string_view kind, const std::string& key) {
        const auto* files = pack.resources(kind);
        if (!files || !files->contains(key)) unsupported("missing decoration resource");
        const auto parsed = Json::parse(files->at(key));
        if (!parsed || parsed->kind() != Kind::object) unsupported("invalid decoration resource");
        return *parsed;
    };
    if (!trees) {
        for (const auto& name : source.names) {
            const auto biome = fetch("worldgen/biome", name);
            for (const auto& step : array(biome, "features", 11)) {
                if (step.kind() != Kind::array) unsupported("biome feature");
                for (const auto& id : step.items()) {
                    if (id.kind() != Kind::string) unsupported("placed feature name");
                    placements.emplace(id.as_string());
                }
            }
        }
        for (const auto& key : placements) {
            const auto placement = fetch("worldgen/placed_feature", key);
            features.emplace(text(placement, "feature"));
        }
    }
    for (std::string_view group : {"biome", "density_function", "noise", "noise_settings", "world_preset",
                                   "configured_feature", "placed_feature"}) {
        const bool feature = group == "placed_feature" || group == "configured_feature";
        if (trees && !feature && group != "biome") continue;
        const auto kind = "worldgen/" + std::string(group);
        const auto* entries = pack.resources(kind);
        if (trees && (!entries || entries->size() != 1)) unsupported("expected one tree and one placement");
        const auto& required = group == "placed_feature" ? placements : features;
        if (!trees && feature && (entries ? entries->size() : 0) != required.size())
            unsupported("incomplete decoration snapshot");
        if (!entries) continue;
        for (const auto& [name, content] : *entries) {
            if (!trees && feature && !required.contains(name)) unsupported("unused decoration reference");
            const auto colon = name.find(':');
            const auto ns = name.substr(0, colon);
            const bool valid = kind == "worldgen/biome"
                ? (trees ? name == "minecraft:plains" : std::ranges::find(source.names, name) != source.names.end())
                : density_preset_name(name) ||
                    (kind == "worldgen/noise" && (name == "minecraft:surface" || name == "minecraft:surface_secondary"));
            if (colon == name.npos || ns == "." || ns == ".." || !valid)
                unsupported("invalid worldgen resource name");
            const auto path = "data/" + ns + "/" + kind + "/" + name.substr(colon + 1) + ".json";
            if (!Json::parse(content) || !result.emplace(path, content).second) unsupported("invalid worldgen JSON");
        }
    }
    if (result.empty() || pack.packs().size() != 1 || result.size() != pack.packs().front().files)
        unsupported("worldgen conversion cannot omit pack resources");
    return result;
}

Json selected_generator(const data::DataPacks& packs, std::string_view preset) {
    const auto* entries = packs.resources("worldgen/world_preset");
    if (!entries) unsupported("world preset");
    const auto found = entries->find(std::string(preset));
    if (found == entries->end()) unsupported("missing world preset");
    const auto root = Json::parse(found->second);
    if (!root) unsupported("world preset JSON");
    const auto& world = field(field(*root, "dimensions"), "minecraft:overworld");
    return field(world, "generator");
}

Tag biome_source(const BiomeSource& def, bool explicit_scale) {
    auto src = Tag::compound();
    if (def.kind == BiomeSource::Kind::fixed) {
        src.set("type", Tag::string("minecraft:fixed"));
        src.set("biome", Tag::string(def.names.front()));
        return src;
    }
    const bool grid = def.kind == BiomeSource::Kind::checkerboard;
    src.set("type", Tag::string(grid ? "minecraft:checkerboard" : "minecraft:multi_noise"));
    if (grid && (explicit_scale || def.scale != 2)) src.set("scale", Tag::int_(def.scale));
    auto list = Tag::list(grid ? TagType::string : TagType::compound);
    for (std::size_t i = 0; i < def.slots.size(); ++i) {
        auto name = Tag::string(def.names[def.slots[i]]);
        if (grid) {
            list.push(std::move(name));
            continue;
        }
        const auto& region = def.parameters[i];
        auto parameters = Tag::compound();
        for (std::size_t axis = 0; axis < region.axes.size(); ++axis) {
            const auto [lo, hi] = region.axes[axis];
            auto value = Tag::float_(lo);
            if (hi != lo) {
                value = Tag::list(TagType::float_);
                value.push(Tag::float_(lo));
                value.push(Tag::float_(hi));
            }
            parameters.set(std::string(BiomeSource::axes[axis]), std::move(value));
        }
        parameters.set("offset", Tag::float_(region.offset));
        auto point = Tag::compound();
        point.set("biome", std::move(name));
        point.set("parameters", std::move(parameters));
        list.push(std::move(point));
    }
    src.set("biomes", std::move(list));
    return src;
}
} // namespace

std::expected<WorldgenSource, std::string> WorldgenSource::select(
    const contracts::VersionBundle& bundle, const data::PackOptions& options,
    const data::DataPacks& active, std::string_view preset,
    const gameplay::FlatLayers& trees, gameplay::ClimateTies ties) {
    try {
        const auto required = options.vanilla_jar.empty() ? 1u : 2u;
        if (options.packs.size() != 1 || active.packs().size() != required ||
            !active.builtin_experiment().empty() || (trees.empty() ? !density_preset_name(preset) : !preset.empty()))
            unsupported("select exactly one external worldgen pack");
        const auto& info = active.packs().back();
        check_name(info.name);
        std::string manifest;
        auto pack = standalone(bundle, options.packs.front(), &manifest);
        const auto& supplied = pack.packs().front();
        if (info.name != supplied.name || info.sha256 != supplied.sha256)
            unsupported("selected pack changed after startup");
        // Compile without the operator's vanilla archive. Everything
        // needed for future exploration must be in the exported pack.
        WorldgenSource result;
        result.release_ = bundle.id;
        result.min_y_ = bundle.world.min_y;
        result.name_ = info.name;
        if (!trees.empty()) {
            auto tree = read_flat_tree(pack, "minecraft:plains");
            if (!tree || !gameplay::FlatGrove::compile(bundle, trees, *tree, 0))
                unsupported("invalid flat tree or layer stack");
            const auto& json = pack.resources("worldgen/biome")->at("minecraft:plains");
            const auto biome = Json::parse(json);
            if (!biome) unsupported("flat tree biome");
            check_dry_plains(*biome);
            array(*biome, "features", 11);
            result.tree_ = std::move(*tree);
            result.layers_ = trees;
        } else {
            if (!read_density_preset(bundle, pack, preset) && !read_spatial_preset(bundle, pack, preset, 0, true))
                unsupported("worldgen preset has external dependencies or unsupported rules");
            const auto gen = selected_generator(pack, preset);
            result.settings_ = text(gen, "settings");
            auto source = BiomeSource::parse(bundle, field(gen, "biome_source"));
            if (!source) return std::unexpected(source.error());
            result.source_ = std::move(*source);
        }
        result.files_ = snapshot(pack, result.tree_.has_value(), result.source_);
        if (!result.tree_ && (result.source_.kind != BiomeSource::Kind::fixed ||
                              result.source_.names.front() != "minecraft:plains")) {
            result.preset_ = preset;
            result.ties_ = ties;
            result.climate_ = std::make_shared<const data::DataPacks>(std::move(pack));
        }
        if (manifest.empty())
            manifest = std::format(R"({{"pack":{{"pack_format":{},"description":"Circuit world generation"}}}})",
                                   bundle.schema.data_pack_format);
        result.files_.emplace("pack.mcmeta", std::move(manifest));
        return result;
    } catch (const std::invalid_argument& e) {
        return std::unexpected(e.what());
    } catch (const fs::filesystem_error& e) {
        return std::unexpected(e.what());
    }
}

Tag flat_generator(std::int32_t min_y, const ExportOptions& options, bool trees) {
    auto gen = Tag::compound();
    gen.set("seed", Tag::long_(std::bit_cast<std::int64_t>(options.seed)));
    gen.set("generate_features", Tag::boolean(false));
    gen.set("bonus_chest", Tag::boolean(false));
    auto layers = Tag::list(TagType::compound);
    const auto layer = [](std::string block, std::int32_t height) {
        auto l = Tag::compound();
        l.set("block", Tag::string(std::move(block)));
        l.set("height", Tag::int_(height));
        return l;
    };
    if (options.flat_layers.empty() && !options.void_preset) {
        const auto air_below = options.floor_y - min_y;
        if (air_below > 0) layers.push(layer("minecraft:air", air_below));
        layers.push(layer("minecraft:stone", 1));
    } else {
        for (const auto& entry : options.flat_layers) layers.push(layer(entry.block, entry.height));
    }
    auto settings = Tag::compound();
    settings.set("layers", std::move(layers));
    settings.set("biome", Tag::string(options.flat_biome));
    settings.set("features", Tag::boolean(trees || (options.void_preset && options.void_preset->start_platform)));
    settings.set("lakes", Tag::boolean(false));
    if (!options.void_preset || options.void_preset->explicit_structure_overrides)
        settings.set("structure_overrides", Tag::list(trees ? TagType::end : TagType::string));
    auto generator = Tag::compound();
    generator.set("type", Tag::string("minecraft:flat"));
    generator.set("settings", std::move(settings));
    auto overworld = Tag::compound();
    overworld.set("type", Tag::string("minecraft:overworld"));
    overworld.set("generator", std::move(generator));
    const auto noise = [](std::string type, std::string settings, std::string preset) {
        auto biome_source = Tag::compound();
        biome_source.set("type", Tag::string(preset == "minecraft:the_end" ? "minecraft:the_end" : "minecraft:multi_noise"));
        if (preset != "minecraft:the_end") biome_source.set("preset", Tag::string(preset));
        auto g = Tag::compound();
        g.set("type", Tag::string("minecraft:noise"));
        g.set("settings", Tag::string(std::move(settings)));
        g.set("biome_source", std::move(biome_source));
        auto d = Tag::compound();
        d.set("type", Tag::string(std::move(type)));
        d.set("generator", std::move(g));
        return d;
    };
    auto dimensions = Tag::compound();
    dimensions.set("minecraft:overworld", std::move(overworld));
    dimensions.set("minecraft:the_nether", noise("minecraft:the_nether", "minecraft:nether", "minecraft:nether"));
    dimensions.set("minecraft:the_end", noise("minecraft:the_end", "minecraft:end", "minecraft:the_end"));
    gen.set("dimensions", std::move(dimensions));
    return gen;
}

std::expected<gameplay::BiomeField::Handle, std::string> WorldgenSource::biomes(
    const contracts::VersionBundle& bundle, std::uint64_t seed) const {
    if (!matches(bundle)) return std::unexpected("different generator version");
    if (!climate_) return gameplay::BiomeField::Handle{};
    auto terrain = read_spatial_preset(bundle, *climate_, preset_, seed, true, ties_);
    if (!terrain || !(*terrain)->biomes()) return std::unexpected("invalid custom biome source");
    return (*terrain)->biomes();
}

Tag WorldgenSource::generator(std::uint64_t seed) const {
    return make_generator(seed, true);
}

bool WorldgenSource::matches_generator(std::uint64_t seed, const Tag& saved) const {
    const auto incoming = protocol::nbt::canonical(saved);
    if (incoming == protocol::nbt::canonical(generator(seed))) return true;
    // Earlier Circuit saves omitted the default checkerboard scale.
    // Keep matching every other tag, including list order and duplicates.
    return !tree_ && source_.kind == BiomeSource::Kind::checkerboard && source_.scale == 2 &&
           incoming == protocol::nbt::canonical(make_generator(seed, false));
}

Tag WorldgenSource::make_generator(std::uint64_t seed, bool explicit_scale) const {
    if (tree_) {
        ExportOptions options;
        options.seed = seed;
        options.flat_layers = layers_;
        return flat_generator(min_y_, options, true);
    }
    auto source = biome_source(source_, explicit_scale);
    auto generator = Tag::compound();
    generator.set("type", Tag::string("minecraft:noise"));
    generator.set("settings", Tag::string(settings_));
    generator.set("biome_source", std::move(source));
    auto world = Tag::compound();
    world.set("type", Tag::string("minecraft:overworld"));
    world.set("generator", std::move(generator));
    auto dimensions = Tag::compound();
    dimensions.set("minecraft:overworld", std::move(world));
    auto result = Tag::compound();
    result.set("seed", Tag::long_(std::bit_cast<std::int64_t>(seed)));
    result.set("bonus_chest", Tag::boolean(false));
    result.set("generate_features", Tag::boolean(false));
    result.set("dimensions", std::move(dimensions));
    return result;
}

std::expected<void, std::string> WorldgenSource::check_pack(
    const contracts::VersionBundle& bundle, const fs::path& world) const {
    try {
        if (bundle.id != release_ || fs::is_symlink(world / "datapacks"))
            unsupported("incompatible worldgen pack location or release");
        const auto disk = standalone(bundle, world / "datapacks" / name_);
        const auto contents = snapshot(disk, tree_.has_value(), source_);
        if (contents.size() + 1 != files_.size()) unsupported("different worldgen resource count");
        for (const auto& [key, value] : contents) {
            const auto saved = files_.find(key);
            if (saved == files_.end() || saved->second != value) unsupported("changed worldgen resource");
        }
        return {};
    } catch (const std::invalid_argument& e) {
        return std::unexpected(e.what());
    } catch (const fs::filesystem_error& e) {
        return std::unexpected(e.what());
    }
}

std::expected<void, std::string> WorldgenSource::write_pack(const fs::path& world) const {
    try {
        const auto root = world / "datapacks" / name_;
        if (!fs::create_directory(world / "datapacks") || !fs::create_directory(root))
            return std::unexpected("cannot reserve worldgen pack directory");
        for (const auto& [path, data] : files_) {
            const auto dest = root / path;
            fs::create_directories(dest.parent_path());
            std::ofstream out(dest, std::ios::binary);
            out.write(data.data(), static_cast<std::streamsize>(data.size()));
            out.close();
            if (!out) return std::unexpected("cannot write worldgen pack resource");
        }
        return {};
    } catch (const fs::filesystem_error& e) {
        return std::unexpected(e.what());
    }
}

} // namespace circuit::server::anvil
