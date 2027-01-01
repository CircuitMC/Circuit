// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/gameplay/spawn_ground.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/rng.hpp>
#include <format>
#include <set>

namespace {
using namespace circuit::test;
namespace ground = circuit::gameplay::detail::spawn_ground;

// The layouts and results of tools/probe/topics/travel/landing on both
// official servers. Stone lies below y 64 and the world spawn is 0 64 0.
struct Yard {
    const VersionBundle& bundle;
    std::map<int, BlockState> layers; // below 64 stone and above 63 air, unless it is here
    std::map<BlockPos, BlockState> cells;
    Rng random{5};

    std::optional<BlockState> operator()(BlockPos p) const {
        if (const auto it = cells.find(p); it != cells.end()) return it->second;
        if (const auto it = layers.find(p.y); it != layers.end()) return it->second;
        return p.y < 64 ? blocks::stone() : blocks::air();
    }
    Vec3 land(int radius, const BorderEdges& border = {}, BlockPos home = {0, 64, 0}) {
        return ground::landing(bundle.world, bundle.schema.content_release, home, radius, border, *this,
                               [&](std::uint32_t n) { return random.bounded(n); });
    }
};

Yard yard(const char* release) { return {**BundleRegistry::select_for_replay(release, portal_rules), {}, {}}; }

CIRCUIT_TEST("new bodies stand on full ground anywhere in the radius") {
    struct Row { const char* name; int y; BlockState block; int feet; };
    for (const auto* release : {"java-1.21.4", "java-1.21.8"})
        for (const auto& [name, y, block, feet] : {Row{"plain", 64, blocks::air(), 64}, {"grass", 64, registry_block("short_grass"), 64},
                                                   {"glass roof", 90, registry_block("glass"), 91}, {"ice", 64, registry_block("ice"), 65},
                                                   {"leaves", 64, registry_block("oak_leaves"), 65}, {"powder snow", 64, registry_block("powder_snow"), 64},
                                                   {"barrier roof", 90, registry_block("barrier"), 91}, {"magma", 63, registry_block("magma_block"), 64}}) {
            auto world = yard(release);
            world.layers[y] = block;
            std::set<std::pair<double, double>> seen;
            for (int i = 0; i < 400; ++i) {
                const auto at = world.land(2);
                require(at.y == feet, std::format("{} on {}: {}", name, release, at.y));
                seen.emplace(at.x, at.z);
            }
            require(seen.size() == 25 && seen.contains({-1.5, 2.5}) && seen.contains({2.5, -1.5}), "every column is reached");
        }
}

CIRCUIT_TEST("new bodies avoid fluids and blocks without a full top, or stay at the spawn") {
    struct Row { const char* name; BlockState block; int feet; };
    for (const auto* release : {"java-1.21.4", "java-1.21.8"}) {
        for (const auto& [name, block, feet] : {Row{"sea", BlockState::of(BlockType::water), 64}, {"lava", registry_block("lava"), 64},
                                                {"slabs", registry_block("stone_slab", {{"type", "bottom"}}), 65},
                                                {"wet slabs", registry_block("stone_slab", {{"type", "bottom"}, {"waterlogged", "true"}}), 65},
                                                {"carpet", registry_block("white_carpet"), 65}, {"fences", registry_block("oak_fence"), 66}}) {
            for (const int radius : {0, 10}) {
                auto world = yard(release);
                world.layers[64] = block;
                require(world.land(radius) == Vec3{.5, double(feet), .5}, std::format("only {} at radius {} on {}", name, radius, release));
                world.cells[{7, 64, -6}] = blocks::stone();
                if (radius)
                    for (int i = 0; i < 20; ++i) require(world.land(radius) == Vec3{7.5, 65, -5.5}, std::format("one column among {}", name));
            }
        }
    }
}

CIRCUIT_TEST("without a radius a new body stands on the surface of the spawn column") {
    auto world = yard("java-1.21.8");
    world.cells[{0, 66, 0}] = blocks::stone();
    require(world.land(0) == Vec3{.5, 67, .5}, "above a cave");
    auto high = yard("java-1.21.8");
    require(high.land(0, {}, {0, 90, 0}) == Vec3{.5, 64, .5}, "below a spawn in the air");
}

CIRCUIT_TEST("the world border cuts the radius to its distance from the spawn") {
    // Recorded with a radius of 10 and a spawn at x. `worldborder center 0 0` means 0.5.
    struct Row { double middle, half; int x, reach; };
    for (const auto& [middle, half, x, reach] : {Row{.5, 7, 0, 6}, {.5, 128, 120, 8}, {.5, 128, 0, 10}, {.5, 1.5, 0, 1}, {.5, 4, 0, 3},
                                                 {3.5, 4, 0, 1}, {.5, 15, 0, 10}, {40.5, 5, 40, 4}}) {
        auto world = yard("java-1.21.4");
        double low = 1e9, high = -1e9;
        for (int i = 0; i < 2000; ++i) {
            const auto at = world.land(10, {middle - half, .5 - half, middle + half, .5 + half}, {x, 64, 0});
            low = std::min(low, at.x), high = std::max(high, at.x);
        }
        require(low == x - reach + .5 && high == x + reach + .5, std::format("{} to {}", low, high));
    }
}
} // namespace
