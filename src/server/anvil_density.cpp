// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_density.hpp"
#include "../data/structure_archive.hpp"
#include "density_json.hpp"
#include "density_preset.hpp"
#include "flat_tree.hpp"
#include <circuit/gameplay/block_registry.hpp>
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
std::string check_directory(const fs::path& root, int format, std::size_t* resources = nullptr) {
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
        const bool binary = resources && item.path().extension() == ".nbt";
        if (!item.is_regular_file() || (!binary && item.path().extension() != ".json"))
            unsupported("unexpected worldgen file");
        const auto bytes = item.file_size();
        if (!bytes || bytes > (binary ? 2u << 20 : 256u << 10) || bytes > left) unsupported("worldgen pack size");
        if (resources) ++*resources;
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
    std::size_t count{};
    auto description = check_directory(root, bundle.schema.data_pack_format, &count);
    if (manifest) *manifest = std::move(description);
    const auto lookup = [&](std::string_view kind, std::string_view entry) -> std::optional<bool> {
        if (kind != "block") return {};
        return entry.empty() || gameplay::registry::find_block(bundle.schema.content_release,entry).has_value();
    };
    auto packs = data::DataPacks::load(bundle, {{}, {root}}, lookup);
    if (!packs) unsupported(packs.error());
    if (packs->packs().size() != 1 || packs->packs().front().files != count)
        unsupported("unrecognized worldgen source path");
    return std::move(*packs);
}

Files snapshot(const contracts::VersionBundle& bundle, const fs::path& root,
               const data::DataPacks& pack, bool trees, const auto& profiles) {
    Files result;
    const auto* sets = pack.resources("worldgen/structure_set");
    const bool structures = !trees && sets && !sets->empty();
    if (structures) {
        if (pack.packs().size() != 1) unsupported("structure generation requires one worldgen directory");
        auto subset = data::structure_sources(bundle, root, pack.packs().front(), true);
        if (!subset) unsupported(subset.error());
        result = std::move(*subset);
    }
    std::set<std::string> names;
    for (const auto& profile : profiles)
        names.insert(profile.source.names.begin(), profile.source.names.end());
    std::set<std::string> placements, features, carvers, processors, shapes;
    const auto fetch = [&](std::string_view kind, const std::string& key) {
        const auto* files = pack.resources(kind);
        if (!files || !files->contains(key)) unsupported("missing decoration resource");
        const auto parsed = Json::parse(files->at(key));
        if (!parsed || parsed->kind() != Kind::object) unsupported("invalid decoration resource");
        return *parsed;
    };
    if (!trees) {
        for (const auto& name : names) {
            const auto biome = fetch("worldgen/biome", name);
            const auto& list = field(biome, "carvers");
            const auto collect = [&](const Json& name) {
                if (name.kind() != Kind::string || !density_preset_name(name.as_string()))
                    unsupported("configured carver name");
                carvers.emplace(name.as_string());
            };
            if (list.kind() == Kind::array) {
                for (const auto& entry : list.items()) collect(entry);
            } else collect(list);
            const auto& steps = field(biome, "features");
            if (steps.kind() != Kind::array || steps.items().size() > 11) unsupported("biome feature steps");
            for (const auto& step : steps.items()) {
                if (step.kind() != Kind::array) unsupported("biome feature");
                for (const auto& id : step.items()) {
                    if (id.kind() != Kind::string) unsupported("placed feature name");
                    placements.emplace(id.as_string());
                }
            }
        }
        // A feature used by a jigsaw connector need not appear in a biome's
        // decoration list. Walk only typed feature elements. Ordinary
        // template locations refer to binary structures, not decorations.
        if (structures) {
            if (const auto* pools = pack.resources("worldgen/template_pool")) {
                for (const auto& [key, raw] : *pools) {
                    const auto pool = Json::parse(raw);
                    if (!pool) unsupported("invalid template pool " + key);
                    const auto& entries = field(*pool, "elements");
                    if (entries.kind() != Kind::array) unsupported("invalid template pool elements");
                    for (const auto& option : entries.items()) {
                        const auto& element = field(option, "element");
                        const auto type = text(element, "element_type");
                        if (type != "minecraft:feature_pool_element" && type != "feature_pool_element") continue;
                        const auto name = text(element, "feature");
                        if (!density_preset_name(name)) unsupported("expected an external pool feature");
                        placements.emplace(name);
                    }
                }
            }
        }
        // The profile owns the transitive closure, including references
        // inside inline selectors, patches and vegetation features.
        std::set<std::string> visited;
        unsigned remaining = 16384;
        const auto collect = [&](auto&& self, const Json& node, bool placed, int depth) -> void {
            if (depth > 40 || !remaining--) unsupported("decoration reference depth");
            if (node.kind() == Kind::string) {
                const auto& key = node.as_string();
                if (placed) {
                    placements.insert(key);
                    if (!visited.insert(key).second) return;
                } else if (!features.insert(key).second) return;
                self(self, fetch(placed ? "worldgen/placed_feature" : "worldgen/configured_feature", key),
                     placed, depth + 1);
                return;
            }
            if (placed) {
                self(self, field(node, "feature"), false, depth + 1);
                return;
            }
            const auto& config = field(node, "config");
            if (text(node, "type") == "minecraft:fossil") {
                // Only the selected external pack can supply binary data.
                // A template from another provider is never embedded here.
                for (auto key : {"fossil_structures", "overlay_structures"}) {
                    const auto& entries = field(config, key);
                    if (entries.kind() != Kind::array || entries.items().empty() || entries.items().size() > 64)
                        unsupported("invalid fossil template list");
                    for (const auto& item : entries.items()) {
                        if (item.kind() != Kind::string || !density_preset_name(item.as_string()))
                            unsupported("expected an external fossil template name");
                        shapes.emplace(item.as_string());
                    }
                }
                for (auto key : {"fossil_processors", "overlay_processors"}) {
                    const auto& list = field(config, key);
                    if (list.kind() == Kind::object) continue;
                    if (list.kind() != Kind::string || !density_preset_name(list.as_string()))
                        unsupported("expected an external fossil processor list");
                    processors.emplace(list.as_string());
                }
            }
            for (auto key : {"feature", "feature_true", "feature_false", "default", "vegetation_feature"})
                if (auto entry = config.find(key)) self(self, *entry, true, depth + 1);
            if (auto items = config.find("features")) {
                if (items->kind() != Kind::array) unsupported("selector choices");
                for (const auto& item : items->items())
                    self(self, item.find("chance") ? field(item, "feature") : item, true, depth + 1);
            }
        };
        const auto initial = placements;
        for (const auto& key : initial)
            if (visited.insert(key).second) collect(collect, fetch("worldgen/placed_feature", key), true, 0);
    }
    for (std::string_view group : {"biome", "density_function", "noise", "noise_settings", "world_preset",
                                   "configured_feature", "placed_feature", "configured_carver", "processor_list"}) {
        if (structures && group == "processor_list") {
            const auto* entries = pack.resources("worldgen/processor_list");
            for (const auto& name : processors)
                if (!entries || !entries->contains(name)) unsupported("missing fossil processor list");
            continue;
        }
        const bool feature = group == "placed_feature" || group == "configured_feature";
        const bool decoration = feature || group == "configured_carver" || group == "processor_list";
        if (trees && !feature && group != "biome") continue;
        const auto kind = "worldgen/" + std::string(group);
        const auto* entries = pack.resources(kind);
        if (trees && (!entries || entries->size() != 1)) unsupported("expected one tree and one placement");
        const auto& required = group == "placed_feature" ? placements : group == "configured_carver" ? carvers :
                               group == "processor_list" ? processors : features;
        if (!trees && decoration && (entries ? entries->size() : 0) != required.size())
            unsupported("incomplete decoration snapshot");
        if (!entries) continue;
        for (const auto& [name, content] : *entries) {
            if (!trees && decoration && !required.contains(name)) unsupported("unused decoration reference");
            const auto colon = name.find(':');
            const auto ns = name.substr(0, colon);
            const bool valid = kind == "worldgen/biome"
                ? (trees ? name == "minecraft:plains" : names.contains(name))
                : density_preset_name(name) ||
                    (kind == "worldgen/noise" && (name == "minecraft:surface" || name == "minecraft:surface_secondary"));
            if (colon == name.npos || ns == "." || ns == ".." || !valid)
                unsupported("invalid worldgen resource name");
            const auto path = "data/" + ns + "/" + kind + "/" + name.substr(colon + 1) + ".json";
            if (!Json::parse(content) || !result.emplace(path, content).second) unsupported("invalid worldgen JSON");
        }
    }
    const auto* templates = pack.resources("structure");
    if (!structures && (templates ? templates->size() : 0) != shapes.size())
        unsupported("incomplete fossil template collection");
    for (const auto& name : shapes) {
        if (!templates || !templates->contains(name)) unsupported("missing external fossil template");
        const auto colon = name.find(':');
        const auto ns = name.substr(0, colon);
        if (ns == "." || ns == "..") unsupported("invalid fossil template namespace");
        const auto path = "data/" + ns + "/structure/" + name.substr(colon + 1) + ".nbt";
        if (structures) {
            const auto shape = result.find(path);
            if (shape == result.end() || shape->second != templates->at(name))
                unsupported("unverified shared structure template");
        } else if (!result.emplace(path, templates->at(name)).second) unsupported("duplicate fossil template");
    }
    if (result.empty() || pack.packs().size() != 1 || result.size() != pack.packs().front().files)
        unsupported("worldgen conversion cannot omit pack resources");
    return result;
}

Json selected_dimensions(const data::DataPacks& packs, std::string_view preset) {
    const auto* entries = packs.resources("worldgen/world_preset");
    if (!entries) unsupported("world preset");
    const auto found = entries->find(std::string(preset));
    if (found == entries->end()) unsupported("missing world preset");
    const auto root = Json::parse(found->second);
    if (!root) unsupported("world preset JSON");
    return field(*root, "dimensions");
}

Tag biome_source(const BiomeSource& def, bool explicit_scale) {
    auto src = Tag::compound();
    if (def.kind == BiomeSource::Kind::end) {
        src.set("type", Tag::string("minecraft:the_end"));
        return src;
    }
    if (def.kind == BiomeSource::Kind::fixed) {
        src.set("type", Tag::string("minecraft:fixed"));
        src.set("biome", Tag::string(def.names.front()));
        return src;
    }
    const bool grid = def.kind == BiomeSource::Kind::checkerboard;
    src.set("type", Tag::string(grid ? "minecraft:checkerboard" : "minecraft:multi_noise"));
    if (!def.preset.empty()) {
        src.set("preset", Tag::string(def.preset));
        return src;
    }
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

std::expected<WorldgenSource, std::string> WorldgenSource::select_structures(
    const contracts::VersionBundle& bundle, const data::PackOptions& options, const data::DataPacks& active,
    const gameplay::FlatLayers& layers, std::string biome, const std::vector<std::string>& sets) {
    try {
        const auto count = options.vanilla_jar.empty() ? 1u : 2u;
        if (!bundle.rules || bundle.rules->id != contracts::portal_rules || sets.empty() ||
            !gameplay::StructureSettings{true, false, sets}.valid() || !contracts::valid_storage_id(biome) ||
            options.packs.size() != 1 || active.packs().size() != count || !active.builtin_experiment().empty() ||
            layers.empty() || !gameplay::expand_flat_layers(bundle, layers))
            unsupported("expected v15, a fixed flat biome and a single structure pack directory");
        const auto& selected = active.packs().back();
        check_name(selected.name);
        std::size_t resources{};
        auto manifest = check_directory(options.packs.front(), bundle.schema.data_pack_format, &resources);
        auto entries = data::structure_sources(bundle, options.packs.front(), selected);
        if (!entries) unsupported(entries.error());
        if (entries->size() != resources) unsupported("unrecognized structure pack path");
        for (const auto& id : sets) {
            const auto split = id.find(':');
            const auto key = "data/" + id.substr(0, split) + "/worldgen/structure_set/" + id.substr(split + 1) + ".json";
            if (!entries->contains(key)) unsupported("missing external structure set " + id);
        }
        if (manifest.empty())
            manifest = std::format(R"({{"pack":{{"pack_format":{},"description":"Circuit world generation"}}}})",
                                   bundle.schema.data_pack_format);
        WorldgenSource result;
        result.release_ = bundle.id;
        result.name_ = selected.name;
        result.min_y_ = bundle.world.min_y;
        result.biome_ = std::move(biome);
        result.layers_ = layers;
        result.sets_ = sets;
        result.files_ = std::move(*entries);
        result.files_.emplace("pack.mcmeta", std::move(manifest));
        return result;
    } catch (const std::invalid_argument& e) {
        return std::unexpected(e.what());
    } catch (const fs::filesystem_error& e) {
        return std::unexpected(e.what());
    }
}

std::expected<WorldgenSource, std::string> WorldgenSource::select(
    const contracts::VersionBundle& bundle, const data::PackOptions& options,
    const data::DataPacks& active, std::string_view preset,
    const gameplay::FlatLayers& trees, gameplay::ClimateTies ties) {
    try {
        WorldgenSource result;
        result.release_ = bundle.id;
        result.min_y_ = bundle.world.min_y;
        std::optional<data::DataPacks> directory;
        std::string manifest;
        if (builtin_world_preset(preset)) {
            if (!result.matches(bundle) || !trees.empty() || options.vanilla_jar.empty() || !options.packs.empty() ||
                options.biome_reports.empty() || !original_world_packs(bundle, active) ||
                ties != gameplay::ClimateTies::column)
                unsupported("built-in preset requires only the matching vanilla pack, biome reports and v15");
        } else {
            const auto required = options.vanilla_jar.empty() ? 1u : 2u;
            if (options.packs.size() != 1 || active.packs().size() != required ||
                !active.builtin_experiment().empty() || (trees.empty() ? !density_preset_name(preset) : !preset.empty()))
                unsupported("select exactly one external worldgen pack");
            const auto& info = active.packs().back();
            check_name(info.name);
            directory.emplace(standalone(bundle, options.packs.front(), &manifest));
            const auto& supplied = directory->packs().front();
            if (info.name != supplied.name || info.sha256 != supplied.sha256)
                unsupported("selected pack changed after startup");
            result.name_ = info.name;
        }
        const auto& pack = directory ? *directory : active;
        bool needs_reports = false, builtin = false;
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
            const auto dimensions = selected_dimensions(pack, preset);
            for (const auto& [id, world] : dimensions.members()) {
                const auto& gen = field(world, "generator");
                if (!options.vanilla_jar.empty() && active.builtin_noise_settings(bundle, text(gen, "settings")))
                    builtin = true;
                const auto& biomes = field(gen, "biome_source");
                if (biomes.find("preset")) needs_reports = true;
            }
            const auto& resources = builtin || needs_reports ? active : pack;
            if (result.vanilla()) {
                // The release and both biome reports are pinned. Bind all
                // three named dimensions now. The actual seed is supplied
                // to biomes() before accepting any terrain for conversion.
                if (dimensions.members().size() != contracts::dimension_count)
                    unsupported("incomplete built-in dimension list");
                result.spatial_ = true;
            } else if (!read_density_preset(bundle, pack, preset)) {
                const auto* sets = pack.resources("worldgen/structure_set");
                const bool structures = sets && !sets->empty() && bundle.rules && bundle.rules->id == contracts::portal_rules;
                if (!read_spatial_preset(bundle, resources, preset, 0, true, ties, structures))
                    unsupported("worldgen preset has external dependencies or unsupported rules");
                result.spatial_ = true;
            }
            for (const auto level : contracts::level_order) {
                const auto* world = dimensions.find(contracts::dimension_name(level));
                if (!world) {
                    if (result.vanilla()) unsupported("missing built-in dimension");
                    continue;
                }
                const auto& gen = field(*world, "generator");
                auto& profile = result.profiles_[static_cast<std::size_t>(level)];
                profile.settings = text(gen, "settings");
                if (result.vanilla() && !active.builtin_noise_settings(bundle, profile.settings))
                    unsupported("unavailable built-in noise settings");
                auto source = BiomeSource::parse(bundle, field(gen, "biome_source"), &resources);
                if (!source) return std::unexpected(source.error());
                profile.source = std::move(*source);
            }
        }
        if (directory)
            result.files_ = snapshot(bundle, options.packs.front(), pack, result.tree_.has_value(), result.profiles_);
        const auto& primary = result.profiles_.front().source;
        if (!result.tree_ && (result.has_dimensions() || primary.kind != BiomeSource::Kind::fixed ||
                              primary.names.front() != "minecraft:plains")) {
            result.preset_ = preset;
            result.ties_ = ties;
            result.climate_ = !directory || builtin || needs_reports ? std::make_shared<const data::DataPacks>(active)
                : std::make_shared<const data::DataPacks>(std::move(*directory));
        }
        if (!directory) return result;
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
    gen.set("generate_features", Tag::boolean(options.structures.generate));
    gen.set("bonus_chest", Tag::boolean(options.bonus_chest));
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
    if (options.structures.scalar) {
        settings.set("structure_overrides", Tag::string(options.structures.flat_sets.at(0)));
    } else if (!options.structures.inherit_flat && (!options.void_preset || options.void_preset->explicit_structure_overrides)) {
        const auto& sets = options.structures.flat_sets;
        auto ids = Tag::list(trees && sets.empty() ? TagType::end : TagType::string);
        for (const auto& id : sets) ids.push(Tag::string(id));
        settings.set("structure_overrides", std::move(ids));
    }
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
    if (!terrain) return std::unexpected(terrain.error());
    if (!(*terrain)->biomes()) return std::unexpected("invalid generator biome source");
    return (*terrain)->biomes();
}

Tag WorldgenSource::generator(std::uint64_t seed, bool bonus_chest,
                                 const gameplay::StructureSettings& structures) const {
    return make_generator(seed, true, bonus_chest, structures);
}

bool WorldgenSource::matches_generator(std::uint64_t seed, const Tag& saved, bool bonus_chest,
                                        const gameplay::StructureSettings& structures) const {
    if (!accepts_sets(structures)) return false;
    const auto incoming = protocol::nbt::canonical(saved);
    if (incoming == protocol::nbt::canonical(generator(seed, bonus_chest, structures))) return true;
    // Earlier Circuit saves omitted the default checkerboard scale.
    // Keep matching every other tag, including list order and duplicates.
    const auto& source = profiles_.front().source;
    return !tree_ && !has_dimensions() && source.kind == BiomeSource::Kind::checkerboard && source.scale == 2 &&
           incoming == protocol::nbt::canonical(make_generator(seed, false, bonus_chest, structures));
}

Tag WorldgenSource::make_generator(std::uint64_t seed, bool explicit_scale, bool bonus_chest,
                                      const gameplay::StructureSettings& structures) const {
    if (tree_ || flat_structures()) {
        ExportOptions options;
        options.seed = seed;
        options.bonus_chest = bonus_chest;
        options.structures = structures;
        options.flat_layers = layers_;
        options.flat_biome = biome_;
        return flat_generator(min_y_, options, tree_.has_value());
    }
    auto dimensions = Tag::compound();
    for (const auto level : contracts::level_order) {
        const auto& profile = profiles_[static_cast<std::size_t>(level)];
        if (profile.settings.empty()) continue;
        const std::string name{contracts::dimension_name(level)};
        auto generator = Tag::compound();
        generator.set("type", Tag::string("minecraft:noise"));
        generator.set("settings", Tag::string(profile.settings));
        generator.set("biome_source", biome_source(profile.source, explicit_scale));
        auto world = Tag::compound();
        world.set("type", Tag::string(name));
        world.set("generator", std::move(generator));
        dimensions.set(name, std::move(world));
    }
    auto result = Tag::compound();
    result.set("seed", Tag::long_(std::bit_cast<std::int64_t>(seed)));
    result.set("bonus_chest", Tag::boolean(bonus_chest));
    result.set("generate_features", Tag::boolean(structures.generate));
    result.set("dimensions", std::move(dimensions));
    return result;
}

std::expected<void, std::string> WorldgenSource::check_pack(
    const contracts::VersionBundle& bundle, const fs::path& world) const {
    try {
        if (!matches(bundle) || fs::is_symlink(world / "datapacks"))
            unsupported("incompatible worldgen pack location or release");
        if (vanilla()) {
            const auto path = world / "datapacks";
            if (fs::exists(path) && (!fs::is_directory(path) || !fs::is_empty(path)))
                unsupported("built-in conversion cannot preserve a local data pack");
            return {};
        }
        const auto root = world / "datapacks" / name_;
        Files contents;
        if (flat_structures()) {
            std::size_t resources{};
            (void)check_directory(root, bundle.schema.data_pack_format, &resources);
            for (const auto& item : fs::directory_iterator(world / "datapacks"))
                if (item.path().filename() != name_) unsupported("unselected companion data pack");
            const auto disk = data::DataPacks::load(bundle, {{}, {root}}, {});
            if (!disk || disk->packs().size() != 1) unsupported("invalid external structure pack");
            auto entries = data::structure_sources(bundle, root, disk->packs().front());
            if (!entries || entries->size() != resources) unsupported("invalid external structure files");
            contents = std::move(*entries);
        } else {
            const auto disk = standalone(bundle, root);
            contents = snapshot(bundle, root, disk, tree_.has_value(), profiles_);
        }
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
        if (vanilla()) return {};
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
