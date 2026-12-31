// SPDX-License-Identifier: AGPL-3.0-only
#include "biome_flowers.hpp"
#include "density_json.hpp"
#include "feature_program.hpp"
#include <ranges>
#include <set>
#include <stdexcept>

namespace circuit::server {
using namespace features;
using density_json::Kind;
namespace {
struct Unloaded {};

// The configured feature that a flower patch repeats, at one cell.
gameplay::Growth one_plant(const contracts::VersionBundle& bundle, const data::DataPacks& packs, const Json& feature) {
    auto plan = std::make_shared<Program>();
    plan->release = bundle.schema.content_release;
    plan->shape = bundle.world;
    plan->official = true;
    plan->biomes.vegetation = true;
    plan->materials.add(gameplay::blocks::air());
    Mask everywhere;
    everywhere.set();
    auto action = Compiler{bundle, packs, *plan}.configured(feature, everywhere, 0);
    return [plan = std::shared_ptr<const Program>(std::move(plan)), action = std::move(action)](
               Site at, const gameplay::GrowthRead& read, gameplay::LevelRandom& random)
               -> std::optional<std::vector<gameplay::GrownBlock>> {
        Program local = *plan;
        // Materials are handed out by reference while the world adds more.
        local.materials.slots.reserve(Terrain::material_limit);
        const auto source = contracts::chunk_of(at);
        Window view(local, source, [&](Site p) {
            const auto block = read(p);
            if (block.is_unloaded()) throw Unloaded{};
            return local.materials.add(block, true);
        });
        Stream stream{};
        stream.level = &random;
        try {
            if (!action(view, at, stream)) return {};
        } catch (const Unloaded&) {
            return {};
        } catch (const std::invalid_argument&) {
            return {}; // a pack's feature that these rules cannot place, as in compile_live_feature
        }
        std::vector<gameplay::GrownBlock> result;
        const auto edits = view.finish();
        for (std::size_t i = 0; i < edits.tiles.size(); ++i) {
            const auto base = contracts::chunk_origin(
                {source.x + static_cast<int>(i % 3) - 1, source.z + static_cast<int>(i / 3) - 1}, local.shape.min_y);
            std::set<int> seen;
            for (const auto& change : std::views::reverse(edits.tiles[i]))
                if (seen.insert(change.cell).second)
                    result.emplace_back(Site{base.x + change.cell % 16, base.y + change.cell / 256, base.z + change.cell / 16 % 16},
                                        local.materials[change.state].block);
        }
        std::ranges::reverse(result);
        return result;
    };
}
} // namespace

BiomeFlowers biome_flowers(const contracts::VersionBundle& bundle, const data::DataPacks& packs) {
    BiomeFlowers result;
    std::map<std::string, std::shared_ptr<const gameplay::Growth>, std::less<>> known; // by placed feature; empty for no flower
    const auto* biomes = packs.resources("worldgen/biome");
    if (!biomes) return result;
    // One plant of the placed feature, when it is of the type `flower`.
    const auto plant = [&](const std::string& placed) -> std::shared_ptr<const gameplay::Growth> {
        const auto read = [&](const Compiler& c) {
            const auto resolve = [&](std::string_view type, const Json& node) {
                return node.kind() == Kind::string ? c.resource(type, node.as_string()) : node;
            };
            const auto patch = resolve("worldgen/configured_feature",
                                       density_json::field(c.resource("worldgen/placed_feature", placed), "feature"));
            if (density_json::text(patch, "type") != "minecraft:flower") return Json{};
            const auto one = resolve("worldgen/placed_feature", density_json::field(density_json::field(patch, "config"), "feature"));
            return resolve("worldgen/configured_feature", density_json::field(one, "feature"));
        };
        Program probe;
        probe.release = bundle.schema.content_release;
        const auto found = read(Compiler{bundle, packs, probe});
        if (found.kind() != Kind::object) return {};
        return std::make_shared<const gameplay::Growth>(one_plant(bundle, packs, found));
    };
    for (const auto& [biome, text] : *biomes) {
        const auto json = Json::parse(text);
        const auto* steps = json ? json->find("features") : nullptr;
        if (!steps) continue;
        for (const auto& step : steps->items())
            for (const auto& entry : step.items()) {
                if (entry.kind() != Kind::string) continue;
                const auto& id = entry.as_string();
                auto it = known.find(id);
                if (it == known.end()) {
                    std::shared_ptr<const gameplay::Growth> made;
                    try {
                        made = plant(id);
                    } catch (const std::invalid_argument&) {
                        // A form Circuit cannot place: the biome does without it.
                    }
                    it = known.emplace(id, std::move(made)).first;
                }
                if (it->second) result[biome].push_back(it->second);
            }
    }
    return result;
}

} // namespace circuit::server
