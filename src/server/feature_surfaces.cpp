// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_program.hpp"
#include "density_json.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::server::features {
namespace {
using namespace density_json;
using contracts::Direction;

Action void_platform(const Compiler& c) {
    const auto center = c.block("minecraft:cobblestone");
    const auto stone = c.block("minecraft:stone");
    return [center, stone](Window& view, Site p, Stream&) {
        const auto base = contracts::chunk_origin(contracts::chunk_of(p), p.y + 3);
        for (int z = std::max(-8, base.z); z <= std::min(base.z + 15, 24); ++z)
            for (int x = std::max(-8, base.x); x <= std::min(base.x + 15, 24); ++x)
                view.put({x, base.y, z}, x == 8 && z == 8 ? center : stone);
        return true;
    };
}

Action end_platform(Slot obsidian) {
    // The fixed position is the feet of the arriving player. Initial
    // terrain never drops items or emits the later portal arrival effects.
    return [obsidian](Window& view, Site p, Stream&) {
        for (int z = -2; z <= 2; ++z) for (int x = -2; x <= 2; ++x) {
            view.put({p.x + x, p.y - 1, p.z + z}, obsidian);
            for (int y = 0; y < 3; ++y) view.put({p.x + x, p.y + y, p.z + z}, 0);
        }
        return true;
    };
}

Action island(Slot end_stone) {
    return [end_stone](Window& view, Site p, Stream& random) {
        float radius = static_cast<float>(4 + random.below(3));
        while (radius > .5f) {
            const int edge = static_cast<int>(std::ceil(radius));
            for (int z = -edge; z <= edge; ++z) for (int x = -edge; x <= edge; ++x)
                if (x * x + z * z <= (radius + 1.f) * (radius + 1.f))
                    view.put({p.x + x, p.y, p.z + z}, end_stone);
            --p.y;
            radius -= .5f + random.below(2);
        }
        return true;
    };
}

bool snow_support(const Material& block) {
    if (block.name == "ice" || block.name == "packed_ice" || block.name == "barrier") return false;
    if (block.name == "honey_block" || block.name == "soul_sand" || block.name == "mud") return true;
    return gameplay::registry::face_covered(block.raw, Direction::up);
}

Action frozen(const Compiler& c) {
    const auto snow = c.block("minecraft:snow");
    const auto ice = c.block("minecraft:ice");
    std::array<Slot, Terrain::material_limit> cover{};
    auto& materials = c.plan.materials;
    const auto end = materials.states.size();
    for (std::size_t i = 0; i < end; ++i) {
        const auto name = materials[i].name;
        if (name == "grass_block" || name == "podzol" || name == "mycelium")
            cover[i] = materials.alter(i, "snowy", "true");
    }
    return [ice, snow, cover](Window& view, Site origin, Stream&) {
        const auto& level = *view.plan.ground;
        for (int x = 0; x < 16; ++x) for (int z = 0; z < 16; ++z) {
            Site p{origin.x + x, 0, origin.z + z};
            p.y = view.top(p, Surface::motion);
            const auto below = p.relative(Direction::down);
            if (!view.inside(below)) continue;
            const auto* climate = level.weather(view.plan.biomes.field ?
                std::string_view(view.plan.biomes.field->palette()[view.biome(p)]) : "minecraft:plains");
            if (!climate) continue;
            if (view.at(below).block == gameplay::blocks::water_source() &&
                climate->cold(p.x, below.y, p.z, level.sea_level())) view.put(below, ice);
            if (!view.inside(p) || !climate->cold(p.x, p.y, p.z, level.sea_level()) ||
                !view.at(p).air || !snow_support(view.at(below))) continue;
            view.put(p, snow);
            if (auto next = cover[view.get(below)]) view.put(below, next);
        }
        return true;
    };
}

Action blue_ice(Slot blue) {
    return [blue](Window& view, Site p, Stream& random) {
        if (p.y > view.plan.ground->sea_level() - 1 ||
            (view.at(p).name != "water" && view.at(p.relative(Direction::down)).name != "water")) return false;
        const bool beside = std::ranges::any_of(contracts::all_directions, [&](Direction d) {
            return d != Direction::down && view.at(p.relative(d)).name == "packed_ice";
        });
        if (!beside) return false;
        view.put(p, blue);
        for (int i = 0; i < 200; ++i) {
            const int upper = random.below(5);
            const int dy = upper - random.below(6);
            const int width = dy < 2 ? 3 + dy / 2 : 3;
            if (width < 1) continue;
            const Site q{p.x + random.difference(width - 1), p.y + dy, p.z + random.difference(width - 1)};
            const auto& before = view.at(q);
            if (!before.air && before.name != "water" && before.name != "packed_ice" && before.name != "ice") continue;
            for (auto dir : contracts::all_directions) {
                if (view.get(q.relative(dir)) != blue) continue;
                view.put(q, blue);
                break;
            }
        }
        return true;
    };
}

Action spire(Slot ice) {
    return [ice](Window& view, Site p, Stream& random) {
        const int min_y = view.plan.shape.min_y;
        while (p.y > min_y + 2 && view.at(p).air) --p.y;
        if (view.at(p).name != "snow_block") return false;
        p.y += random.below(4);
        const int h = random.below(4) + 7;
        const int r = h / 4 + random.below(2);
        if (r > 1 && !random.below(60)) p.y += 10 + random.below(30);
        const auto replaceable = [&](Site q, bool root) {
            const auto& m = view.at(q);
            return m.air || m.name == "dirt" || m.name == "grass_block" || m.name == "snow_block" ||
                   m.name == "ice" || (root && m.name == "packed_ice");
        };
        for (int y = 0; y < h; ++y) {
            const float radius = (1.f - static_cast<float>(y) / h) * r;
            const int w = static_cast<int>(std::ceil(radius));
            for (int x = -w; x <= w; ++x) for (int z = -w; z <= w; ++z) {
                const auto dx = std::abs(x) - .25f, dz = std::abs(z) - .25f;
                if ((x || z) && dx * dx + dz * dz > radius * radius) continue;
                if ((std::abs(x) == w || std::abs(z) == w) && random.unit() > .75f) continue;
                const Site above{p.x + x, p.y + y, p.z + z};
                const Site below{p.x + x, p.y - y, p.z + z};
                if (replaceable(above, false)) view.put(above, ice);
                if (y && w > 1 && replaceable(below, false)) view.put(below, ice);
            }
        }
        const int width = std::clamp(r - 1, 0, 1);
        for (int x = -width; x <= width; ++x) for (int z = -width; z <= width; ++z) {
            Site root{p.x + x, p.y - 1, p.z + z};
            int length = std::abs(x) == 1 && std::abs(z) == 1 ? random.below(5) : 50;
            while (root.y > std::max(min_y, 50) && replaceable(root, true)) {
                view.put(root, ice);
                --root.y;
                if (--length <= 0) {
                    root.y -= random.below(5) + 1;
                    length = random.below(5);
                }
            }
        }
        return true;
    };
}
} // namespace

Action Compiler::surfaces(std::string_view id, const Json& config) const {
    if (!config.members().empty()) return {};
    if (id == "minecraft:void_start_platform") return void_platform(*this);
    if (id == "minecraft:end_platform") return end_platform(block("minecraft:obsidian"));
    if (id == "minecraft:end_island") return island(block("minecraft:end_stone"));
    if (id == "minecraft:freeze_top_layer") return frozen(*this);
    if (id == "minecraft:blue_ice") return blue_ice(block("minecraft:blue_ice"));
    if (id == "minecraft:ice_spike") return spire(block("minecraft:packed_ice"));
    return {};
}

} // namespace circuit::server::features
