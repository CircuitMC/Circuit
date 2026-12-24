// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_ruin.hpp"
#include "structure_json.hpp"

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using namespace structure_json;
using gameplay::StructureBox;

float chance(const Json& settings, std::string_view key) {
    const auto& value = field(settings, key);
    if (value.kind() != Kind::number || !std::isfinite(value.as_number()) ||
        value.as_number() < 0 || value.as_number() > 1) bad("invalid ocean ruin probability");
    return static_cast<float>(value.as_number());
}

StructureBox footprint(BlockPos p, TemplateRotation rotation, bool large) {
    int x = large ? 15 : 5, z = large ? 15 : 6;
    for (unsigned n = 0; n < static_cast<unsigned>(rotation); ++n) std::tie(x,z) = std::pair{-z,x};
    return {{p.x + std::min(0, x), p.y, p.z + std::min(0, z)},
            {p.x + std::max(0, x), p.y + (large ? 15 : 6), p.z + std::max(0, z)}};
}

// The asymmetric offsets are relative to the low corner of the rotated
// large piece. All eight positions consume their draws before selection.
struct Window { int x, span_x, z, span_z; };
constexpr Window neighbours[]{
    {-15, 8, 17, 7}, {-15, 8, 1, 7}, {-15, 8, -12, 5}, {1, 7, 17, 7},
    {1, 7, -12, 3}, {17, 7, 19, 6}, {17, 7, 1, 7}, {17, 7, -12, 5}
};
} // namespace

Root ruin_settings(const VersionBundle& version, const data::DataPacks& packs,
                   const StructureRegistry::Definition& def, unsigned ordinal,
                   std::size_t& remaining, std::map<std::string, std::shared_ptr<const Hull>>& resources) {
    fields(def.body, {"type", "step", "biomes", "spawn_overrides", "terrain_adaptation",
                      "biome_temp", "large_probability", "cluster_probability"});
    if (def.type != "minecraft:ocean_ruin" || def.step != "surface_structures" || def.adaptation != "none" ||
        !field(def.body, "spawn_overrides").members().empty()) bad("unsupported ocean ruin placement");
    const auto& climate = text(field(def.body, "biome_temp"));
    if (climate != "warm" && climate != "cold") bad("invalid ocean ruin climate");
    const bool cold = climate == "cold";
    Root root;
    root.ruin = RuinSettings{ordinal, chance(def.body, "large_probability"), chance(def.body, "cluster_probability"), cold};
    root.depth = 1;
    auto pool = std::make_shared<Pool>();
    // Each choice is contiguous. All three cold layers use one index.
    constexpr int cold_large[]{1, 2, 3, 8};
    constexpr const char* cold_layers[]{"brick", "cracked", "mossy"};
    for (int i = 0; i < 12; ++i) {
        const bool large = i >= 8;
        const auto number = !large ? 1 + i : cold ? cold_large[i - 8] : 4 + i - 8;
        for (int layer = 0; layer < (cold ? 3 : 1); ++layer) {
            const std::string name = cold ? cold_layers[layer] : "warm";
            auto key = std::string("minecraft:underwater_ruin/") + (large ? "big_" : "") +
                       name + "_" + std::to_string(number);
            if (!resources.contains(key)) {
                auto geometry = load_ruin(version, packs, key, large);
                if (geometry->cells.size() > remaining) bad("ocean ruin cell budget exceeded");
                remaining -= geometry->cells.size();
                resources.emplace(key, std::move(geometry));
            }
            const float integrity = layer == 2 ? 0.5f : layer == 1 ? 0.7f : large ? 0.9f : 0.8f;
            auto& value = pool->entries.emplace_back();
            value.location = key;
            value.hull = resources.at(key);
            value.weight = 1;
            value.ruin = {integrity, cold, large};
            ++pool->total;
        }
    }
    root.pool = std::move(pool);
    return root;
}

BlockPos ruin_cell(const Piece& piece, BlockPos local) {
    int x = local.x, z = local.z;
    for (unsigned n = 0; n < static_cast<unsigned>(piece.rotation); ++n) std::tie(x,z) = std::pair{-z,x};
    return {piece.origin.x + x, piece.origin.y + local.y, piece.origin.z + z};
}

std::optional<Assembly> ruin_marker(ChunkPos pos, const gameplay::StructureSet::Member& member,
    const Root& root, gameplay::LevelRandom& random, const Sites& sites, const StructureFloor& floor) {
    const auto origin = chunk_origin(pos, ship_marker_y);
    if (!std::ranges::all_of(sites.palette(), [&](const auto& name) { return member.allows(name); })) {
        const int x = origin.x + 8, z = origin.z + 8;
        if (!sites.possible(member, x, z)) return {};
        const auto y = floor({x, 0, z}, StructureProbe::ocean_floor);
        if (!y || !member.allows(sites.biome(x >> 2, *y >> 2, z >> 2))) return {};
    }
    const auto& settings = *root.ruin;
    const auto turn = [&] { return static_cast<TemplateRotation>(random.next_int(4)); };
    const auto rotation = turn();
    const auto large = random.next_float() <= settings.large_probability;
    const auto anchor = footprint(origin, rotation, large);
    Assembly result{{}, anchor, origin.y};
    const auto place = [&](BlockPos p, TemplateRotation angle, bool big, const StructureBox& area) {
        const int variant = big ? 8 + random.next_int(4) : random.next_int(8);
        const int layers = settings.cold ? 3 : 1;
        for (int n = 0; n < layers; ++n)
            result.pieces.push_back({&root.pool->entries.at(variant * layers + n), angle, p, area, {}});
        auto& [lo,hi] = result.bounds;
        lo.x = std::min(lo.x, area.low.x);
        lo.z = std::min(lo.z, area.low.z);
        hi.x = std::max(hi.x, area.high.x);
        hi.z = std::max(hi.z, area.high.z);
    };
    place(origin, rotation, large, anchor);
    if (large && random.next_float() <= settings.cluster_probability) {
        std::vector<BlockPos> points;
        points.reserve(std::size(neighbours));
        for (const auto w : neighbours)
            points.push_back({anchor.low.x + w.x + random.next_int(w.span_x), origin.y,
                              anchor.low.z + w.z + random.next_int(w.span_z)});
        for (int count = 4 + random.next_int(5); count; --count) {
            const auto at = points.begin() + random.next_int(static_cast<int>(points.size()));
            const auto p = *at;
            points.erase(at);
            const auto angle = turn();
            const auto area = footprint(p, angle, false);
            if (area.high.x < anchor.low.x || area.low.x > anchor.high.x ||
                area.high.z < anchor.low.z || area.low.z > anchor.high.z)
                place(p, angle, false, area);
        }
    }
    if (!within_border(result.bounds.low) || !within_border(result.bounds.high)) return {};
    return result;
}
} // namespace circuit::server::jigsaw
