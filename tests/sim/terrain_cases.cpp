// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/terrain.hpp>
#include <circuit/gameplay/flat.hpp>
#include <algorithm>
#include <array>
#include <circuit/gameplay/block_registry.hpp>
#include <span>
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

CIRCUIT_TEST("level surfaces planted as spatial terrain agree with the seeded flat grove across a region seam") {
    for (auto game : releases) {
        const auto& b = **BundleRegistry::select_for_replay(game, portal_rules);
        const std::array materials{std::string("minecraft:dirt")};
        const auto soil = expand_flat_layers(b, std::array{FlatLayer{"minecraft:dirt", 1}}).value().front();
        for (int variant = 0; variant < 16; ++variant) {
            FlatTree tree{"minecraft:oak_log", "minecraft:birch_leaves", 4, 2, 3, 11, 0,
                          (variant & 1) != 0 || variant >= 8, (variant & 2) != 0,
                          variant < 8 && (variant & 4) ? 3 : 0, variant < 8 ? 1 : (variant & 1) ? 7 : 0};
            if (variant >= 12) tree.choices = {{0, 2}, {tree.attempts, 3}, {0, 1}};
            const auto grove = FlatGrove::compile(b, std::array{FlatLayer{"minecraft:dirt", 4}}, tree, 41).value();
            const auto original = Source::create(b, 41, materials, [](ChunkPos) {
                Source::Cells cells(volume);
                std::fill_n(cells.begin(), 1024, 1);
                return cells;
            }).value();
            const auto source = Source::with_trees(b, original, tree).value();
            require(source->matches(b, 41) && !Source::with_trees(b, source, tree), "one feature layer per source");
            for (ChunkPos pos : std::array<ChunkPos, 5>{{{255, -1}, {256, -1}, {-2, 0}, {-1, 0}, {256, 3}}}) {
                const auto cells = source->column(pos);
                const auto palette = source->palette();
                const auto flat = grove.column(pos);
                require(cells.size() == volume && std::ranges::count_if(cells, [](auto i) { return i != 0; }) ==
                        static_cast<std::ptrdiff_t>(1024 + flat.size()), "no extra canopy cells");
                for (int i = 0; i < 1024; ++i) require(palette[cells[i]] == soil, "the floor is unchanged");
                for (const auto& [p, state] : flat)
                    require(palette[cells[(p.y + 64) * 256 + p.z * 16 + p.x]] == state, "same logs, crown and distances");
            }
        }
    }
}

CIRCUIT_TEST("tree ownership depends on undisturbed terrain including height and clearance across the boundary") {
    for (auto game : releases) {
        const auto& b = **BundleRegistry::select_for_replay(game, portal_rules);
        constexpr auto log = [](const auto& bundle) {
            const auto oak = registry::find_block(bundle.schema.content_release, "oak_log").value();
            const std::array fields{registry::Property{"axis", "y"}};
            return BlockState::registered(registry::state_of(oak, fields).value());
        };
        const auto trunk = log(b);
        const auto dirt = expand_flat_layers(b, std::array{FlatLayer{"minecraft:dirt", 1}}).value().front();
        const FlatTree tree{"minecraft:oak_log", "minecraft:oak_leaves", 5, 2, 3};
        const auto planted = [&](int shift) {
            const std::array materials{std::string("minecraft:stone")};
            const auto original = Source::create(b, 41, materials, [shift](ChunkPos pos) {
                Source::Cells cells(volume);
                const int top = pos.x >= 0 ? 65 : 65 + shift;
                std::fill_n(cells.begin(), top * 256, 1);
                return cells;
            }).value();
            return Source::with_trees(b, original, tree).value();
        };
        const auto west = ChunkPos{-1, 0}, east = ChunkPos{0, 0};
        const auto forward = planted(1), backward = planted(1);
        const auto a = forward->column(west);
        const auto c = forward->column(east);
        const auto d = backward->column(east);
        const auto e = backward->column(west);
        require(a == e && c == d && a == planted(1)->column(west), "identical after reversal and restart");
        const auto palette = forward->palette();
        require(palette[c[64 * 256]] == dirt && palette[c[65 * 256]] == trunk &&
                palette[a[65 * 256]] == dirt && palette[a[66 * 256]] == trunk, "force dirt and start above local ground");
        require(a[70 * 256 + 15] != 0, "a leaf from an unloaded eastern trunk");
        const auto cliff = planted(2);
        const auto lower = cliff->column(east);
        require(cliff->palette()[lower[64 * 256]] == blocks::stone() && !lower[65 * 256],
                "obstruction past the first row prevents planting without changing soil");
        const auto edge = circuit::contracts::world_border / 16;
        require(forward->column({edge - 1, edge - 1}).size() == volume &&
                forward->column({-edge, -edge}).size() == volume, "bound terrain reads at both world corners");
    }
}

CIRCUIT_TEST("spatial trees accept source fluids but reject invalid providers and inaccessible roots") {
    for (auto game : releases) {
        const auto& b = **BundleRegistry::select_for_replay(game, portal_rules);
        const auto& old = **BundleRegistry::select_for_replay(game, player_rules);
        const FlatTree tree{"minecraft:oak_log", "minecraft:oak_leaves", 4, 2, 3, 3, 2, true};
        const auto sampler = [](ChunkPos p) { return Source::Cells(volume, p.z < 0 ? 1 : 0); };
        const auto source = [&](const char* material) {
            return Source::create(b, 1, std::array{std::string(material)}, sampler).value();
        };
        require(!Source::with_trees(b, {}, tree) && !Source::with_trees(old, source("minecraft:dirt"), tree),
                "a ground source and v15 are required");
        for (auto fluid : {"minecraft:lava", "minecraft:water"}) {
            const auto wet = Source::with_trees(b, source(fluid), tree).value();
            require(wet->column({0, -1}) == sampler({0, -1}) && wet->column({}) == sampler({}),
                    "a full column of source fluid or an empty neighbor has no room for a root");
        }
        auto invalid = tree;
        invalid.log = "minecraft:glass";
        require(!Source::with_trees(b, source("minecraft:stone"), invalid), "invalid trunk type");
        const auto planted = Source::with_trees(b, source("minecraft:stone"), tree).value();
        require(planted->column({0, -1}) == sampler({0, -1}) && planted->column({}) == sampler({}),
                "no tree on a full-height surface or in the void");
    }
}

CIRCUIT_TEST("a woodland mask affects the root and leaves its crown visible in unplanted neighbours") {
    for (auto game : releases) {
        const auto& b = **BundleRegistry::select_for_replay(game, portal_rules);
        const FlatTree tree{"minecraft:oak_log", "minecraft:oak_leaves", 5, 2, 3};
        const std::array materials{std::string("minecraft:stone")};
        const auto original = Source::create(b, 41, materials, [](ChunkPos pos) {
            Source::Cells cells(volume);
            std::fill_n(cells.begin(), 65 * 256, 1);
            if (pos == ChunkPos{0, 0}) {
                cells[65 * 256 + 1] = 1;
                cells[volume - 1] = 1;
            }
            return cells;
        }).value();
        const auto forest = [&] {
            return Source::with_trees(b, original, tree, [](ChunkPos pos, std::span<const std::uint16_t, 256> at) {
                std::bitset<256> allowed;
                if (pos == ChunkPos{0, 0}) {
                    require(at[0] == 65 && at[1] == 66 && at[255] == 0, "heightmap reads the unplanted surface");
                    allowed.set(0);
                }
                return allowed;
            }).value();
        };
        const auto later = forest(), sooner = forest();
        const auto west = later->column({-1, 0});
        const auto east = sooner->column({0, 0});
        require(west != original->column({-1, 0}) && west[65 * 256] == 0 && east[65 * 256] != 0 &&
                later->column({0, 0}) == east && sooner->column({-1, 0}) == west, "stable clip and no western trunk");
        require(sooner->column({0, -1}) != original->column({0, -1}) &&
                later->column({1, 0}) == original->column({1, 0}), "only the nearest neighbours contain leaves");
    }
}

CIRCUIT_TEST("woodland source fluid seams agree in all four-column admission orders after cache eviction") {
    constexpr std::array<ChunkPos, 4> columns{{{-33, 31}, {-32, 31}, {-33, 32}, {-32, 32}}};
    for (const auto version : releases) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto forest = [&] {
            const std::array materials{std::string("minecraft:stone"), std::string("minecraft:water")};
            auto ground = Source::create(bundle, 41, materials, [](ChunkPos p) {
                Source::Cells cells(volume);
                for (int i = 0; i < 256; ++i) {
                    const auto wet = (i % 16 + p.x + i / 16 - p.z) % 5 == 0;
                    cells[(wet ? 66 : 67) * 256 + i] = 1;
                    if (wet) cells[67 * 256 + i] = 2;
                }
                return cells;
            }).value();
            FlatTree tree{"minecraft:birch_log", "minecraft:oak_leaves", 5, 2, 3, 2, 3, true, true, 0, 5};
            return Source::with_trees(bundle, ground, tree, {}, 1).value();
        };
        std::array<Source::Cells, 4> expected;
        std::array<int, 4> order{0, 1, 2, 3};
        std::size_t vegetation = 0;
        for (const auto i : order) {
            expected[i] = forest()->column(columns[i]);
            for (auto cell : std::span(expected[i]).subspan(68 * 256))
                vegetation += cell != 0;
        }
        require(vegetation > 0, "the comparison includes a planted canopy");
        do {
            const auto source = forest();
            for (const auto i : order)
                require(source->column(columns[i]) == expected[i], "the first neighbor cannot choose a crown");
            // Refill all 16 slots from another region before the second visit.
            for (int z = 0; z < 4; ++z)
                for (int x = 0; x < 4; ++x) (void)source->column({100 + x, 100 + z});
            for (auto i = order.rbegin(); i != order.rend(); ++i)
                require(source->column(columns[*i]) == expected[*i], "regeneration needs no previous neighbor");
        } while (std::ranges::next_permutation(order).found);
    }
}

CIRCUIT_TEST("woodland water depth sees the previous crown without moving the original rooting height") {
    // The last of five attempts in this stream lands over three source
    // blocks, beside a trunk planted during the second attempt.
    constexpr ChunkPos source{254, 3}, across{254, 4};
    constexpr int index = 15 * 16 + 3;
    for (const auto version : releases) {
        const auto& b = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto dirt = expand_flat_layers(b, std::array{FlatLayer{"minecraft:dirt", 1}}).value().front();
        const std::array materials{std::string("minecraft:stone"), std::string("minecraft:water")};
        const auto ground = Source::create(b, 41, materials, [](ChunkPos pos) {
            Source::Cells cells(volume);
            for (int i = 0; i < 256; ++i) {
                const auto floor = pos == ChunkPos{254, 3} && i == index ? 124 : 125;
                cells[(floor + 64) * 256 + i] = 1;
                for (int y = floor + 1; y <= 127; ++y) cells[(y + 64) * 256 + i] = 2;
            }
            return cells;
        }).value();
        const FlatTree tree{"minecraft:birch_log", "minecraft:oak_leaves", 5, 2, 3, 3, 2, true, false, 0, 5};
        for (bool ocean_floor : {false, true}) {
            const auto grow = [&] { return Source::with_trees(b, ground, tree, {}, 2, ocean_floor).value(); };
            const auto first = grow();
            const auto home = first->column(source);
            const auto neighbor = first->column(across);
            const auto root = ((ocean_floor ? 124 : 127) + 64) * 256 + index;
            require(first->palette()[home[root]] == dirt, "the crown admits the fifth tree at the original height");
            const auto second = grow();
            require(second->column(across) == neighbor && second->column(source) == home,
                    "the crown also reaches its neighbor when loaded in reverse");
            const auto alone = Source::with_trees(b, ground, tree,
                [](ChunkPos pos, std::span<const std::uint16_t, 256>) {
                    std::bitset<256> sites;
                    if (pos == ChunkPos{254, 3}) sites.set(index);
                    return sites;
                }, 2, ocean_floor).value();
            require(alone->column(source)[root] == ground->column(source)[root], "uncovered water is still too deep");
        }
    }
}
} // namespace
