// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/terrain.hpp>
#include <array>
#include <stdexcept>

namespace {
using namespace circuit::test;
using circuit::gameplay::BiomeField;
using circuit::gameplay::Terrain;

CIRCUIT_TEST("terrain binds the biome palette, sample shape, seed and release as one source") {
    const auto& older = **BundleRegistry::select_for_simulation("java-1.21.4");
    const auto& newer = **BundleRegistry::select_for_simulation("java-1.21.8");
    std::array names{std::string("minecraft:plains"), std::string("minecraft:desert")};
    const auto field = BiomeField::create(older, UINT64_MAX, names, [](ChunkPos pos) {
        BiomeField::Cells cells(24 * 64);
        cells.front() = pos.z < 0 ? 1 : 0;
        cells.back() = pos.x < 0 ? 1 : 0;
        return cells;
    }).value();
    names[0] = "minecraft:forest";
    require(field->palette()[0] == "minecraft:plains" && field->palette()[1] == "minecraft:desert",
            "the field owns its palette");
    const std::array blocks{std::string("minecraft:stone")};
    const auto sample = [](ChunkPos) { return Terrain::Cells(384 * 256); };
    require(!Terrain::create(older, 7, blocks, sample, field) && !Terrain::create(newer, UINT64_MAX, blocks, sample, field),
            "refuse cross-world and cross-version biome sources");
    require(!Terrain::create(older, 7, blocks, sample).value()->biomes(), "old sources stay implicit");
    const auto source = Terrain::create(older, UINT64_MAX, blocks, sample, field).value();
    auto cells = source->biomes()->column({-1, 0});
    require(cells.size() == 1536 && cells.front() == 0 && cells.back() == 1, "bottom and top section order");
    cells.back() = 0;
    require(field->column({0, -1}).front() == 1 && field->column({-1, 0}).back() == 1,
            "reading another column cannot modify the result");
}

CIRCUIT_TEST("biome fields refuse malformed palettes, invalid samples and out of bounds requests") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        const std::array names{std::string("minecraft:plains")};
        const auto sample = [](ChunkPos) { return BiomeField::Cells(1536); };
        require(!BiomeField::create(bundle, 0, names, {}) && !BiomeField::create(bundle, 0, {}, sample),
                "require both a sample function and a palette");
        for (const char* bad : {"minecraft:plains", "plains", "minecraft:", "minecraft:Forest", "minecraft:../test"}) {
            const std::array invalid{names[0], std::string(bad)};
            require(!BiomeField::create(bundle, 0, invalid, sample), "reject duplicate or noncanonical name");
        }
        const auto field = BiomeField::create(bundle, 0, names, [](ChunkPos p) {
            if (p.z != 0) throw std::logic_error("the invalid coordinate reached the sampler");
            if (p.x == 0) return BiomeField::Cells{};
            if (p.x == 1) return BiomeField::Cells(1535);
            if (p.x == 2) return BiomeField::Cells(1537);
            return BiomeField::Cells(1536, 1);
        }).value();
        for (int x = 0; x < 4; ++x) {
            bool rejected{};
            try { (void)field->column({x, 0}); } catch (const std::invalid_argument&) { rejected = true; }
            require(rejected, "all 64 biome cells per section must reference a local entry");
        }
        for (int z : {INT32_MIN, INT32_MAX}) {
            bool rejected{};
            try { (void)field->column({0, z}); } catch (const std::out_of_range&) { rejected = true; }
            require(rejected, "reject before evaluating absolute coordinates");
        }
    }
}
} // namespace
