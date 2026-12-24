// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_program.hpp"
#include "density_json.hpp"
#include <algorithm>
#include <ranges>

namespace circuit::server::features {
namespace {
using gameplay::GrownBlock;
using density_json::Kind;
constexpr std::array around{Site{1, 0, 0}, Site{-1, 0, 0}, Site{0, 1, 0}, Site{0, -1, 0}, Site{0, 0, 1}, Site{0, 0, -1}};
using Key = std::array<int, 3>;
Key key(Site p) { return {p.x, p.y, p.z}; }
Site shifted(Key p, Site d) { return {p[0] + d.x, p[1] + d.y, p[2] + d.z}; }

// The distance of every grown leaf to the nearest log, through any leaves.
std::map<Key, int> distances(Window& view, const std::vector<Key>& grown, const Names& logs) {
    constexpr int reach = 7;
    std::map<Key, int> result;
    std::vector<Key> row = grown;
    for (const auto& p : grown) result[p] = reach;
    // Leaves that were there before can lead to a log as well.
    for (int step = 1; step < reach; ++step) {
        std::vector<Key> next;
        for (const auto& p : row) for (const auto d : around)
            if (const auto q = shifted(p, d); view.at(q).leaves && result.try_emplace(key(q), reach).second)
                next.push_back(key(q));
        row = std::move(next);
    }
    row.clear();
    for (auto& [p, distance] : result)
        for (const auto d : around)
            if (logs.contains(view.at(shifted(p, d)).name)) {
                distance = 1;
                row.push_back(p);
                break;
            }
    for (int step = 2; step < reach; ++step) {
        std::vector<Key> next;
        for (const auto& p : row) for (const auto d : around) {
            const auto it = result.find(key(shifted(p, d)));
            if (it == result.end() || it->second != reach) continue;
            it->second = step;
            next.push_back(it->first);
        }
        row = std::move(next);
    }
    return result;
}
} // namespace

namespace {
gameplay::Growth compile(const contracts::VersionBundle& bundle, const data::DataPacks& packs,
                         const std::function<Json(const Compiler&)>& feature) {
    auto plan = std::make_shared<Program>();
    plan->release = bundle.schema.content_release;
    plan->shape = bundle.world;
    plan->materials.add(gameplay::blocks::air());
    const Compiler compiler{bundle, packs, *plan};
    Mask everywhere;
    everywhere.set();
    auto action = compiler.configured(feature(compiler), everywhere, 0);
    const auto* tag = packs.tag("block", "minecraft:logs");
    if (!tag) density_json::unsupported("block tag minecraft:logs");
    auto names = std::make_shared<std::vector<std::string>>(tag->begin(), tag->end());
    for (auto& name : *names) if (name.starts_with("minecraft:")) name.erase(0, 10);
    return [plan = std::shared_ptr<const Program>(std::move(plan)), action = std::move(action), names](
               Site at, const gameplay::GrowthRead& read, gameplay::LevelRandom& random)
               -> std::optional<std::vector<GrownBlock>> {
        Program local = *plan;
        // Materials are handed out by reference while the world adds more.
        local.materials.slots.reserve(Terrain::material_limit);
        const auto source = contracts::chunk_of(at);
        Window view(local, source, [&](Site p) { return local.materials.add(read(p), true); });
        Stream stream{};
        stream.level = &random;
        if (!action(view, at, stream)) return {};
        const Names logs(names->begin(), names->end());
        // The last write to a cell counts, in the order of those writes.
        const auto edits = view.finish();
        std::vector<GrownBlock> result;
        std::vector<Key> leaves;
        for (std::size_t i = 0; i < edits.tiles.size(); ++i) {
            const auto base = contracts::chunk_origin({source.x + static_cast<int>(i % 3) - 1, source.z + static_cast<int>(i / 3) - 1},
                                                      local.shape.min_y);
            std::set<int> seen;
            for (const auto& change : std::views::reverse(edits.tiles[i])) {
                if (!seen.insert(change.cell).second) continue;
                const Site p{base.x + change.cell % 16, base.y + change.cell / 256, base.z + change.cell / 16 % 16};
                auto& block = result.emplace_back(p, local.materials[change.state].block);
                if (change.detail >= 2 && change.detail != Change::structural) block.object = edits.objects.at(change.detail - 2);
                if (local.materials[change.state].leaves) leaves.push_back(key(p));
            }
        }
        std::ranges::reverse(result);
        const auto distance = distances(view, leaves, logs);
        for (auto& block : result) {
            const auto it = distance.find(key(block.pos));
            if (it == distance.end()) continue;
            const auto slot = view.get(block.pos);
            if (const auto states = local.materials.distance.find(slot); states != local.materials.distance.end())
                block.state = local.materials[states->second[static_cast<std::size_t>(it->second)]].block;
        }
        return result;
    };
}
} // namespace

gameplay::Growth compile_growth(const contracts::VersionBundle& bundle, const data::DataPacks& packs, const std::string& id) {
    return compile(bundle, packs, [&](const Compiler& c) { return c.resource("worldgen/configured_feature", id); });
}

std::map<std::string, std::vector<std::shared_ptr<const gameplay::Growth>>, std::less<>> biome_flowers(
    const contracts::VersionBundle& bundle, const data::DataPacks& packs) {
    std::map<std::string, std::vector<std::shared_ptr<const gameplay::Growth>>, std::less<>> result;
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
        return std::make_shared<const gameplay::Growth>(compile(bundle, packs, [&](const Compiler&) { return found; }));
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

} // namespace circuit::server::features
