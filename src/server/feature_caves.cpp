// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_caves.hpp"
#include <bitset>
#include <cmath>

namespace circuit::server::features {
namespace {
using namespace caves;

// Form the entire lake before testing the banks. Shared faces between
// lobes are internal, even when the wall of one lobe would be exposed.
struct Basin {
    std::bitset<2048> volume{}, bank{};
    static unsigned cell(int x, int y, int z) { return (x * 16 + z) * 8 + y; }

    explicit Basin(Stream& rng) {
        const int count = 4 + rng.below(4);
        for (int i = 0; i < count; ++i) {
            const auto rx = 1.5 + 3 * rng.precise();
            const auto ry = 1. + 2 * rng.precise();
            const auto rz = 1.5 + 3 * rng.precise();
            const auto cx = 1 + rx + rng.precise() * (14 - 2 * rx);
            const auto cy = 2 + ry + rng.precise() * (4 - 2 * ry);
            const auto cz = 1 + rz + rng.precise() * (14 - 2 * rz);
            for (int x = 1; x < 15; ++x) for (int z = 1; z < 15; ++z) {
                const double u = (x - cx) / rx, v = (z - cz) / rz;
                if (u * u + v * v >= 1) continue;
                for (int y = 1; y < 7; ++y) {
                    const auto w = (y - cy) / ry;
                    if (u * u + v * v + w * w < 1) volume.set(cell(x, y, z));
                }
            }
        }
        // Every ellipsoid is inset on all axes, so adjacent bits never
        // wrap from one row to another.
        for (unsigned stride : {1U, 8U, 128U}) bank |= (volume << stride) | (volume >> stride);
        bank &= ~volume;
    }

    template<class Visitor>
    static bool visit(const std::bitset<2048>& mask, Site p, Visitor callback) {
        for (unsigned i = 0; i < mask.size(); ++i) if (mask[i]) {
            const auto level = static_cast<int>(i % 8) - 4;
            if (!callback(shift(p, i / 128, level, i / 8 % 16), level)) return false;
        }
        return true;
    }
};

Action lake(const Compiler& c, const Json& data) {
    fields(data, 2);
    auto filling = c.palette(field(data, "fluid")), rim = c.palette(field(data, "barrier"));
    if (!c.plan.ground)
        for (std::size_t i = 0; i < c.plan.materials.slots.size(); ++i)
            if (filling.values[i] && c.plan.materials[i].name == "water")
                unsupported("a water lake requires a terrain profile");
    const auto air = c.block("minecraft:cave_air"), ice = c.block("minecraft:ice");
    auto protect = protected_cells(c);
    auto fixed = targets(c, "minecraft:lava_pool_stone_cannot_replace", {});
    const bool defaults = !c.packs.tag("block", "minecraft:lava_pool_stone_cannot_replace");
    return [filling = std::move(filling), rim = std::move(rim), air, ice, protect = std::move(protect),
            fixed = std::move(fixed), defaults](Window& view, Site p, Stream& rng) {
        if (p.y <= view.plan.shape.min_y + 4) return false;
        const Basin lake(rng);
        const auto fluid = filling(rng, p);
        if (!Basin::visit(lake.bank, p, [&](Site q, int level) {
            const auto& before = view.at(q);
            return level >= 0 ? !before.fluid() : before.solid || view.get(q) == fluid;
        })) return false;
        Basin::visit(lake.volume, p, [&](Site q, int level) {
            if (!protect.contains(view.at(q).name)) view.put(q, level < 0 ? fluid : air);
            return true;
        });
        const auto barrier = rim(rng, p);
        if (!view.plan.materials[barrier].air) {
            Basin::visit(lake.bank, p, [&](Site q, int level) {
                if (level >= 0 && !rng.below(2)) return true;
                const auto& m = view.at(q);
                if (!m.solid || fixed.contains(m.name)) return true;
                if (defaults && (protect.contains(m.name) || m.leaves || m.name.ends_with("_log") ||
                    m.name.ends_with("_wood") || m.name.ends_with("_stem") || m.name.ends_with("_hyphae"))) return true;
                view.put(q, barrier);
                return true;
            });
        }
        if (view.plan.materials[fluid].name == "water") {
            const auto& level = *view.plan.ground;
            for (int x = 0; x < 16; ++x) for (int z = 0; z < 16; ++z) {
                const auto q = shift(p, x, -1, z);
                if (view.at(q).block != gameplay::blocks::water_source() || !view.at(up(q)).air) continue;
                const auto* climate = level.weather(view.plan.biomes.field ?
                    std::string_view(view.plan.biomes.field->palette()[view.biome(q)]) : "minecraft:plains");
                if (climate && climate->cold(q.x, q.y, q.z, level.sea_level())) view.put(q, ice);
            }
        }
        return true;
    };
}
} // namespace

Action Compiler::caves(std::string_view id, const Json& config) const {
    if (id == "minecraft:lake") return lake(*this, config);
    return {};
}
} // namespace circuit::server::features
