// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/gameplay/tree_selector.hpp>
#include "../support/scenario.hpp"
#include <circuit/gameplay/packed_column.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <circuit/gameplay/flat.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <thread>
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

CIRCUIT_TEST("monster spawning retains a custom sea level through tree and aquifer decoration") {
    for (auto release : releases) {
        const auto& b = **BundleRegistry::select_for_replay(release, portal_rules);
        const std::array names{std::string("minecraft:dirt"), std::string("minecraft:water"), std::string("minecraft:lava")};
        const auto cells = [](ChunkPos) { return Source::Cells(volume); };
        require(Source::create(b, 41, names, cells).value()->sea_level() == -63, "flat fallback");
        for (auto sea : {-64, -31, 35, 63, 320}) {
            const auto ground = Source::create(b, 41, names, cells, {}, sea).value();
            const auto wood = Source::with_trees(b, ground, {"minecraft:birch_log", "minecraft:oak_leaves", 5, 2, 3}).value();
            const auto wet = Source::with_fluid_contacts(wood, [](ChunkPos) { return [](BlockPos) { return false; }; }).value();
            require(ground->sea_level() == sea && wood->sea_level() == sea && wet->sea_level() == sea &&
                    ground != wood && wood != wet, "both decorations keep the generator setting");
        }
        require(!Source::create(b, 41, names, cells, {}, -65) && !Source::create(b, 41, names, cells, {}, 321),
                "reject sea level outside the density preset bounds");
    }
}

CIRCUIT_TEST("initial spawn search chunks survive forest, fluid and cache decoration") {
    for (auto release : releases) {
        const auto& current = **BundleRegistry::select_for_replay(release, portal_rules);
        const auto& legacy = **BundleRegistry::select_for_replay(release, player_rules);
        const std::array names{std::string("minecraft:dirt"), std::string("minecraft:water"), std::string("minecraft:lava")};
        const auto cells = [](ChunkPos) { return Source::Cells(volume); };
        const auto ground = [&](const auto& bundle, ChunkPos pos) {
            return Source::create(bundle, 41, names, cells, {}, 63, Source::Materials::layered, {}, {}, pos);
        };
        require(!Source::create(current, 41, names, cells).value()->initial_spawn_chunk(), "unspecified origin");
        constexpr auto edge = world_border / 16;
        for (ChunkPos pos : {ChunkPos{}, ChunkPos{-124,5}, ChunkPos{-edge,edge-1}}) {
            const auto base = ground(current, pos).value();
            const auto wood = Source::with_trees(current, base, {"minecraft:birch_log", "minecraft:oak_leaves", 5, 2, 3}).value();
            const auto wet = Source::with_fluid_contacts(wood, [](ChunkPos) { return [](BlockPos) { return false; }; }).value();
            const auto cached = Source::cache_columns(wet);
            require(cached->initial_spawn_chunk() == pos && !ground(legacy, pos), "v15 preserves both signs and zero");
        }
        require(!ground(current, {edge, 0}) && !ground(current, {0, -edge - 1}), "check bounds before multiplying");
    }
}

CIRCUIT_TEST("terrain cache reuses only complete immutable planes and evicts by recent use") {
    for (auto game : releases) {
        const auto& bundle = **BundleRegistry::select_for_simulation(game);
        const std::array names{std::string("minecraft:glass"), std::string("minecraft:stone")};
        unsigned calls{};
        const auto sample = [&](ChunkPos pos) {
            ++calls;
            Source::Cells cells(volume);
            cells[pos.x & 255] = 2;
            std::fill_n(cells.begin() + 256, 256, 1);
            cells[volume - 1] = 1;
            return cells;
        };
        const auto base = Source::create(bundle, 41, names, sample, {}, 48).value();
        const auto field = Source::cache_columns(base, 2400);
        require(field->sea_level() == 48 && field->matches(bundle, 41) &&
                Source::cache_columns(field, 2400) == field, "retain terrain identity");
        const auto a = field->column({-1, 0});
        auto b = field->column({0, 0});
        require(a != b && a[255] == 2 && a[256] == 1 && a[511] == 1 && a.back() == 1, "mixed ends and solid layer");
        std::ranges::fill(b, 2);
        require(field->column({0, 0}).front() == 2 && field->column({0, 0}).back() == 1 &&
                field->column({-1, 0}) == a && calls == 2, "fresh copies without resampling");
        (void)field->column({1, 0});
        require(field->column({-1, 0}) == a && calls == 3, "recently read column retained");
        (void)field->column({0, 0});
        require(calls == 4, "the third column evicted the older entry");
        const auto direct = Source::cache_columns(field, 0);
        require(direct->column({-1, 0}) == a && direct->column({-1, 0}) == a && calls == 6, "explicitly uncached");
        const auto tiny = Source::cache_columns(field, 1);
        require(tiny->column({-1, 0}) == a && tiny->column({-1, 0}) == a && calls == 8, "oversize entries bypass reuse");
        require(field->column({-1, 0}) == a && calls == 8, "another policy cannot clear this cache");
    }
}

CIRCUIT_TEST("terrain cache rejects invalid samples and isolates sources with the same seed") {
    for (auto game : releases) {
        const auto& bundle = **BundleRegistry::select_for_simulation(game);
        const std::array names{std::string("minecraft:stone")};
        int calls{};
        const auto broken = Source::cache_columns(Source::create(bundle, 1, names, [&](ChunkPos pos) {
            ++calls;
            return pos.x ? Source::Cells(volume - 1) : Source::Cells(volume, 2);
        }).value());
        for (int i : {0, 1, 0, 1}) {
            bool caught{};
            try { (void)broken->column({i, 0}); }
            catch (const std::invalid_argument&) { caught = true; }
            require(caught, "validation precedes publication");
        }
        require(calls == 4, "invalid entries never reused");
        const auto constant = [&](std::uint8_t block) {
            return Source::cache_columns(Source::create(bundle, 1, names,
                [=](ChunkPos) { return Source::Cells(volume, block); }).value());
        };
        const auto empty = constant(0);
        const auto solid = constant(1);
        require(empty->column({}).front() == 0 && solid->column({}).front() == 1 &&
                empty->column({}).front() == 0, "independent preset identity");
    }
}

CIRCUIT_TEST("terrain cache preserves the original fluid queue even when a save samples first") {
    for (auto game : releases) {
        const auto& bundle = **BundleRegistry::select_for_simulation(game);
        const std::array names{std::string("minecraft:water"), std::string("minecraft:lava")};
        const auto ground = Source::cache_columns(Source::create(bundle, 9, names, [](ChunkPos pos) {
            Source::Cells cells(volume);
            if (pos == ChunkPos{}) {
                cells[15 + 256] = 1;
                cells[15] = 2;
            }
            return cells;
        }).value());
        const auto before = ground->column({});
        const auto wet = Source::with_fluid_contacts(ground, [](ChunkPos) { return [](BlockPos) { return true; }; }).value();
        Source::FluidUpdates expected;
        const auto cooled = wet->column({}, &expected);
        require(cooled != before && !expected.empty(), "a derived terrain cannot inherit the original result");
        const auto cached = Source::cache_columns(wet);
        require(cached->column({}) == cooled, "save lookup");
        Source::FluidUpdates queue;
        require(cached->column({}, &queue) == cooled && queue == expected, "same first installation");
        queue.clear();
        require(cached->column({}, &queue) == cooled && queue == expected, "queue is an independent copy");
        (void)cached->column({7, 8}, &queue);
        require(queue.empty() && ground->column({}) == before, "no stale queue at a new position or source");
    }
}

CIRCUIT_TEST("terrain cache shares initial data safely between simulation and checkpoint readers") {
    const auto& bundle = **BundleRegistry::select_for_simulation("java-1.21.8");
    const std::array names{std::string("minecraft:glass")};
    const auto field = Source::cache_columns(Source::create(bundle, 73, names, [](ChunkPos pos) {
        Source::Cells cells(volume);
        cells[pos.x + 8] = 1;
        return cells;
    }).value(), 8192);
    std::atomic<bool> ok{true};
    const auto read = [&](int direction) {
        for (int n = 0; n < 32; ++n) {
            const int x = direction * (n % 9);
            auto cells = field->column({x, 0});
            if (cells[x + 8] != 1 || cells.back() != 0) ok = false;
            cells.back() = 1;
        }
    };
    std::jthread other(read, -1);
    read(1);
    other.join();
    require(ok, "shared entries remain unchanged through eviction");
}

CIRCUIT_TEST("tree providers select materials on both sides of a seam without changing the canopy") {
    for (auto game : releases) {
        const auto& b = **BundleRegistry::select_for_replay(game, portal_rules);
        const std::array materials{std::string("minecraft:dirt")};
        const auto base = Source::create(b, 41, materials, [](ChunkPos) {
            Source::Cells cells(volume);
            std::fill_n(cells.begin(), 1024, 1);
            return cells;
        }).value();
        FlatTree tree{"minecraft:mangrove_log", "minecraft:flowering_azalea_leaves", 4, 2, 3, 11, 0};
        const auto placed = Source::with_trees(b, base, tree).value();
        const auto log = registry::find_block(b.schema.content_release, "mangrove_log").value();
        const auto leaf = registry::find_block(b.schema.content_release, "flowering_azalea_leaves").value();
        const std::array axis{registry::Property{"axis", "y"}};
        const std::array fields{registry::Property{"distance", "1"}, registry::Property{"persistent", "false"},
                                registry::Property{"waterlogged", "false"}};
        const auto trunk = BlockState::registered(registry::state_of(log, axis).value());
        const auto crown = BlockState::registered(registry::state_of(leaf, fields).value());
        const auto west = placed->column({255, -1});
        const auto east = placed->column({256, -1});
        const auto palette = placed->palette();
        require(palette[east[4 * 256]] == trunk, "upright log starts at the surface");
        bool joined{};
        for (int y = 4; y < 21; ++y)
            if (palette[east[y * 256]] == trunk && palette[west[y * 256 + 15]] == crown) joined = true;
        require(joined && placed->column({255, -1}) == west, "a neighbor contributes a distance-one leaf");
        tree.log = "minecraft:mangrove_wood";
        require(!Source::with_trees(b, base, tree), "wood with bark on all sides is not a log provider");
        tree.log = "minecraft:oak_log";
        tree.leaves = "example:azalea_leaves";
        require(!Source::with_trees(b, base, tree), "keep namespaces distinct");
    }
}

CIRCUIT_TEST("tree selectors filter the chosen child and join crowns across a coordinate seam") {
    using Selector = circuit::gameplay::TreeSelector;
    using Kind = Selector::Kind;
    for (auto game : releases) {
        const auto& b = **BundleRegistry::select_for_replay(game, portal_rules);
        const std::array materials{std::string("minecraft:stone")};
        const auto base = Source::create(b, 41, materials, [](ChunkPos) {
            Source::Cells cells(volume);
            std::fill_n(cells.begin(), 1024, 1);
            return cells;
        }).value();
        const FlatTree oak{"minecraft:oak_log", "minecraft:oak_leaves", 5, 2, 3};
        const FlatTree birch{"minecraft:birch_log", "minecraft:birch_leaves", 5, 2, 3};
        const auto make = [&](const Selector& selector) {
            return Source::with_trees(b, base, oak, {}, {}, false, {}, &selector);
        };
        Selector filtered{Kind::ordered, {{oak, {true, true}, 1.f}, {birch, {}, 0.f}}};
        require(make(filtered).value()->column({}) == base->column({}), "failed survival never retries the fallback");
        filtered.entries.front().chance = 0.f;
        const auto no_oak = make(filtered).value();
        const auto direct = Source::with_trees(b, base, birch).value();
        const auto a = no_oak->column({});
        const auto v = direct->column({});
        for (std::size_t i = 0; i < v.size(); ++i)
            require(no_oak->palette()[a[i]] == direct->palette()[v[i]], "fallback keeps its independent material");
        const Selector coin{Kind::either, {{oak, {}, 0.f}, {birch, {}, 0.f}}};
        const auto forest = make(coin).value();
        const auto reverse = make(coin).value();
        int transitions{};
        for (int x = -8; x < 8; ++x) {
            const auto west = forest->column({x, -1});
            const auto east = forest->column({x + 1, -1});
            require(reverse->column({x + 1, -1}) == east && reverse->column({x, -1}) == west,
                    "both species are independent of prior loads");
            const auto palette = forest->palette();
            if (palette[west[4 * 256]] == palette[east[4 * 256]]) continue;
            ++transitions;
            const auto neighbor = registry::block_of(palette[east[4 * 256]].registry_state()).value();
            const auto leaf = registry::find_block(b.schema.content_release,
                registry::game_name(neighbor) == "oak_log" ? "oak_leaves" : "birch_leaves").value();
            const std::array props{registry::Property{"distance", "1"}, registry::Property{"persistent", "false"},
                                   registry::Property{"waterlogged", "false"}};
            require(palette[west[8 * 256 + 15]] == BlockState::registered(registry::state_of(leaf, props).value()),
                    "the adjacent chunk contributes a leaf of its own species");
        }
        require(transitions > 0, "the chosen seam exercises both materials");
        Selector bad = filtered;
        bad.entries.back().chance = .5f;
        require(!make(bad), "the fallback has no chance field");
        bad.entries.pop_back();
        bad.kind = Kind::either;
        require(!make(bad), "a boolean selector needs both branches");
        bad.kind = Kind::uniform;
        bad.entries[0].tree.in_square = true;
        require(!make(bad), "a child cannot move the parent's chosen root");
        bad.entries.clear();
        require(!make(bad), "a selector needs at least one tree");
    }
}

CIRCUIT_TEST("terrain keeps dimension samples and cached palettes isolated at identical coordinates") {
    using Field = circuit::gameplay::BiomeField;
    using Ties = circuit::gameplay::ClimateTies;
    for (auto game : releases) {
        const auto& b = **BundleRegistry::select_for_replay(game, portal_rules);
        auto projected = b;
        projected.world = b.shape(DimensionId::the_nether);
        std::array<int, 3> hits{};
        const auto profile = [&](const auto& layout, std::uint64_t seed, std::size_t key) {
            const auto height = static_cast<std::size_t>(layout.world.height);
            const std::array names{std::string("minecraft:plains")};
            const auto field = Field::create(layout, seed, names,
                [height](ChunkPos) { return Field::Cells(4 * height); },
                key == 2 ? Ties::column : Ties::declaration).value();
            const std::array blocks{std::string("minecraft:stone")};
            return Source::create(layout, seed, blocks, [&, height, key](ChunkPos) {
                ++hits[key];
                Source::Cells cells(height * 256);
                cells[key] = 1;
                return cells;
            }, field).value();
        };
        const auto primary = profile(b, 91, 0);
        const auto below = profile(projected, 91, 1);
        const auto last = profile(projected, 91, 2);
        constexpr auto nether = DimensionId::the_nether;
        constexpr auto end = DimensionId::the_end;
        const auto partial = Source::with_dimension(b, primary, nether, below).value();
        require(!primary->has_dimensions() && !partial->select(end) && !Field::select(partial->biomes(), end),
                "a partial preset does not supply fallback samples");
        require(!Source::with_dimension(b, partial, nether, below) &&
                !Source::with_dimension(b, primary, DimensionId::overworld, last) &&
                !Source::with_dimension(b, primary, static_cast<DimensionId>(250), last) &&
                !Source::with_dimension(b, primary, end, profile(projected, 92, 2)) &&
                !Source::with_dimension(b, primary, nether, primary), "duplicate, seed and dimension checks");
        auto world = Source::with_dimension(b, partial, end, last).value();
        require(world->matches(b, 91) && world->biomes()->climate_ties() == Ties::column &&
                partial->biomes()->climate_ties() == Ties::declaration, "joined sources preserve compatibility");
        world = Source::cache_columns(world, 4 * 1024 * 1024);
        for (int i = 0; i < 2; ++i) {
            for (auto level : circuit::contracts::level_order) {
                const auto index = static_cast<std::size_t>(level);
                const auto* source = world->select(level);
                const auto sample = source->column({-34, 35});
                require(sample[index] == 1 && sample[(index + 1) % 3] == 0 &&
                        Field::select(world->biomes(), level) == source->biomes(), "own column and biome source");
            }
        }
        require(hits == std::array{1, 1, 1}, "shared budget caches each level separately");
    }
}

CIRCUIT_TEST("woodland layers keep separate placement streams across masks and cache eviction") {
    using Layer = circuit::gameplay::TreeLayer;
    for (auto game : releases) {
        const auto& b = **BundleRegistry::select_for_replay(game, portal_rules);
        const std::array materials{std::string("minecraft:stone")};
        const auto base = Source::create(b, 41, materials, [](ChunkPos) {
            Source::Cells cells(volume);
            std::fill_n(cells.begin(), 1024, 1);
            return cells;
        }).value();
        auto oak = FlatTree{"minecraft:oak_log", "minecraft:oak_leaves", 5, 2, 3};
        oak.in_square = true;
        auto birch = FlatTree{"minecraft:birch_log", "minecraft:birch_leaves", 5, 2, 3};
        birch.in_square = true;
        const Source::TreeMask none = [](ChunkPos, auto) { return std::bitset<256>{}; };
        std::array layers{Layer{oak, none, {}, false, {}, {}}, Layer{birch, {}, {}, false, {}, {}}};
        const auto only_second = Source::with_forest(b, base, layers).value();
        const auto first = Source::with_trees(b, base, birch).value();
        layers.front().mask = {};
        const auto mixed = Source::with_forest(b, base, layers).value();
        const auto reverse = Source::with_forest(b, base, layers).value();
        int moved{}, visible{};
        for (int x = -12; x < 12; ++x) {
            const ChunkPos here{x, -1};
            const auto front = mixed->column(here);
            const auto east = mixed->column({x + 1, -1});
            (void)reverse->column({x + 20, 15});
            require(reverse->column({x + 1, -1}) == east && reverse->column(here) == front,
                    "both crowns regenerate on either side of the seam");
            const auto alone = only_second->column(here);
            const auto reindexed = first->column(here);
            const auto root = [&](const Source::Cells& row) {
                const auto begin = row.begin() + 4 * 256;
                return std::find_if(begin, begin + 256, [](auto c) { return c != 0; }) - begin;
            };
            const auto site = root(alone);
            require(site < 256 && root(reindexed) < 256, "one root per column per placement");
            moved += site != root(reindexed);
            const int at = 4 * 256 + static_cast<int>(site);
            visible += front[at] == alone[at];
        }
        require(moved > 20 && visible > 20, "a skipped placement still reserves its random stream");
        require(!Source::with_forest(b, base, {}), "an empty stack is not a forest");
        layers[0].tree.attempts = FlatTree::max_attempts;
        require(!Source::with_forest(b, base, layers), "bound combined work before sampling");
        layers[0].tree.attempts = 0;
        layers[1].tree.attempts = FlatTree::max_attempts;
        require(Source::with_forest(b, base, layers).has_value(), "the inclusive combined limit is valid");
    }
}

CIRCUIT_TEST("a packed column returns every cell, plane and height of its source") {
    for (const int high : {7, 700}) {
        Terrain::Cells cells(64 * 256);
        for (std::size_t i = 0; i < cells.size(); ++i) {
            const auto y = i / 256;
            cells[i] = static_cast<Terrain::MaterialId>(y < 20 ? 3 : y < 30 ? (i * i % 11 < 4 ? high : 0) : y == 40 ? i % 256 == 9 : 0);
        }
        const PackedColumn packed(cells, {});
        require(packed.height() == 64 && packed.top() == 41 && packed.unpack() == cells, "the whole column");
        require(packed.uniform(19) && !packed.uniform(20) && !packed.uniform(40) && packed.uniform(41), "uniform planes");
        std::array<Terrain::MaterialId, 256> level;
        for (std::size_t y = 0; y < 64; ++y) {
            packed.copy_plane(y, level.data());
            for (std::size_t i = 0; i < 256; ++i)
                require(level[i] == cells[y * 256 + i] && packed.at(y * 256 + i) == level[i], "one cell");
        }
        require(packed.bytes() < cells.size() * 2, "uniform planes take one entry");
    }
    require(PackedColumn(Terrain::Cells(256), {}).top() == 0, "nothing but air");
}
} // namespace
