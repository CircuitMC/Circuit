// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_fossil.hpp"
#include "structure_json.hpp"
#include <array>
#include <cmath>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using namespace structure_json;

int vertical(const Json& anchor, WorldShape noise) {
    fields(anchor, {"absolute", "above_bottom", "below_top"});
    if (anchor.members().size() != 1) bad("ambiguous fossil height");
    if (const auto* a = anchor.find("absolute")) return integer(*a, -2032, 2031);
    if (const auto* a = anchor.find("above_bottom")) return noise.min_y + integer(*a, -2032, 2031);
    return noise.min_y + noise.height - 1 - integer(field(anchor, "below_top"), -2032, 2031);
}

// Fit to isolated single-cell starts over signed horizontal density layers.
// Interpolate an inverse length in exponent space and refine it once.
// Index by squared distance to the footprint, not distance to its centre.
using Weights = std::array<std::array<double, 243>, 24>;
double direction(double height, double w) {
    int exponent{};
    const auto fraction = std::frexp(2 * w, &exponent);
    const auto q = -.067553 - .5 * (2 * fraction + exponent - 2);
    const auto base = std::floor(q);
    const auto first = std::ldexp(1 + q - base, static_cast<int>(base));
    const auto inverse = first * (1.5 - w * first * first);
    return -.8 * height * inverse;
}

Weights weights() {
    Weights out{};
    for (int dy = -12; dy < 12; ++dy) {
        const double height = dy + .5;
        for (int r2 = 0; r2 <= 242; ++r2) {
            const double w = r2 + height * height;
            out[dy + 12][r2] = direction(height,w) * std::exp(-w / 16);
        }
    }
    return out;
}
} // namespace

Fossil fossil_settings(const StructureRegistry::Definition& definition, WorldShape noise) {
    const auto& body = definition.body;
    fields(body, {"type", "biomes", "step", "spawn_overrides", "terrain_adaptation", "height"});
    if (definition.step != "underground_decoration" ||
        (definition.adaptation != "none" && definition.adaptation != "beard_thin") ||
        !field(body, "spawn_overrides").members().empty())
        bad("unsupported fossil step, adaptation or spawns");
    const auto& height = field(body, "height");
    Fossil out{};
    out.thin = definition.adaptation == "beard_thin";
    if (const auto* type = height.find("type")) {
        fields(height, {"type", "min_inclusive", "max_inclusive"});
        if (id(text(*type)) != "minecraft:uniform") bad("unsupported fossil height distribution");
        out.low = vertical(field(height, "min_inclusive"), noise);
        out.high = vertical(field(height, "max_inclusive"), noise);
        out.uniform = true;
    } else {
        out.low = out.high = vertical(height, noise);
    }
    if (out.high < out.low || !noise.contains_y(out.low) || !noise.contains_y(out.high))
        bad("fossil height outside density domain");
    return out;
}

std::optional<Assembly> fossil_piece(const VersionBundle& version, const Catalog& catalog, const Root& root,
    ChunkPos pos, const gameplay::StructureSet::Member& member, gameplay::LevelRandom& random, const Sites& sites,
    const StructureFloor& floor, std::size_t& budget) {
    if (!floor || !budget) bad("missing or exhausted fossil survey");
    --budget;
    const auto& settings = *root.fossil;
    auto origin = chunk_origin(pos);
    origin.x += random.next_int(16);
    origin.z += random.next_int(16);
    origin.y = settings.low + (settings.uniform ? random.next_int(settings.high - settings.low + 1) : 0);
    if (!sites.possible(member, origin.x, origin.z)) return {};
    const auto y = floor(origin, StructureProbe::dry_floor);
    if (!y || !member.allows(sites.biome(origin.x >> 2, *y >> 2, origin.z >> 2))) return {};
    origin.y = *y;
    const auto turn = static_cast<TemplateRotation>(random.next_int(4));
    const auto& entry = root.pool->entries.at(random.next_int(root.pool->total));
    const auto far = entry.geometry->far_corner(version, catalog.level, origin, turn, TemplateMirror::none);
    if (!far) return {};
    const gameplay::StructureBox box{{std::min(origin.x, far->x), origin.y, std::min(origin.z, far->z)},
                                     {std::max(origin.x, far->x), far->y, std::max(origin.z, far->z)}};
    auto bounds = box;
    bounds.low.x -= root.margin();
    bounds.low.z -= root.margin();
    bounds.high.x += root.margin();
    bounds.high.z += root.margin();
    return Assembly{{Piece{&entry, turn, origin, box, {}}}, bounds, origin.y};
}

namespace {
using BoxFalloff = std::array<std::array<double,243>,12>;
BoxFalloff attenuation() {
    BoxFalloff out{};
    for (int distance = 0; distance < 12; ++distance)
        for (int r2 = 0; r2 <= 242; ++r2)
            out[distance][r2] = std::exp(-(r2 + (distance + .5)*(distance + .5)) / 16);
    return out;
}

// In the box profile orientation uses the signed height from the
// foundation. Attenuation measures clearance outside the occupied body.
void stamp(ChunkPos pos, std::span<double> column, const gameplay::StructureBox& box,
           int bottom, bool volume = false, double strength = 1.) {
    static const auto table = weights();
    const auto base = chunk_origin(pos);
    if (box.low.x >= base.x+27 || box.high.x <= base.x-12 ||
        box.low.z >= base.z+27 || box.high.z <= base.z-12) return;
    const int first = std::max(volume ? -11 : -12, bottom - box.low.y);
    const int cap = volume ? box.high.y - box.low.y : 0;
    const int end = std::min(cap + 12, bottom + static_cast<int>(column.size() / 256) - box.low.y);
    static const auto falloff = attenuation();
    for (int z = 0; z < 16; ++z) for (int x = 0; x < 16; ++x) {
        const int dx = std::max({0, base.x + x - box.high.x, box.low.x - base.x - x});
        const int dz = std::max({0, base.z + z - box.high.z, box.low.z - base.z - z});
        if (dx >= 12 || dz >= 12) continue;
        const int r2 = dx * dx + dz * dz;
        for (int dy = first; dy < end; ++dy) {
            const auto index = (box.low.y + dy - bottom) * 256 + z * 16 + x;
            if (volume) {
                const auto distance = std::max({0,-dy,dy-cap});
                const auto y = dy + .5;
                column[index] += direction(y, r2+y*y) * falloff[distance][r2];
            } else column[index] += strength * table[dy + 12][r2];
        }
    }
}
// Buried structures blend around the foundation plane. Their vertical
// reach is twice the horizontal reach and ignores the height of the roof.
void mound(ChunkPos pos, std::span<double> column, const gameplay::StructureBox& box, int bottom) {
    static const auto table = [] {
        std::array<double,144> weights{};
        for (unsigned i = 0; i < weights.size(); ++i) weights[i] = 1 - std::sqrt(i)/12;
        return weights;
    }();
    const auto base = chunk_origin(pos);
    const auto start = std::max(bottom,box.low.y-11);
    const auto end = std::min(bottom + static_cast<int>(column.size()/256),box.low.y+12);
    for (int z = 0; z < 16; ++z) for (int x = 0; x < 16; ++x) {
        const int dx = std::max({0,base.x+x-box.high.x,box.low.x-base.x-x});
        const int dz = std::max({0,base.z+z-box.high.z,box.low.z-base.z-z});
        if (dx >= 6 || dz >= 6) continue;
        const int lateral = 4 * (dx*dx + dz*dz);
        for (int y = start; y < end; ++y) {
            const int dy = y-box.low.y;
            const auto squared = lateral+dy*dy;
            if (squared < 144) column[(y-bottom)*256+z*16+x] += table[squared];
        }
    }
}
} // namespace

void thin_relief(ChunkPos pos, std::span<double> column, const gameplay::StructureBox& box, int bottom) {
    stamp(pos,column,box,bottom);
}

void settlement_relief(ChunkPos pos, std::span<double> column, const Assembly& plan,
                       int bottom, Settlement::Relief adaptation) {
    if (adaptation == Settlement::Relief::none) return;
    for (const auto& piece : plan.pieces) {
        if (piece.element->follows_surface) continue;
        auto envelope = piece.box;
        envelope.low.y += piece.ground_level_delta;
        if (adaptation == Settlement::Relief::bury) mound(pos,column,envelope,bottom);
        else stamp(pos,column,envelope,bottom,adaptation == Settlement::Relief::box);
    }
    for (const auto& piece : plan.pieces) {
        for (const auto& edge : piece.junctions) {
            auto anchor = edge.other;
            anchor.y = plan.ground + edge.ground_adjust;
            stamp(pos,column,{anchor,anchor},bottom,false,.5);
        }
    }
}
} // namespace circuit::server::jigsaw
