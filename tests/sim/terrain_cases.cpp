// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/terrain.hpp>
#include <circuit/gameplay/flat.hpp>
#include <array>
#include <stdexcept>

namespace {
using namespace circuit::test;
using Source = circuit::gameplay::Terrain;
constexpr auto releases = {"java-1.21.4", "java-1.21.8"};
constexpr std::size_t volume = 384 * 256;

CIRCUIT_TEST("an overworld terrain source resolves an ordered immutable palette for one release and seed") {
    const auto& older = **BundleRegistry::select_for_simulation("java-1.21.4");
    const auto& newer = **BundleRegistry::select_for_simulation("java-1.21.8");
    std::array names{std::string("minecraft:glass"), std::string("minecraft:stone")};
    const auto source = Source::create(older, UINT64_MAX, names, [](ChunkPos pos) {
        Source::Cells values(volume);
        values.front() = pos.x < 0 ? 1 : 2;
        values.back() = 2;
        return values;
    }).value();
    names[0] = "minecraft:obsidian";
    require(source->matches(older, UINT64_MAX) && !source->matches(newer, UINT64_MAX) &&
            !source->matches(older, 0), "world identity");
    const auto palette = source->palette();
    require(palette.size() == 3 && palette[0].is_air() &&
            palette[source->column({-1, 0}).front()] == blocks::glass() &&
            palette[source->column({0, 0}).back()] == blocks::stone(), "palette values and order");
    for (ChunkPos pos : std::array<ChunkPos, 3>{{{INT32_MIN, 0}, {0, INT32_MAX}, {1'875'000, 0}}}) {
        bool failed{};
        try { (void)source->column(pos); } catch (const std::out_of_range&) { failed = true; }
        require(failed, "the sampler must not see an out-of-range column");
    }
}

CIRCUIT_TEST("terrain columns reject incomplete output, unresolved slots and placement-dependent materials") {
    for (auto game : releases) {
        const auto& b = **BundleRegistry::select_for_simulation(game);
        const std::array solid{std::string("minecraft:stone")};
        const auto empty = [](ChunkPos) { return Source::Cells{}; };
        require(!Source::create(b, 0, {}, empty) && !Source::create(b, 0, solid, {}), "empty definition");
        for (auto name : {"minecraft:stone", "minecraft:sand", "minecraft:air", "minecraft:chest", "lab:missing"}) {
            const std::array pair{solid[0], std::string(name)};
            require(!Source::create(b, 0, pair, empty), "repeated or unsupported material");
        }
        for (auto count : {volume, volume - 1, volume + 1, std::size_t{0}}) {
            const auto src = Source::create(b, 4, solid, [count](ChunkPos) {
                Source::Cells result(count);
                if (count == volume) result[99] = 2;
                return result;
            }).value();
            bool refused{};
            try { (void)src->column({0, 0}); } catch (const std::invalid_argument&) { refused = true; }
            require(refused, "invalid cells");
        }
    }
}

CIRCUIT_TEST("noise terrain can restore source fluids without accepting flowing levels or fluid flat layers") {
    for (auto game : releases) {
        const auto& b = **BundleRegistry::select_for_simulation(game);
        const std::array names{std::string("minecraft:stone"), std::string("minecraft:water"), std::string("minecraft:lava")};
        const auto columns = [](ChunkPos) { return Source::Cells(volume, 2); };
        const auto result = Source::create(b, 31, names, columns).value();
        const auto palette = result->palette();
        require(palette.size() == 4 && palette[2] == circuit::gameplay::blocks::water_source() &&
                circuit::gameplay::is_lava_source(palette[3]), "only full sources");
        for (auto name : {names[1], names[2]}) {
            const std::array layer{circuit::gameplay::FlatLayer{name, 1}};
            require(!circuit::gameplay::expand_flat_layers(b, layer), "do not relax the flat generator");
            const std::array duplicate{name, name};
            const std::array flowing{name + "[level=1]"};
            require(!Source::create(b, 0, duplicate, columns) && !Source::create(b, 0, flowing, columns),
                    "reject duplicate entries and flow variants");
        }
    }
}
} // namespace
