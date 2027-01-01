// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_program.hpp"
#include "density_json.hpp"
#include <algorithm>
#include <ranges>

namespace circuit::server::features {
namespace {
using gameplay::GrownBlock;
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

struct Living {
    Program plan;
    Action action;
    std::vector<std::string> logs;
};

std::shared_ptr<const Living> living(const contracts::VersionBundle& bundle, const data::DataPacks& packs,
                                     const std::string& id, Program plan) {
    auto result = std::make_shared<Living>();
    result->plan = std::move(plan);
    result->plan.release = bundle.schema.content_release;
    result->plan.official = result->plan.biomes.revised = true;
    result->plan.biomes.vegetation = true;
    result->plan.materials.add(gameplay::blocks::air());
    const Compiler compiler{bundle, packs, result->plan};
    Mask everywhere;
    everywhere.set();
    result->action = compiler.configured(compiler.resource("worldgen/configured_feature", id), everywhere, 0);
    const auto* tag = packs.tag("block", "minecraft:logs");
    if (!tag) density_json::unsupported("block tag minecraft:logs");
    result->logs.assign(tag->begin(), tag->end());
    for (auto& name : result->logs) if (name.starts_with("minecraft:")) name.erase(0, 10);
    return result;
}

std::optional<gameplay::GeneratedPlacement> grow(
    const Living& feature, Site at, const gameplay::GrowthRead& read, gameplay::LevelRandom& random,
    const std::function<std::string_view(Site)>& biome = {}, std::int64_t day_time = 0, bool growing_tree = false) {
    Program local = feature.plan;
    // Materials are handed out by reference while the world adds more.
    local.materials.slots.reserve(Terrain::material_limit);
    const auto source = contracts::chunk_of(at);
    std::function<Slot(Site)> climate;
    if (biome && local.biomes.field) climate = [&](Site p) {
        const auto names = local.biomes.field->palette();
        const auto known = std::ranges::find(names, biome(p));
        if (known == names.end()) throw std::invalid_argument("a biome outside the generator");
        return static_cast<Slot>(known - names.begin());
    };
    Window view(local, source, [&](Site p) { return local.materials.add(read(p), true); }, std::move(climate));
    gameplay::GeneratedPlacement result;
    if (growing_tree) view.growth = &result.blocks;
    Stream stream{};
    stream.level = &random;
    if (!feature.action(view, at, stream)) return {};
    const Names logs(feature.logs.begin(), feature.logs.end());
    // A tree in the simulation keeps the original writes, including a
    // second kind of azalea leaf or a root over moss carpet. The level
    // numbers the leaves itself. Other placements keep one state per cell.
    const auto edits = view.finish();
    std::vector<Key> leaves;
    for (std::size_t i = 0; i < edits.tiles.size(); ++i) {
        const auto base = contracts::chunk_origin({source.x + static_cast<int>(i % 3) - 1, source.z + static_cast<int>(i / 3) - 1},
                                                  local.shape.min_y);
        const auto site = [&](int cell) { return Site{base.x + cell % 16, base.y + cell / 256, base.z + cell / 16 % 16}; };
        std::set<int> seen;
        for (const auto& change : std::views::reverse(edits.tiles[i])) {
            if (!seen.insert(change.cell).second) continue;
            const auto p = site(change.cell);
            if (local.materials[change.state].leaves) leaves.push_back(key(p));
            if (growing_tree) continue;
            auto& block = result.blocks.emplace_back(p, local.materials[change.state].block);
            if (change.object()) block.object = edits.objects.at(change.detail - 2);
        }
        for (const auto& change : edits.tiles[i]) {
            const bool of_block = change.detail == Change::turn, now = change.detail == Change::spring;
            if (change.detail != 1 && !of_block && !now) continue;
            // Official servers let a block placed in a live level run in the next tick.
            result.turns.push_back({site(change.cell), of_block ? std::optional(1) : now ? std::optional(0) : std::nullopt,
                                    !of_block});
        }
    }
    // Keep the same loaded-column checks around the crown in both modes.
    const auto distance = distances(view, leaves, logs);
    if (!growing_tree) {
        std::ranges::reverse(result.blocks);
        for (auto& block : result.blocks) {
            const auto it = distance.find(key(block.pos));
            if (it == distance.end()) continue;
            const auto slot = view.get(block.pos);
            if (const auto states = local.materials.distance.find(slot); states != local.materials.distance.end())
                block.state = local.materials[states->second[static_cast<std::size_t>(it->second)]].block;
        }
    }
    for (const auto& body : edits.residents) {
        auto actor = *body;
        if (local.at_birth) local.at_birth(actor, day_time);
        result.residents.push_back(std::make_shared<const gameplay::Entity>(std::move(actor)));
    }
    return result;
}

struct Unloaded {};
} // namespace

gameplay::Growth compile_growth(const contracts::VersionBundle& bundle, const data::DataPacks& packs,
                                const std::string& id) {
    Program plan;
    plan.shape = bundle.world;
    return [feature = living(bundle, packs, id, std::move(plan))](
               Site at, const gameplay::GrowthRead& read, gameplay::LevelRandom& random)
               -> std::optional<std::vector<GrownBlock>> {
        try {
            auto grown = grow(*feature, at, [&](Site p) {
                const auto block = read(p);
                if (block.is_unloaded()) throw Unloaded{};
                return block;
            }, random);
            if (!grown) return {};
            return std::move(grown->blocks);
        } catch (const Unloaded&) {
            return {}; // no room
        }
    };
}

LiveFeature compile_live_feature(const contracts::VersionBundle& bundle, const data::DataPacks& packs, const std::string& id,
                                 contracts::WorldShape shape, contracts::WorldShape generated, const BiomeMap& biomes) {
    Program plan;
    plan.shape = shape;
    plan.generated = generated;
    plan.biomes = biomes;
    return [feature = living(bundle, packs, id, std::move(plan))](
               Site at, const gameplay::GenerationWindow& window, gameplay::LevelRandom& random)
               -> gameplay::WorldGenerator::Result {
        using enum gameplay::GenerationFailure;
        try {
            auto grown = grow(*feature, at, [&](Site p) {
                if (!window.loaded(contracts::chunk_of(p))) throw Unloaded{};
                return window.block(p);
            }, random, window.biome, window.day_time, window.growing_tree);
            if (!grown) return std::unexpected(gameplay::GenerationError{refused, "the feature placed nothing"});
            return std::move(*grown);
        } catch (const Unloaded&) {
            return std::unexpected(gameplay::GenerationError{unloaded, "the feature reaches a column that is not loaded"});
        } catch (const std::invalid_argument& error) {
            return std::unexpected(gameplay::GenerationError{unsupported, error.what()});
        }
    };
}

} // namespace circuit::server::features
