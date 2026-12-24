// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_registry.hpp"
#include "structure_json.hpp"
#include <algorithm>
#include <cmath>
#include <iterator>
#include <set>
#include <stdexcept>

namespace circuit::server {
namespace {
using namespace structure_json;
using gameplay::StructureSet;
class Compiler {
    const data::DataPacks& packs_;
    std::set<std::string_view> available_;
    std::size_t bytes_{16u << 20};
    std::size_t choices_{8192}, names_{131072};
    StructureRegistry out_;

    Json load(const Resources* resources, const std::string& key) {
        return structure_json::load(resources, key, bytes_);
    }

    std::vector<std::string> biomes(const Json& value) const {
        std::vector<std::string> result;
        if (value.kind() == Kind::array) {
            if (value.items().size() > 4096) bad("too many biomes");
            for (const auto& entry : value.items()) result.push_back(id(text(entry)));
        } else if (text(value).starts_with('#')) {
            const auto name = id(text(value).substr(1));
            const auto* entries = packs_.tag("worldgen/biome", name);
            if (!entries || entries->size() > 4096) bad("unavailable biome tag #" + name);
            result = *entries;
        } else {
            result.push_back(id(text(value)));
        }
        std::ranges::sort(result);
        if (std::ranges::adjacent_find(result) != result.end()) bad("duplicate biome");
        return result;
    }

    const StructureRegistry::Definition& definition(const std::string& name) {
        if (const auto it = out_.definitions.find(name); it != out_.definitions.end()) return it->second;
        auto body = load(packs_.resources("worldgen/structure"), name);
        fields(body);
        auto type = id(text(field(body, "type")));
        auto step = text(field(body, "step"));
        auto adjustment = body.find("terrain_adaptation") ? text(*body.find("terrain_adaptation")) : "none";
        constexpr std::string_view steps[] = {"raw_generation", "lakes", "local_modifications", "underground_structures",
            "surface_structures", "strongholds", "underground_ores", "underground_decoration", "fluid_springs",
            "vegetal_decoration", "top_layer_modification"};
        constexpr std::string_view adjustments[] = {"none", "bury", "beard_thin", "beard_box", "encapsulate"};
        if (std::ranges::find(steps, step) == std::end(steps) ||
            std::ranges::find(adjustments, adjustment) == std::end(adjustments))
            bad("unknown decoration step or terrain adaptation in " + name);
        const auto selected = biomes(field(body, "biomes"));
        fields(field(body, "spawn_overrides"));
        return out_.definitions.emplace(name, StructureRegistry::Definition{std::move(type), std::move(step),
            std::move(adjustment), selected, std::move(body)}).first->second;
    }

    void placement(const Json& body, StructureSet& set) const {
        using enum StructureSet::Pattern;
        const auto type = id(text(field(body, "type")));
        if (type == "minecraft:random_spread") {
            fields(body, {"type","locate_offset","frequency","frequency_reduction_method","salt","exclusion_zone",
                          "spacing","separation","spread_type"});
            set.spacing = static_cast<std::uint16_t>(integer(field(body, "spacing"), 1, 4096));
            set.separation = static_cast<std::uint16_t>(integer(field(body, "separation"), 0, set.spacing - 1));
            if (const auto* spread = body.find("spread_type")) {
                if (text(*spread) == "triangular") set.pattern = triangular;
                else if (text(*spread) != "linear") bad("unknown spread type");
            }
        } else if (type == "minecraft:concentric_rings") {
            fields(body, {"type","locate_offset","frequency","frequency_reduction_method","salt","exclusion_zone",
                          "distance","spread","count","preferred_biomes"});
            set.pattern = concentric;
            set.distance = static_cast<std::uint16_t>(integer(field(body, "distance"), 1, 1023));
            set.spread = static_cast<std::uint16_t>(integer(field(body, "spread"), 1, 1023));
            set.count = static_cast<std::uint16_t>(integer(field(body, "count"), 1, 4095));
            set.preferred = biomes(field(body, "preferred_biomes"));
            std::erase_if(set.preferred, [&](const auto& name) { return !available_.contains(name); });
        } else bad("unknown placement type " + type);
        set.salt = static_cast<std::uint32_t>(integer(field(body, "salt"), 0, INT32_MAX));
        if (const auto* limit = body.find("frequency")) {
            if (limit->kind() != Kind::number || !std::isfinite(limit->as_number()) ||
                limit->as_number() < 0 || limit->as_number() > 1) bad("invalid frequency");
            set.frequency = static_cast<float>(limit->as_number());
        }
        if (const auto* method = body.find("frequency_reduction_method")) {
            using enum StructureSet::Frequency;
            if (text(*method) == "legacy_type_1") set.reduction = outpost;
            else if (text(*method) == "legacy_type_2") set.reduction = treasure;
            else if (text(*method) == "legacy_type_3") set.reduction = mineshaft;
            else if (text(*method) != "default") bad("unknown frequency method");
        }
        if (const auto* offset = body.find("locate_offset")) {
            const auto& values = offset->items();
            if (offset->kind() != Kind::array || values.size() != 3) bad("invalid locate offset");
            set.locate_offset = {integer(values[0], -16, 16), integer(values[1], -16, 16), integer(values[2], -16, 16)};
        }
        if (const auto* zone = body.find("exclusion_zone")) {
            fields(*zone, {"chunk_count","other_set"});
            set.exclusion_radius = static_cast<std::uint8_t>(integer(field(*zone, "chunk_count"), 1, 16));
            set.exclude = id(text(field(*zone, "other_set")));
        }
    }

public:
    explicit Compiler(const data::DataPacks& packs) : packs_(packs) {}

    StructureRegistry run(std::uint64_t seed, contracts::DimensionId dimension,
                          std::span<const std::string> possible, const gameplay::StructureLayout::BiomeAt& source,
                          std::optional<std::span<const std::string>> overrides,
                          const gameplay::StructureLayout::Rings& rings) {
        using gameplay::StructureSettings;
        if (possible.empty() || possible.size() > 4096 || (overrides && dimension != contracts::DimensionId::overworld))
            bad("invalid dimension or biome palette");
        for (const auto& name : possible) {
            if (!contracts::valid_storage_id(name)) bad("invalid biome");
            available_.insert(name);
        }
        const auto* files = packs_.resources("worldgen/structure_set");
        std::vector<std::string> work;
        if (overrides) {
            if (overrides->size() > StructureSettings::max_sets) bad("too many set overrides");
            work.assign(overrides->begin(), overrides->end());
        } else if (files) {
            if (files->size() > StructureSettings::max_sets) bad("too many structure sets");
            for (const auto& [name, ignored] : *files) work.push_back(name);
        }
        std::set<std::string> known(work.begin(), work.end());
        if (work.size() != known.size()) bad("duplicate structure set override");
        const auto requested = work.size();
        std::vector<StructureSet> sets;
        for (std::size_t i = 0; i < work.size(); ++i) {
            StructureSet set;
            set.name = work[i];
            const auto body = load(files, set.name);
            fields(body, {"structures","placement"});
            placement(field(body, "placement"), set);
            const auto& entries = field(body, "structures");
            if (entries.kind() != Kind::array || entries.items().empty() ||
                entries.items().size() > 256 || entries.items().size() > choices_)
                bad("invalid weighted entries in " + set.name);
            choices_ -= entries.items().size();
            bool any = false;
            for (const auto& entry : entries.items()) {
                fields(entry, {"structure", "weight"});
                auto name = id(text(field(entry, "structure")));
                const auto weight = integer(field(entry, "weight"), 1, INT32_MAX);
                const auto& options = definition(name).biomes;
                if (options.size() > names_) bad("excessive biome choices");
                names_ -= options.size();
                any |= std::ranges::any_of(options, [&](const auto& key) { return available_.contains(key); });
                set.members.push_back({std::move(name), static_cast<std::uint32_t>(weight), options});
            }
            set.active = i < requested && any;
            if (!set.exclude.empty() && known.insert(set.exclude).second) {
                if (work.size() >= StructureSettings::max_sets) bad("excessive excluded sets");
                work.push_back(set.exclude);
            }
            sets.push_back(std::move(set));
        }
        auto compiled = gameplay::StructureLayout::compile(seed, dimension, std::move(sets), source, rings);
        if (!compiled) bad(compiled.error());
        out_.layout = std::move(*compiled);
        return std::move(out_);
    }
};
} // namespace

std::expected<StructureRegistry, std::string> compile_structure_registry(
    const data::DataPacks& packs, std::uint64_t seed, contracts::DimensionId dimension,
    std::span<const std::string> possible_biomes, const gameplay::StructureLayout::BiomeAt& source,
    std::optional<std::span<const std::string>> overrides, const gameplay::StructureLayout::Rings& rings) {
    try {
        return Compiler(packs).run(seed, dimension, possible_biomes, source, overrides, rings);
    } catch (const std::invalid_argument& e) {
        return std::unexpected(e.what());
    }
}
} // namespace circuit::server
