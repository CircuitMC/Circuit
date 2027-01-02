// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/anvil_density.hpp"
#include "../../src/server/hive_data.hpp"
#include "../../src/server/sensor_data.hpp"
#include "../../src/server/density_preset.hpp"
#include "../../src/server/tile_cache.hpp"
#include "../oracle/oracle_engine.hpp"
#include "../support/density_pack.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include "../support/jigsaw_pack.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/prepared_column.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/nbt.hpp>
#include <algorithm>
#include <array>

namespace {
using namespace circuit;
using test::DensityPack;
using test::require;
using Source = gameplay::Terrain;
using Site = contracts::BlockPos;
using Chunk = contracts::ChunkPos;

struct Features : DensityPack {
    std::array<std::string, 11> steps;
    void place(int step, std::string name, std::string config, std::string conditions = "[]") {
        files["data/lab/worldgen/configured_feature/" + name + ".json"] = std::move(config);
        files["data/lab/worldgen/placed_feature/" + name + ".json"] =
            R"({"feature":"lab:)" + name + R"(","placement":)" + conditions + "}";
        if (step < 0) return;
        if (!steps[step].empty()) steps[step] += ',';
        steps[step] += "\"lab:" + name + "\"";
    }
    void finish() {
        std::string lists;
        for (const auto& step : steps) {
            if (!lists.empty()) lists += ',';
            lists += "[" + step + "]";
        }
        replace(plains, "[[],[],[],[],[],[],[],[],[],[],[]]", "[" + lists + "]");
    }
    auto make(const contracts::VersionBundle& b, std::uint64_t seed = 41, bool enable = true) const {
        save();
        auto pack = data::DataPacks::load(b, {{}, {root}}, {}).value();
        return server::read_spatial_preset(b, pack, "lab:hollow", seed, enable);
    }
};

std::string_view name(gameplay::BlockState block) {
    const auto id = gameplay::physics::registry_state_of(block).value();
    return gameplay::registry::game_name(gameplay::registry::block_of(id).value());
}
int cell(int x, int y, int z) { return (y + 64) * 256 + (z & 15) * 16 + (x & 15); }

CIRCUIT_TEST("the proposals of feature passes stay within a common budget of bytes, however much a pack writes") {
    server::CachePool pool{1000};
    using Cache = server::WeighedCache<const int, 32>;
    const auto put = [](const Cache& cache, Chunk at, std::size_t bytes) { cache.keep(at, std::make_shared<const int>(at.x), bytes); };
    {
        const Cache large(pool, 300), small(pool, 300);
        for (int x = 0; x < 32; ++x) put(large, {x, 0}, 100);
        require(large.bytes() == 1000 && !large.find({21, 0}) && large.find({22, 0}) && *large.find({31, 0}) == 31,
                "one pass may use the whole pool, for its latest columns");
        for (int x = 0; x < 32; ++x) put(small, {x, 0}, 100);
        require(small.bytes() == 300 && small.find({29, 0}) && !small.find({28, 0}), "another still has its share");
        put(large, {32, 0}, 100);
        require(large.bytes() == 700 && pool.used == 1000, "and the first gives the excess back");
        put(large, {31 + 32, 0}, 50);
        require(!large.find({31, 0}) && large.find({63, 0}) && large.bytes() == 650, "a column replaces the one in its slot");
        put(large, {5, 5}, 5000);
        require(large.find({5, 5}) && large.bytes() == 5000, "one larger than the pool is kept alone");
        put(large, {6, 5}, 10);
        require(!large.find({5, 5}) && large.bytes() == 10, "and gives way to the next");
    }
    require(pool.used == 0, "a pass that ends returns its bytes");
}

CIRCUIT_TEST("a prepared column equals the one that is generated in the tick, and two generators share no state") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        Features pack;
        pack.place(8, "spring", R"({"type":"minecraft:spring_feature","config":{"state":{"Name":"minecraft:water","Properties":{"falling":"true"}},
            "valid_blocks":["minecraft:stone"],"hole_count":0,"rock_count":5,"requires_block_below":true}})",
            R"([{"type":"minecraft:fixed_placement","positions":[[6,0,6]]}])");
        pack.place(9, "nest", R"({"type":"minecraft:tree","config":{
            "trunk_provider":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:birch_log"}},
            "dirt_provider":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:dirt"}},
            "foliage_provider":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:birch_leaves"}},
            "trunk_placer":{"type":"minecraft:straight_trunk_placer","base_height":7,"height_rand_a":0,"height_rand_b":0},
            "foliage_placer":{"type":"minecraft:blob_foliage_placer","height":3,"offset":0,"radius":2},
            "minimum_size":{"type":"minecraft:two_layers_feature_size"},
            "decorators":[{"type":"minecraft:beehive","probability":1}]}})",
            R"([{"type":"minecraft:fixed_placement","positions":[[6,67,6]]}])");
        pack.finish();
        const auto live = pack.make(b).value(), ahead = Source::cache_columns(pack.make(b).value());
        require(live->pool() && ahead->pool() && live->pool() != ahead->pool(), "a budget for each generator");
        std::size_t fluids{}, objects{};
        for (const Chunk at : {Chunk{0, 0}, Chunk{1, 0}, Chunk{0, 0}}) {
            Source::FluidUpdates updates;
            const auto cells = live->column(at, &updates);
            const auto prepared = ahead->prepare(at);
            require(prepared->cells == cells && prepared->fluids == updates && prepared->objects == live->initial_blocks(at, cells),
                    "the same column");
            require(prepared->bytes() >= cells.size() * sizeof(Source::MaterialId), "its size");
            fluids += updates.size();
            objects += prepared->objects.size();
        }
        require(fluids > 0 && objects > 0, "a queue and an object were compared");
        try { (void)ahead->prepare({INT32_MAX, 0}); require(false, "a column outside the world"); }
        catch (const std::out_of_range&) {}
        require(ahead->prepare({0, 0})->cells == live->column({0, 0}), "a failure leaves no trace");
    }
}

CIRCUIT_TEST("fixed placements clip once across four columns and do not depend on who asked first") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        Features pack;
        pack.place(10, "floor", R"({"type":"minecraft:end_platform","config":{}})",
            R"([{"type":"minecraft:fixed_placement","positions":[[-1,1,15]]},{"type":"minecraft:biome"}])");
        pack.finish();
        require(!pack.make(b, 41, false), "plain readers cannot silently drop a final decoration");
        const auto a = pack.make(b).value();
        const auto other = pack.make(b).value();
        constexpr std::array chunks{Chunk{-1, 0}, Chunk{0, 0}, Chunk{-1, 1}, Chunk{0, 1}};
        std::array<Source::Cells, 4> saved;
        int floor = 0, cleared = 0;
        for (int i = 0; i < 4; ++i) {
            const auto [cx, cz] = chunks[i];
            saved[i] = a->column(chunks[i]);
            for (int z = 16 * cz; z < 16 * cz + 16; ++z) for (int x = 16 * cx; x < 16 * cx + 16; ++x) {
                const bool inside = std::abs(x + 1) <= 2 && std::abs(z - 15) <= 2;
                for (int y = 0; y <= 4; ++y) {
                    const auto state = a->palette()[saved[i][cell(x, y, z)]];
                    if (!inside || y == 4) require(state == gameplay::blocks::stone(), "untouched stone");
                    else if (!y) { require(state == gameplay::blocks::obsidian(), "platform"); ++floor; }
                    else { require(state.is_air(), "clearance"); ++cleared; }
                }
            }
        }
        require(floor == 25 && cleared == 75, "complete clipped volume");
        for (int i = 3; i >= 0; --i) {
            const auto [x, z] = chunks[i];
            require(other->column(chunks[i]) == saved[i], "reverse visitation");
            (void)a->column({x + 8, z + 8});
            require(a->column(chunks[i]) == saved[i], "same results after proposal eviction");
        }
    }
}

CIRCUIT_TEST("spring initialization keeps one pending source after later block replacements and cache warming") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        Features pack;
        pack.place(8, "source", R"({"type":"minecraft:spring_feature","config":{
            "state":{"Name":"minecraft:water","Properties":{"falling":"false"}},
            "valid_blocks":["minecraft:stone"],"hole_count":0,"rock_count":5,"requires_block_below":true}})",
            R"([{"type":"minecraft:fixed_placement","positions":[[1,0,1],[6,0,6]]}])");
        pack.place(9, "cap", R"({"type":"minecraft:simple_block","config":{"to_place":{
            "type":"minecraft:simple_state_provider","state":{"Name":"minecraft:glass"}}}})",
            R"([{"type":"minecraft:fixed_placement","positions":[[1,0,1]]},
                {"type":"minecraft:block_predicate_filter","predicate":{"type":"minecraft:matching_fluids","fluids":"minecraft:water"}}])");
        pack.finish();
        const auto src = Source::cache_columns(pack.make(b).value());
        const auto first = src->column({0, 0});
        Source::FluidUpdates queue;
        require(first == src->column({0, 0}, &queue) && queue == Source::FluidUpdates{{{6, 0, 6}, gameplay::blocks::water_source()}},
                "warming terrain for a save keeps the queued initial turn");
        require(src->palette()[first[cell(1, 0, 1)]] == gameplay::blocks::glass() &&
                src->palette()[first[cell(6, 0, 6)]] == gameplay::blocks::water_source(), "read prior stage");
        (void)src->column({-1, 0}, &queue);
        require(queue.empty(), "no source scheduled in a neighbouring chunk");
    }
}

CIRCUIT_TEST("a falling spring writes a source block with an immediate fluid turn") {
    // The state of every stock spring. In a frozen official 1.21.8 world (seed
    // 20261223, 32 by 32 columns) the 166 water and 150 lava springs with one
    // open side all hold level=0 and a fluid tick without remaining delay.
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        for (const bool lava : {false, true}) {
            Features pack;
            pack.place(8, "source", std::string(R"({"type":"minecraft:spring_feature","config":{"state":{"Name":"minecraft:)") +
                (lava ? "lava" : "water") + R"(","Properties":{"falling":"true"}},
                "valid_blocks":["minecraft:stone"],"hole_count":0,"rock_count":5,"requires_block_below":true}})",
                R"([{"type":"minecraft:fixed_placement","positions":[[6,0,6]]}])");
            pack.finish();
            const auto made = pack.make(b);
            require(made.has_value(), made ? "" : made.error());
            const auto expected = lava ? gameplay::lava_source() : gameplay::blocks::water_source();
            Source::FluidUpdates queue;
            const auto cells = (*made)->column({0, 0}, &queue);
            require((*made)->palette()[cells[cell(6, 0, 6)]] == expected &&
                    queue == Source::FluidUpdates{{{6, 0, 6}, expected, 0}}, "source block and its turn");
        }
    }
}

CIRCUIT_TEST("a simple block can leave a turn of its own, and none in a block that has no use for it") {
    // Pale gardens place closed eyeblossoms this way. All 13 of a frozen
    // official garden have a block tick without remaining delay.
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        for (const std::string block : {"closed_eyeblossom", "glowstone", "poppy"}) for (const bool turn : {false, true}) {
            Features pack;
            pack.place(8, "soil", R"({"type":"minecraft:simple_block","config":{"to_place":{
                "type":"minecraft:simple_state_provider","state":{"Name":"minecraft:dirt"}}}})",
                R"([{"type":"minecraft:fixed_placement","positions":[[6,2,6]]}])");
            pack.place(9, "flower", std::string(R"({"type":"minecraft:simple_block","config":{"schedule_tick":)") +
                (turn ? "true" : "false") + R"(,"to_place":{"type":"minecraft:simple_state_provider",
                "state":{"Name":"minecraft:)" + block + R"("}}}})",
                R"([{"type":"minecraft:fixed_placement","positions":[[6,3,6]]}])");
            pack.finish();
            const auto made = pack.make(b);
            require(made.has_value(), made ? "" : made.error());
            Source::FluidUpdates queue;
            const auto cells = (*made)->column({0, 0}, &queue);
            const auto state = (*made)->palette()[cells[cell(6, 3, 6)]];
            require(gameplay::registry::game_name(gameplay::registry::block_of(
                        *gameplay::physics::registry_state_of(state)).value()) == block, "the block");
            require(queue == (turn && block == "closed_eyeblossom" ? Source::FluidUpdates{{{6, 3, 6}, state, 0, true}} : Source::FluidUpdates{}), "its turn");
        }
    }
}

CIRCUIT_TEST("simple features use the recorded grounds for dry plants, leaf litter and cactus flowers") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        const bool spring = b.protocol == 772;
        Features pack;
        const auto put = [&](int step, int x, int y, std::string block) {
            pack.place(step, block + std::to_string(x),
                       std::string(R"({"type":"minecraft:simple_block","config":{"to_place":{
                           "type":"minecraft:simple_state_provider","state":{"Name":"minecraft:)") + block + R"("}}}})",
                       R"([{"type":"minecraft:fixed_placement","positions":[[)" + std::to_string(x) + "," + std::to_string(y) + ",6]]}]");
        };
        // Columns 3, 6, 7, 18 and 21 of collision/plants-*.txt.
        struct Trial { std::string ground, plant; bool stays; };
        std::vector<Trial> trials{{"farmland", "dead_bush", spring}, {"white_glazed_terracotta", "dead_bush", false}};
        if (spring) trials.insert(trials.end(), {
            {"farmland", "short_dry_grass", true}, {"white_glazed_terracotta", "tall_dry_grass", false},
            {"stone", "leaf_litter", true}, {"farmland", "leaf_litter", false},
            {"farmland", "cactus_flower", true}, {"dirt_path", "cactus_flower", false}
        });
        int x = 0;
        for (const auto& t : trials) {
            ++x;
            put(8, x, 62, t.ground);
            put(9, x, 63, t.plant);
        }
        pack.finish();
        const auto terrain = pack.make(b).value();
        const auto column = terrain->column({0, 0});
        x = 0;
        const auto at = [&](int y) { return name(terrain->palette()[column[cell(x, y, 6)]]); };
        for (const auto& t : trials) {
            ++x;
            require(at(62) == t.ground && at(63) == (t.stays ? t.plant : "air"), t.plant + " on " + t.ground);
        }
    }
}

CIRCUIT_TEST("scheduled providers can use a sparse subset of the material palette") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        Features pack;
        pack.place(9, "turn", R"({"type":"minecraft:simple_block","config":{"schedule_tick":true,
            "to_place":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:stone"}}}})",
            R"([{"type":"minecraft:fixed_placement","positions":[[2,70,2]]}])");
        pack.finish();
        const auto terrain = pack.make(bundle).value();
        require(terrain->palette().size() < Source::material_limit, "partly filled palette");
        const auto cells = terrain->column({});
        require(name(terrain->palette()[cells[cell(2, 70, 2)]]) == "stone", "the existing material");
    }
}

CIRCUIT_TEST("nested selections, a support check and column truncation share a placement stream") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        Features pack;
        pack.place(-1, "shoot", R"({"type":"minecraft:block_column","config":{
            "direction":"up","prioritize_tip":true,
            "allowed_placement":{"type":"minecraft:matching_blocks","blocks":"minecraft:air"},
            "layers":[{"height":20,"provider":{"type":"minecraft:rotated_block_provider","state":{"Name":"minecraft:oak_log"}}},
                      {"height":1,"provider":{"type":"minecraft:weighted_state_provider",
                            "entries":[{"weight":2,"data":{"Name":"minecraft:gold_block"}}]}}]}})",
            R"([{"type":"minecraft:block_predicate_filter","predicate":{"type":"minecraft:solid","offset":[0,-1,0]}}])");
        pack.place(9, "choose", R"({"type":"minecraft:random_selector","config":{
            "features":[{"chance":1,"feature":"lab:shoot"}],"default":"lab:shoot"}})",
            R"([{"type":"minecraft:fixed_placement","positions":[[2,-23,8]]}])");
        pack.finish();
        const auto ground = pack.make(b).value();
        const auto data = ground->column({0, 0});
        const auto at = [&](int y) { return name(ground->palette()[data[cell(2, y, 8)]]); };
        require(at(-24) == "stone" && at(-23) == "oak_log" && at(-10) == "oak_log" &&
                at(-9) == "gold_block" && at(-8) == "air" && at(-7) == "stone",
                "keep the tip, leave the tested ceiling cell free");
        constexpr auto choice = "data/lab/worldgen/configured_feature/choose.json";
        const auto good = pack.files[choice];
        pack.replace(choice, "lab:shoot", "lab:choose");
        require(!pack.make(b), "caught an indirect placement cycle before sampling");
        pack.files[choice] = good;
        pack.replace(choice, "lab:shoot", "lab:missing");
        require(!pack.make(b), "missing choice");
    }
}

CIRCUIT_TEST("cold top-layer placement uses biome weather and the motion surface") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        Features pack;
        pack.replace(pack.plains, "0.55", "-0.8");
        pack.replace(pack.plains, "false", "true");
        pack.place(10, "cold", R"({"type":"minecraft:freeze_top_layer","config":{}})");
        pack.finish();
        auto source = pack.make(b).value();
        auto data = source->column({-4, -2});
        require(name(source->palette()[data[cell(9, 48, 8)]]) == "snow", "snow above stone");
        pack.replace(pack.settings, R"("sea_level":-64)", R"("sea_level":64)");
        source = pack.make(b).value();
        data = source->column({-4, -2});
        require(name(source->palette()[data[cell(9, 63, 8)]]) == "ice" && !data[cell(9, 64, 8)] &&
                source->palette()[data[cell(9, 62, 8)]] == gameplay::blocks::water_source(), "one frozen layer");
    }
}

// Six independent block projections of a custom pack, with identical
// observations from the two releases. Only the test pack supplies the
// parameters. The external recordings contain 49 columns per release.
CIRCUIT_TEST("explicit provider seeds are independent of decoration order and the placement stream") {
    constexpr std::array<std::string_view, 11> names{
        "air", "glass", "gold_block", "diamond_block", "iron_block", "copper_block", "lapis_block",
        "redstone_block", "emerald_block", "obsidian", "end_stone"};
    const auto states = [&](int first, int last) {
        std::string result = "[";
        for (int i = first; i <= last; ++i) {
            if (i > first) result += ',';
            result += R"({"Name":"minecraft:)" + std::string(names[i]) + R"("})";
        }
        return result + "]";
    };
    const auto fixed = [](int y, int n) {
        return R"([{"type":"minecraft:count","count":)" + std::to_string(n) +
            R"(},{"type":"minecraft:in_square"},{"type":"minecraft:height_range","height":{"absolute":)" +
            std::to_string(y) + R"(}},{"type":"minecraft:biome"}])";
    };
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        Features pack;
        pack.files[pack.shape] =
            R"({"type":"minecraft:y_clamped_gradient","from_y":26,"to_y":27,"from_value":1,"to_value":-1})";
        const auto choice = [&](std::string type, std::string fields, int y) {
            pack.place(3, type, R"({"type":"minecraft:simple_block","config":{"to_place":{"type":"minecraft:)" + type +
                       R"(","noise":{"firstOctave":-4,"amplitudes":[1,0.5,0,1]},"seed":936011,"scale":1.15,)" +
                       fields + "}}}", fixed(y, 128));
        };
        choice("noise_provider", R"("states":)" + states(1, 8), 47);
        choice("dual_noise_provider",
               R"("slow_noise":{"firstOctave":-5,"amplitudes":[1,1]},"slow_scale":0.87,"variety":[2,6],"states":)" +
                   states(1, 8), 50);
        choice("noise_threshold_provider", R"("threshold":-0.18,"high_chance":0.53,"default_state":{"Name":"minecraft:diamond_block"},"low_states":)" +
                    states(1, 2) + R"(,"high_states":)" + states(4, 8), 53);
        pack.place(4, "island", R"({"type":"minecraft:end_island","config":{}})", fixed(98, 1));
        pack.place(9, "patch", R"({"type":"minecraft:random_patch","config":{"tries":19,"xz_spread":3,"y_spread":2,
            "feature":{"feature":{"type":"minecraft:simple_block","config":{"to_place":{"type":"minecraft:simple_state_provider",
            "state":{"Name":"minecraft:gold_block"}}}},"placement":[]}}})", fixed(67, 1));
        pack.place(9, "dust", R"({"type":"minecraft:simple_block","config":{"to_place":{
            "type":"minecraft:simple_state_provider","state":{"Name":"minecraft:obsidian"}}}})",
            R"([{"type":"minecraft:noise_based_count","noise_to_count_ratio":15,"noise_factor":89,"noise_offset":1.5},
            {"type":"minecraft:in_square"},{"type":"minecraft:height_range","height":{"absolute":73}},{"type":"minecraft:biome"}])");
        pack.finish();
        const auto source = pack.make(b, 1271313).value();
        std::vector<int> codes;
        for (const auto& block : source->palette())
            codes.push_back(static_cast<int>(std::ranges::find(names, name(block)) - names.begin()));
        constexpr std::array first{47, 50, 53, 65, 73, 82}, last{47, 50, 53, 69, 73, 98};
        constexpr std::array<std::uint64_t, 6> expected{
            0xdabb520b050f78b0, 0x739af412ba169cbf, 0x721bdff771ac5b3, 0x996a78e5a4910265,
            0x26f5087b6179f556, 0xf2698af01fe76c37};
        std::array<std::uint64_t, 6> hashes;
        hashes.fill(14695981039346656037ull);
        for (int x = -3; x <= 3; ++x) for (int z = -3; z <= 3; ++z) {
            const auto data = source->column({x, z});
            for (int i = 0; i < 6; ++i) {
                for (int j = (first[i] + 64) * 256; j < (last[i] + 65) * 256; ++j) {
                    hashes[i] ^= static_cast<std::uint64_t>(codes.at(data[j]));
                    hashes[i] *= 1099511628211ull;
                }
            }
        }
        for (int i = 0; i < 6; ++i)
            require(hashes[i] == expected[i], "independent decoration at height " + std::to_string(first[i]) +
                                             ", observed hash " + std::to_string(hashes[i]));
    }
}


// A fixed origin on the intersection of four columns, sampled at step
// nine, entry zero. Each row is X-major and has five cells per X.
CIRCUIT_TEST("tree branches clip symmetrically and retain the observed oak crown after eviction") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        Features pack;
        pack.files[DensityPack::shape] = R"({"type":"minecraft:y_clamped_gradient","from_y":26,"to_y":27,
            "from_value":1,"to_value":-1})";
        pack.place(9, "isolated_oak", R"({"type":"minecraft:tree","config":{
            "trunk_provider":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:oak_log"}},
            "dirt_provider":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:dirt"}},
            "foliage_provider":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:oak_leaves"}},
            "trunk_placer":{"type":"minecraft:straight_trunk_placer","base_height":4,"height_rand_a":2,"height_rand_b":0},
            "foliage_placer":{"type":"minecraft:blob_foliage_placer","height":3,"offset":0,"radius":2},
            "minimum_size":{"type":"minecraft:two_layers_feature_size","limit":1,"lower_size":0,"upper_size":1},
            "ignore_vines":true,"force_dirt":false,"decorators":[]}})",
            R"([{"type":"minecraft:fixed_placement","positions":[[0,34,0]]},{"type":"minecraft:biome"}])");
        pack.finish();
        const auto direct = pack.make(b, 1271313).value();
        const auto reverse = pack.make(b, 1271313).value();
        constexpr std::array chunks{Chunk{-1, -1}, Chunk{-1, 0}, Chunk{0, -1}, Chunk{0, 0}};
        std::array<Source::Cells, 4> samples;
        for (int i = 0; i < 4; ++i) samples[i] = direct->column(chunks[i]);
        for (int i = 3; i >= 0; --i) {
            require(samples[i] == reverse->column(chunks[i]), "reversed source order");
            (void)direct->column({chunks[i].x - 8, chunks[i].z + 8});
            require(samples[i] == direct->column(chunks[i]), "recomputed canopy");
        }
        const auto at = [&](int x, int y, int z) {
            return direct->palette()[samples[2 * int(x >= 0) + int(z >= 0)][cell(x, y, z)]];
        };
        require(name(at(0, 33, 0)) == "dirt", "trunk support");
        for (int y = 34; y < 40; ++y) require(name(at(0, y, 0)) == "oak_log", "six logs");
        constexpr std::array expected{0x1ffefeeu, 0x1efefefu, 0x228c0u, 0x23880u};
        for (int y = 37; y <= 40; ++y) {
            unsigned mask{};
            for (int x = -2; x <= 2; ++x)
                for (int z = -2; z <= 2; ++z) {
                    const auto state = at(x, y, z);
                    if (name(state) != "oak_leaves") continue;
                    mask |= 1u << ((x + 2) * 5 + z + 2);
                    const auto props = gameplay::registry::properties(gameplay::physics::registry_state_of(state).value());
                    auto distance = std::ranges::find(props, "distance", &gameplay::registry::Property::first);
                    const int cost = std::abs(x) + std::abs(z) + int(y == 40);
                    require(distance != props.end() && distance->second == std::to_string(cost), "leaf distance across seam");
                }
            require(mask == expected[y - 37], "official crown row");
        }
    }
}

CIRCUIT_TEST("generated nests carry occupants and a later write cannot leave a detached tile") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        for (const bool cover : {false, true}) {
            Features pack;
            pack.place(9, "nest", R"({"type":"minecraft:tree","config":{
                "trunk_provider":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:birch_log"}},
                "dirt_provider":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:dirt"}},
                "foliage_provider":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:birch_leaves"}},
                "trunk_placer":{"type":"minecraft:straight_trunk_placer","base_height":7,"height_rand_a":0,"height_rand_b":0},
                "foliage_placer":{"type":"minecraft:blob_foliage_placer","height":3,"offset":0,"radius":2},
                "minimum_size":{"type":"minecraft:two_layers_feature_size"},
                "decorators":[{"type":"minecraft:beehive","probability":1}]}})",
                R"([{"type":"minecraft:fixed_placement","positions":[[6,67,6]]}])");
            if (cover) pack.place(10, "cover", R"({"type":"minecraft:simple_block","config":{
                "to_place":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:glass"}}}})",
                R"([{"type":"minecraft:fixed_placement","positions":[[5,70,6],[7,70,6],[6,70,7]]}])");
            pack.finish();
            const auto generated = Source::cache_columns(pack.make(b).value());
            const auto cells = generated->column({});
            const auto boxes = generated->initial_blocks({}, cells);
            require(boxes.size() == std::size_t(!cover), "object follows the final write");
            if (cover) continue;
            const auto& [site, be] = *boxes.begin();
            require(site.y == 70 && name(generated->palette()[cells[cell(site.x, site.y, site.z)]]) == "bee_nest",
                    "attached below leaves");
            require(be.hive && be.valid_hive() && be.saved.empty() &&
                    (be.hive->bees.size() == 2 || be.hive->bees.size() == 3), "complete live occupant list");
            for (const auto& bee : be.hive->bees)
                require(!bee.fields && bee.minimum == 600 && bee.ticks >= 0 && bee.ticks < 599,
                        "sparse generated resident");
            const auto tag = circuit::server::hive_tag(*be.hive,b.protocol);
            require(bool(tag.find("components")) == (b.protocol == 772), "versioned object fields");
            require(circuit::server::read_hive(tag,b.protocol) == be, "generated residents can be exported and imported");
            require(generated->initial_blocks({}, generated->column({})) == boxes, "cached block entity parity");
        }
    }
}

void slab(Features& f, int sea_level = -64) {
    f.files[f.shape] = R"({"type":"minecraft:y_clamped_gradient","from_y":26,"to_y":27,"from_value":1,"to_value":-1})";
    if (sea_level != -64) f.replace(f.settings, "\"sea_level\":-64", "\"sea_level\":" + std::to_string(sea_level));
}

std::string at_feature(int xz, int y) {
    return R"([{"type":"minecraft:height_range","height":{"absolute":)" + std::to_string(y) +
        R"(}},{"type":"minecraft:random_offset","xz_spread":)" + std::to_string(xz) +
        R"(,"y_spread":0},{"type":"minecraft:biome"}])";
}

CIRCUIT_TEST("leaf distance cannot cross a rejected leaf in the neighbouring stone") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        Features pack;
        slab(pack);
        pack.place(9, "isolated_oak", R"({"type":"minecraft:tree","config":{
            "trunk_provider":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:oak_log"}},
            "dirt_provider":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:dirt"}},
            "foliage_provider":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:oak_leaves"}},
            "trunk_placer":{"type":"minecraft:straight_trunk_placer","base_height":4,"height_rand_a":2,"height_rand_b":0},
            "foliage_placer":{"type":"minecraft:blob_foliage_placer","height":3,"offset":0,"radius":2},
            "minimum_size":{"type":"minecraft:two_layers_feature_size","limit":1,"lower_size":0,"upper_size":1},
            "ignore_vines":true,"force_dirt":false,"decorators":[]}})",
            R"([{"type":"minecraft:fixed_placement","positions":[[0,34,0]]},{"type":"minecraft:biome"}])");
        const auto place = [&](std::string id, std::string block, int x) {
            pack.place(9, id, R"({"type":"minecraft:simple_block","config":{"to_place":{
                "type":"minecraft:simple_state_provider","state":{"Name":"minecraft:)" + block + R"("}}}})",
                R"([{"type":"minecraft:fixed_placement","positions":[[)" + std::to_string(x) + ",26,8]]}]");
        };
        place("clear", "air", 15);
        place("west", "oak_leaves", 15);
        place("east", "oak_leaves", 16);
        place("wood", "oak_log", 17);
        pack.finish();
        pack.save();
        const auto files = data::DataPacks::load(b, {{}, {pack.root}}, {}).value();
        const auto previous = server::read_spatial_preset(b, files, "lab:hollow", 41, true,
            gameplay::ClimateTies::column, false, server::GeneratorRevision::revised).value();
        const auto old = previous->palette()[previous->column({})[cell(15, 26, 8)]];
        const auto saved = gameplay::registry::properties(*gameplay::physics::registry_state_of(old));
        require(std::ranges::contains(saved, gameplay::registry::Property{"distance", "2"}), "revision 2 columns stay reproducible");
        for (bool reverse : {false, true}) {
            const auto terrain = server::read_spatial_preset(b, files, "lab:hollow", 41, true,
                gameplay::ClimateTies::column, false, server::GeneratorRevision::latest).value();
            const auto at = [&](int x) { return terrain->palette()[terrain->column({x / 16, 0})[cell(x, 26, 8)]]; };
            if (reverse) (void)at(16);
            const auto leaf = at(15);
            require(name(leaf) == "oak_leaves" && name(at(16)) == "stone" && name(at(17)) == "oak_log",
                    "the log is separated by stone");
            const auto props = gameplay::registry::properties(*gameplay::physics::registry_state_of(leaf));
            require(std::ranges::contains(props, gameplay::registry::Property{"distance", "7"}), "unsupported leaf");
        }
    }
}

CIRCUIT_TEST("End spike ring sizes use a separate shuffle and place exactly one crystal per center") {
    constexpr std::array<Chunk, 10> centers{{
        {42, 0}, {33, 24}, {12, 39}, {-13, 39}, {-34, 24}, {-42, -1}, {-34, -25}, {-13, -40}, {12, -40}, {33, -25}
    }};
    // Two isolated official observations with a fixed biome and the
    // ring as the first vegetation entry, followed by two named pillars.
    constexpr std::array first{86, 77, 92, 80, 83, 104, 98, 95, 101, 89};
    constexpr std::array second{101, 104, 86, 83, 77, 92, 89, 95, 98, 80};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(version, contracts::portal_rules);
        const auto& heights = b.protocol == 769 ? first : second;
        Features pack;
        slab(pack);
        pack.place(9, "ring", R"({"type":"minecraft:end_spike","config":{"crystal_invulnerable":false,"spikes":[]}})");
        pack.place(9, "custom", R"({"type":"minecraft:end_spike","config":{
            "crystal_invulnerable":true,"crystal_beam_target":[11,92,-7],"spikes":[
            {"centerX":4,"centerZ":5,"radius":3,"height":83,"guarded":true},
            {"centerX":-1,"centerZ":-1,"radius":2,"height":87,"guarded":false}]}})");
        pack.finish();
        const auto seed = b.protocol == 769 ? 1271313ULL : static_cast<std::uint64_t>(-3435212);
        const auto a = Source::cache_columns(pack.make(b, seed).value());
        const auto reverse = pack.make(b, seed).value();
        const auto inspect = [](const auto& terrain, int x, int z, int height) {
            const auto c = contracts::chunk_of(Site{x, height, z});
            const auto actors = terrain->initial_entities(c);
            require(actors.size() == 1 && actors.front().kind == gameplay::EntityKind::end_crystal &&
                    actors.front().position == contracts::Vec3{x + .5, static_cast<double>(height), z + .5} &&
                    actors.front().crystal().bottom, "center, base and height");
            const auto cells = terrain->column(c);
            const auto value = [&](int y) { return name(terrain->palette()[cells[cell(x, y, z)]]); };
            require(value(-64) == "obsidian" && value(height - 2) == "obsidian" &&
                    value(height - 1) == "bedrock" && value(height) == "fire", "vertical spike section");
            return actors.front().crystal();
        };
        for (int i = 0; i < 10; ++i) {
            const auto& p = centers[i];
            const auto state = inspect(a, p.x, p.z, heights[i]);
            require(!state.beam && !state.invulnerable, "unlinked first generation");
            const auto& opposite = centers[9 - i];
            inspect(reverse, opposite.x, opposite.z, heights[9 - i]);
        }
        const auto custom = inspect(a, 4, 5, 84);
        require(custom.invulnerable && custom.beam == Site{11, 92, -7} &&
                custom.yaw == (b.protocol == 769 ? 69.77016f : 98.20966f), "custom beam and independent placement draw");
        require(inspect(a, -1, -1, 88) == inspect(reverse, -1, -1, 88), "negative column owner");
        int bars = 0, floor = 0;
        const auto home = a->column({});
        for (int x = 1; x <= 7; ++x)
            for (int z = 2; z <= 8; ++z) {
                floor += name(a->palette()[home[cell(x, -64, z)]]) == "obsidian";
                for (int y = 83; y <= 86; ++y)
                    bars += name(a->palette()[home[cell(x, y, z)]]) == "iron_bars";
            }
        require(bars == 73 && floor == 37, "three rings, solid roof and rounded base");
        for (auto pos : {Chunk{-1, -1}, Chunk{-1, 0}, Chunk{0, -1}, Chunk{0, 0}}) {
            require(a->column(pos) == reverse->column(pos), "pillar clipped across four columns");
            require(a->initial_entities(pos) == reverse->initial_entities(pos), "immutable owner despite cache order");
        }
    }
}

CIRCUIT_TEST("aquatic features root in the ocean floor and preserve the taller plant's upper half") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(version, contracts::portal_rules);
        Features pack;
        slab(pack, 56);
        pack.place(8, "magma", R"({"type":"minecraft:underwater_magma","config":{"floor_search_range":13,
            "placement_radius_around_floor":1,"placement_probability_per_valid_position":0.5}})", at_feature(13, 30));
        pack.place(9, "kelp", R"({"type":"minecraft:kelp","config":{}})", at_feature(1, 33));
        pack.place(9, "sea", R"({"type":"minecraft:seagrass","config":{"probability":0.63}})", at_feature(6, 42));
        pack.place(9, "pickle", R"({"type":"minecraft:sea_pickle","config":{"count":5}})", at_feature(11, 48));
        pack.finish();
        const auto profile = pack.make(b, 1271313).value();
        const auto cells = profile->column({});
        const auto at = [&](int x, int y, int z) { return name(profile->palette()[cells[cell(x, y, z)]]); };
        require(at(1, 27, 1) == "kelp_plant" && at(1, 29, 1) == "kelp_plant" && at(1, 30, 1) == "kelp", "kelp tip");
        require(at(4, 27, 11) == "tall_seagrass" && at(4, 28, 11) == "tall_seagrass", "underwater pair");
        require(at(12, 26, 12) == "magma_block" && at(13, 25, 13) == "magma_block" &&
                at(14, 26, 14) == "magma_block", "floor cluster");
        require(at(9, 27, 6) == "sea_pickle" && at(11, 27, 12) == "sea_pickle", "pickle spread");
    }
}

CIRCUIT_TEST("well archaeology and two gateways share a surface column without losing their records") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(version, contracts::portal_rules);
        Features pack;
        slab(pack);
        pack.replace(pack.settings, "minecraft:stone", "minecraft:sand");
        pack.place(9, "well", R"({"type":"minecraft:desert_well","config":{}})", at_feature(7, 32));
        pack.place(9, "back", R"({"type":"minecraft:end_gateway","config":{"exit":[100,50,0],"exact":true}})", at_feature(7, 70));
        pack.place(9, "late", R"({"type":"minecraft:end_gateway","config":{"exact":false}})", at_feature(7, 80));
        pack.finish();
        const auto profile = pack.make(b, 1271313).value();
        const auto cells = profile->column({1, 0});
        const auto boxes = profile->initial_blocks({1, 0}, cells);
        require(boxes.size() == 4, "two brushable blocks, two gateways");
        int brushable = 0;
        for (const auto& [at, box] : boxes) if (box.treasure) {
            require(box.saved.empty() && box.valid_treasure() &&
                    box.treasure->table == "minecraft:archaeology/desert_well" &&
                    box.treasure->seed == protocol::pack_position({at.x, at.y, at.z}), "one private seed per depth");
            ++brushable;
        }
        require(brushable == 2, "two independent finds");
        for (int y : {70, 80}) {
            const auto& gateway = boxes.at(Site{23, y, 7});
            require(gateway.valid_gateway() && gateway.gateway && gateway.saved.empty(), "structured gateway");
            const auto data = server::gateway_data(*gateway.gateway, b.protocol, Site{23, y, 7});
            require(server::read_gateway_data(data, b.protocol) == gateway.gateway &&
                    data.find("Age") && data.find("Age")->integer() == 0 &&
                    bool(data.find("exit_portal")) == (y == 70) && bool(data.find("ExactTeleport")) == (y == 70),
                    "distinguish fixed and delayed gateway targets");
        }
        require(name(profile->palette()[cells[cell(23, 26, 7)]]) == "water" &&
                name(profile->palette()[cells[cell(23, 30, 7)]]) == "sandstone", "well surface and roof");
    }
}

CIRCUIT_TEST("cave profiles preserve measured shell sizes, lake banks and multiface attachments") {
    constexpr auto crystal = R"({"type":"minecraft:geode","config":{
        "blocks":{"filling_provider":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:air"}},
        "inner_layer_provider":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:amethyst_block"}},
        "alternate_inner_layer_provider":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:budding_amethyst"}},
        "middle_layer_provider":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:calcite"}},
        "outer_layer_provider":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:smooth_basalt"}},
        "inner_placements":[{"Name":"minecraft:amethyst_cluster"}],"cannot_replace":"#minecraft:features_cannot_replace",
        "invalid_blocks":"#minecraft:geode_invalid_blocks"},"layers":{},"crack":{"generate_crack_chance":0},
        "distribution_points":4,"invalid_blocks_threshold":1,"min_gen_offset":-11,"max_gen_offset":11,
        "noise_multiplier":0,"outer_wall_distance":5,"point_offset":1,"use_potential_placements_chance":0}})";
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(version, contracts::portal_rules);
        Features f;
        f.files[f.shape] = R"({"type":"minecraft:y_clamped_gradient","from_y":188,"to_y":189,"from_value":1,"to_value":-1})";
        f.place(4, "plain", crystal, at_feature(7, -35));
        std::string cracked = crystal;
        cracked.at(cracked.find("chance\":0") + 8) = '1';
        f.place(4, "cracked", cracked, at_feature(7, 26));
        // Each layer uses its own placement index in the observed gallery.
        f.place(4, "upper", crystal, at_feature(7, 82));
        f.place(4, "deep", R"({"type":"minecraft:lake","config":{
            "barrier":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:stone"}},
            "fluid":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:lava","Properties":{"level":"0"}}}}})",
            at_feature(0, 141));
        f.place(4, "pond", R"({"type":"minecraft:lake","config":{
            "barrier":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:diorite"}},
            "fluid":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:water"}}}})", at_feature(0, 119));
        f.place(4, "opening", R"({"type":"minecraft:simple_block","config":{"to_place":{
            "type":"minecraft:simple_state_provider","state":{"Name":"minecraft:air"}}}})", at_feature(7, 152));
        f.place(4, "lichen", R"({"type":"minecraft:multiface_growth","config":{"block":"minecraft:glow_lichen",
            "can_be_placed_on":["minecraft:stone"],"can_place_on_ceiling":true,"can_place_on_wall":true,
            "chance_of_spreading":0.5,"search_range":20}})", at_feature(7, 152));
        f.finish();
        const auto source = f.make(b, 1271313).value();
        const auto middle = source->column({});
        const auto material = [&](int x, int y, int z) { return source->palette()[middle[cell(x, y, z)]]; };
        const auto count = [&](int y, int h, std::string_view key) {
            int n{};
            for (int i = y; i < y + h; ++i) for (int x = 0; x < 16; ++x) for (int z = 0; z < 16; ++z)
                n += name(material(x, i, z)) == key;
            return n;
        };
        require(count(-38, 15, "air") == 587 && count(-38, 15, "amethyst_block") == 770 &&
                count(-38, 15, "calcite") == 611 && count(-38, 15, "smooth_basalt") == 551,
                "four coincident foci and an imposed positive cutoff");
        require(count(23, 15, "air") == 833 && count(23, 15, "smooth_basalt") == 473,
                "a vertical crack opens the shell");
        require(count(137, 8, "lava") == 164 && count(137, 8, "cave_air") == 211 &&
                count(115, 8, "water") == 75 && count(115, 8, "diorite") == 188 &&
                count(115, 8, "cave_air") == 168, "lower liquid, upper air, adjacent barrier");
        const auto raw = gameplay::physics::registry_state_of(material(7, 152, 7)).value();
        const auto props = gameplay::registry::properties(raw);
        require(name(material(7, 152, 7)) == "glow_lichen" &&
                std::ranges::count(props, std::string("true"), &gameplay::registry::Property::second) == 2 &&
                std::ranges::find(props, gameplay::registry::Property{"up", "true"}) != props.end() &&
                std::ranges::find(props, gameplay::registry::Property{"west", "true"}) != props.end(),
                "ceiling attachment with same-cell spread");
        const auto next = source->column({1, 0});
        const auto other = f.make(b, 1271313).value();
        require(other->column({1, 0}) == next && other->column({}) == middle, "clipped cave shapes commute");
    }
}

CIRCUIT_TEST("weeping vines keep the saved palette order even without a roof") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(version, contracts::portal_rules);
        Features pack;
        pack.place(9, "hanging", R"({"type":"minecraft:weeping_vines","config":{}})", at_feature(7, 202));
        pack.finish();
        const auto terrain = pack.make(b).value();
        const auto palette = terrain->palette();
        const auto first = std::ranges::find(palette, "weeping_vines_plant", name);
        const auto wart = std::ranges::find(palette, "nether_wart_block", name);
        require(wart != palette.end() && wart - first == 11, "plant, default tip, nine ages, then wart");
        require(std::ranges::all_of(first + 1, wart, [](auto v) { return name(v) == "weeping_vines"; }),
                "all tip states precede the wart");
    }
}

CIRCUIT_TEST("nether roof growth and replacement blobs retain the observed center and extents") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(version, contracts::portal_rules);
        Features f;
        slab(f);
        f.replace(f.settings, "\"default_block\":{\"Name\":\"minecraft:stone\"}",
                  "\"default_block\":{\"Name\":\"minecraft:netherrack\"}");
        constexpr auto support = R"({"type":"minecraft:simple_block","config":{"to_place":{
            "type":"minecraft:simple_state_provider","state":{"Name":"minecraft:netherrack"}}}})";
        for (const int y : {165, 203, 240}) f.place(9, "roof" + std::to_string(y), support, at_feature(7, y));
        f.place(9, "glow", R"({"type":"minecraft:glowstone_blob","config":{}})", at_feature(7, 164));
        f.place(9, "hanging", R"({"type":"minecraft:weeping_vines","config":{}})", at_feature(7, 202));
        f.place(9, "pillar", R"({"type":"minecraft:basalt_pillar","config":{}})", at_feature(7, 239));
        f.place(9, "rock", R"({"type":"minecraft:netherrack_replace_blobs","config":{
            "radius":{"type":"minecraft:uniform","max_inclusive":7,"min_inclusive":3},
            "state":{"Name":"minecraft:blackstone"},"target":{"Name":"minecraft:netherrack"}}})", at_feature(7, 0));
        f.finish();
        const auto t = f.make(b, 1271313).value();
        const auto cells = t->column({});
        const auto at = [&](int y) { return name(t->palette()[cells[cell(7, y, 7)]]); };
        require(at(164) == "glowstone" && at(202) == "nether_wart_block" && at(239) == "basalt",
                "three attached decorations");
        int black{};
        for (int x = 0; x < 16; ++x) for (int z = 0; z < 16; ++z) for (int y = -7; y <= 7; ++y)
            black += name(t->palette()[cells[cell(x, y, z)]]) == "blackstone";
        require(black == 535, "a clipped taxicab ball in solid netherrack");
    }
}

CIRCUIT_TEST("room features require their loot tables before either engine generates a column") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        for (const auto type : {"bonus_chest", "monster_room"}) {
            Features pack;
            pack.place(4, "room", std::string(R"({"type":"minecraft:)") + type + R"(","config":{}})");
            pack.finish();
            runtime::EngineOptions options;
            options.terrain = Source::cache_columns(pack.make(bundle).value());
            for (const auto& factory : {runtime::strict_engine_factory(), oracle::oracle_engine_factory()}) {
                bool refused = false;
                try { (void)factory(bundle, 41, options, nullptr); }
                catch (const std::invalid_argument& e) { refused = std::string_view(e.what()).contains("loot"); }
                require(refused, "missing feature loot is a startup error");
            }
            if (std::string_view(type) != "bonus_chest") continue;
            auto rules = std::make_shared<gameplay::GameData>();
            rules->bonus_chest = {{1, {{gameplay::items::apple, 1, 1, 1}}}};
            options.data = rules;
            gameplay::WorldDump fresh;
            fresh.entity_namespace = entity::Uuid{17, 8};
            fresh.next_entity_id = 1;
            auto strict = runtime::strict_engine_factory()(bundle, 41, options, &fresh);
            auto reference = oracle::oracle_engine_factory()(bundle, 41, options, &fresh);
            test::Admissions admit;
            const auto tick = admit({contracts::AddTicket{1, {}, 0, contracts::TicketType::unknown, 33}});
            strict->advance(tick);
            reference->advance(tick);
            const auto saved = strict->dump();
            require(saved == reference->dump() && strict->trace() == reference->trace(), "same generated column");
            const auto& boxes = saved.overworld().block_entities;
            require(boxes.size() == 1 && boxes.front().second.loot, "a sealed chest");
            for (const auto& factory : {runtime::strict_engine_factory(), oracle::oracle_engine_factory()})
                require(factory(bundle, 41, options, &saved)->dump() == saved, "reopen the unopened chest");
        }
    }
}

CIRCUIT_TEST("monster rooms retain the floor pattern, spawned species and independent unopened chest seeds") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(version, contracts::portal_rules);
        Features f;
        f.files[f.shape] = R"({"type":"minecraft:y_clamped_gradient","from_y":188,"to_y":189,"from_value":1,"to_value":-1})";
        for (int x : {3, 4}) for (int y : {100, 101})
            f.place(4, "hollow_" + std::to_string(x) + "_" + std::to_string(y),
                R"({"type":"minecraft:simple_block","config":{"to_place":{
                   "type":"minecraft:simple_state_provider","state":{"Name":"minecraft:air"}}}})", at_feature(x, y));
        f.place(4, "room", R"({"type":"minecraft:monster_room","config":{}})", at_feature(7, 100));
        f.place(4, "bonus", R"({"type":"minecraft:bonus_chest","config":{}})", at_feature(7, 189));
        f.finish();
        const auto t = f.make(b, 1271313).value();
        const auto cells = t->column({});
        const auto objects = t->initial_blocks({}, cells);
        const auto at = [&](int x, int y, int z) { return t->palette()[cells[cell(x, y, z)]]; };
        using contracts::Direction;
        using gameplay::blocks::chest;
        require(objects.size() == 4 &&
                objects.at({7, 100, 7}).spawner == contracts::PassiveSpawner{contracts::SpawnerMob::zombie} &&
                at(6, 100, 9) == chest(Direction::north) && at(10, 100, 7) == chest(Direction::west) &&
                at(9, 189, 3) == chest(), "two wall chests, a zombie spawner and a surface bonus chest");
        int mossy{};
        for (int x = 3; x <= 11; ++x) for (int z = 4; z <= 10; ++z)
            mossy += name(at(x, 99, z)) == "mossy_cobblestone";
        require(mossy == 48 && name(at(5, 103, 6)) == "cave_air" && name(at(7, 104, 7)) == "stone",
                "the floor draws include its rim and the fourth air layer stops at the ceiling");
        const auto unopened = [&](Site p, std::string_view table, std::int64_t seed) {
            const auto& box = objects.at(p);
            require(box.valid_loot() && box.loot.id() == table && box.loot.seed == seed,
                    "the signed low word can borrow and the seed can be even");
        };
        unopened({6, 100, 9}, "minecraft:chests/simple_dungeon", -4494008715517099657LL);
        unopened({10, 100, 7}, "minecraft:chests/simple_dungeon", -2943222319397187672LL);
        unopened({9, 189, 3}, "minecraft:chests/spawn_bonus_chest", 4320219028460694046LL);
        for (auto face : contracts::horizontal_directions) {
            const auto q = Site{9, 189, 3}.relative(face);
            require(name(at(q.x, q.y, q.z)) == "torch", "four supported lights");
        }
        const Chunk neighbor{-3, 1};
        const auto adjacent = t->column(neighbor);
        const auto boxes = t->initial_blocks(neighbor, adjacent);
        require(boxes.at({-39, 100, 25}).loot.seed == 803867233143619359LL &&
                boxes.at({-38, 100, 25}).loot.seed == -5883619969756755543LL,
                "the second chest can be supported by the first");
    }
}

CIRCUIT_TEST("an ore that replaces a chest or a spawner takes its contents with it") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(version, contracts::portal_rules);
        std::array<Source::BlockEntities, 3> kept;
        for (int variant = 0; variant < 3; ++variant) {
            Features f;
            f.files[f.shape] = R"({"type":"minecraft:y_clamped_gradient","from_y":188,"to_y":189,"from_value":1,"to_value":-1})";
            for (int x : {3, 4}) for (int y : {100, 101})
                f.place(4, "hollow_" + std::to_string(x) + "_" + std::to_string(y),
                    R"({"type":"minecraft:simple_block","config":{"to_place":{
                       "type":"minecraft:simple_state_provider","state":{"Name":"minecraft:air"}}}})", at_feature(x, y));
            f.place(4, "room", R"({"type":"minecraft:monster_room","config":{}})", at_feature(7, 100));
            // No ore, one that leaves the room alone and one that takes the chests.
            const std::string target = variant == 1 ? "stone" : "chest";
            if (variant) f.place(6, "ore", R"({"type":"minecraft:ore","config":{"size":64,"discard_chance_on_air_exposure":0,
                "targets":[{"target":{"predicate_type":"minecraft:block_match","block":"minecraft:)" + target +
                R"("},"state":{"Name":"minecraft:gold_ore"}}]}})", R"([{"type":"minecraft:count","count":40},)" +
                at_feature(7, 100).substr(1));
            f.finish();
            f.save();
            const auto packs = data::DataPacks::load(b, {{}, {f.root}}, {}).value();
            const auto t = server::read_spatial_preset(b, packs, "lab:hollow", 1271313, true, gameplay::ClimateTies::column,
                                                       false, server::GeneratorRevision::official).value();
            for (const Chunk c : {Chunk{0, 0}, Chunk{-3, 1}, Chunk{-3, 2}, Chunk{-2, 1}})
                kept[variant].merge(t->initial_blocks(c, t->column(c)));
        }
        const auto spawners = [](const auto& boxes) {
            return std::ranges::count_if(boxes, [](const auto& box) { return box.second.spawner.has_value(); });
        };
        require(kept[0].size() > 3 && kept[1] == kept[0], "an ore in stone changes no block entity");
        require(kept[2].size() < kept[0].size() && spawners(kept[2]) == spawners(kept[0]), "replaced chests are gone");
        for (const auto& [pos, box] : kept[2]) require(kept[0].at(pos) == box, "the others keep their contents");
    }
}

void write_sample_fossil(Features& pack, const contracts::VersionBundle& bundle, bool ore, int height = 3) {
    using protocol::nbt::Tag;
    using protocol::nbt::TagType;
    const auto coords = [](int x, int y, int z) {
        auto abc = Tag::list(TagType::int_);
        for (auto offset : {x, y, z}) abc.push(Tag::int_(offset));
        return abc;
    };
    auto sample = Tag::compound();
    sample.set("DataVersion", Tag::int_(bundle.data_version));
    sample.set("size", coords(7, height, 5));
    sample.set("entities", Tag::list(TagType::compound));
    auto palette = Tag::list(TagType::compound);
    auto block = Tag::compound();
    block.set("Name", Tag::string(ore ? "minecraft:coal_ore" : "minecraft:bone_block"));
    if (!ore) block.set("Properties", Tag::compound()).set("axis", Tag::string("x"));
    palette.push(std::move(block));
    sample.set("palette", std::move(palette));
    auto cells = Tag::list(TagType::compound);
    const auto add = [&](int x, int y, int z) {
        auto state = Tag::compound();
        state.set("pos", coords(x, y, z));
        state.set("state", Tag::int_(0));
        cells.push(std::move(state));
    };
    for (int x = 0; x < 7; ++x) add(x, ore ? 1 : 0, ore ? 2 : 0);
    if (!ore) {
        add(0, 1, 4);
        add(4, 2, 1);
    }
    sample.set("blocks", std::move(cells));
    test::jigsaw::save(pack, ore ? "data/lab/structure/b.nbt" : "data/lab/structure/a.nbt", sample);
}

CIRCUIT_TEST("converted fossil profiles keep both local templates and only referenced processor lists") {
    namespace fs = std::filesystem;
    using server::anvil::WorldgenSource;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        Features pack;
        DensityPack output;
        constexpr auto processor = "data/lab/worldgen/processor_list/keep.json";
        constexpr auto geometry = "data/lab/structure/a.nbt";
        constexpr auto ore = "data/lab/structure/b.nbt";
        pack.files[pack.shape] = R"({"type":"minecraft:y_clamped_gradient","from_y":188,"to_y":189,"from_value":1,"to_value":-1})";
        pack.files[processor] = R"({"processors":[]})";
        pack.place(4, "sample", R"({"type":"minecraft:fossil","config":{"max_empty_corners_allowed":4,
            "fossil_structures":["lab:a","lab:a"],"overlay_structures":["lab:b","lab:b"],
            "fossil_processors":"lab:keep","overlay_processors":{"processors":[]}}})", at_feature(7, 34));
        pack.finish();
        pack.save();
        write_sample_fossil(pack, b, false);
        write_sample_fossil(pack, b, true);
        const data::PackOptions options{{}, {pack.root}};
        const auto reload = [&] { return data::DataPacks::load(b, options, {}).value(); };
        const auto active = reload();
        const auto choose = [&](const auto& packs) {
            return WorldgenSource::select(b, options, packs, "lab:hollow");
        };
        const auto source = choose(active).value();
        source.write_pack(output.root).value();
        const auto dir = output.root / "datapacks" / pack.root.filename();
        require(source.check_pack(b, output.root).has_value(), "source verifies its exported bytes");
        const auto stored = data::DataPacks::load(b, {{}, {dir}}, {}).value();
        const auto rebuild = [&](const auto& packs) {
            return server::read_spatial_preset(b, packs, "lab:hollow", 1271313, true).value();
        };
        const auto original = rebuild(active);
        const auto copy = rebuild(stored);
        require(original->column({}) == copy->column({}) && std::ranges::equal(original->palette(), copy->palette()),
                "the external pack can reconstruct the same terrain from the world directory");
        for (const auto file : {processor, geometry, ore}) {
            std::ofstream(dir / file, std::ios::binary | std::ios::app).put(' ');
            require(!source.check_pack(b, output.root), "even a byte outside the compressed stream matters");
            fs::copy_file(pack.root / file, dir / file, fs::copy_options::overwrite_existing);
        }
        require(source.check_pack(b, output.root).has_value(), "exact restoration is accepted");
        for (const auto file : {"data/lab/structure/unselected.nbt", "data/lab/unrelated.nbt",
                                "data/lab/worldgen/processor_list/unused.json"}) {
            fs::copy_file(pack.root / (std::string_view(file).ends_with(".json") ? processor : geometry),
                          pack.root / file);
            require(!choose(reload()), "the archive cannot drop an unrelated resource");
            fs::remove(pack.root / file);
        }
        fs::copy_file(pack.root / geometry, pack.root / ore, fs::copy_options::overwrite_existing);
        require(!choose(active), "a valid replacement still conflicts with the active fingerprint");
        fs::remove(pack.root / geometry);
        require(!choose(reload()), "a missing template is never taken from another source");
    }
}

CIRCUIT_TEST("an authored fossil uses one rotation for both layers and rejects missing or mismatched overlays") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(version, contracts::portal_rules);
        Features pack;
        pack.files[pack.shape] = R"({"type":"minecraft:y_clamped_gradient","from_y":188,"to_y":189,"from_value":1,"to_value":-1})";
        pack.files["data/lab/worldgen/processor_list/keep.json"] = R"({"processors":[]})";
        pack.files["data/lab/worldgen/processor_list/sparse.json"] = R"({"processors":[
            {"processor_type":"minecraft:block_rot","integrity":0.1},
            {"processor_type":"minecraft:rule","rules":[{"input_predicate":{"predicate_type":"minecraft:block_match",
            "block":"minecraft:coal_ore"},"location_predicate":{"predicate_type":"minecraft:always_true"},
            "output_state":{"Name":"minecraft:deepslate_diamond_ore"}}]}]})";
        constexpr auto config = R"({"type":"minecraft:fossil","config":{"max_empty_corners_allowed":4,
            "fossil_structures":["lab:a"],"overlay_structures":["lab:b"],"fossil_processors":"lab:keep",
            "overlay_processors":"lab:keep"}})";
        pack.place(4, "plain", config, at_feature(7, 34));
        pack.place(4, "high", config, at_feature(7, 232));
        std::string sparse = config;
        sparse.replace(sparse.rfind("lab:keep"), 8, "lab:sparse");
        pack.place(4, "filtered", sparse, at_feature(7, 100));
        pack.replace("data/lab/worldgen/configured_feature/filtered.json", "\"fossil_processors\":\"lab:keep\"",
                     R"("fossil_processors":{"processors":[{"processor_type":"minecraft:block_rot","integrity":0.9}]})");
        pack.finish();
        write_sample_fossil(pack, b, false);
        require(!pack.make(b, 1271313), "no inferred second layer");
        write_sample_fossil(pack, b, true, 4);
        require(!pack.make(b, 1271313), "different template envelopes");
        write_sample_fossil(pack, b, true);
        const auto profile = pack.make(b, 1271313).value();
        const auto cells = profile->column({});
        const auto at = [&](int x, int y, int z) { return name(profile->palette()[cells[cell(x, y, z)]]); };
        require(at(5, 14, 10) == "bone_block" && at(9, 15, 10) == "bone_block" && at(6, 16, 6) == "bone_block" &&
                at(7, 15, 4) == "coal_ore" && at(7, 15, 10) == "coal_ore", "rotated axes and asymmetric marks");
        require(at(4, 168, 5) == "bone_block" && at(10, 169, 7) == "coal_ore", "cap depth against ocean floor");
        require(at(5, 81, 5) == "stone" && at(5, 81, 4) == "bone_block" && at(7, 82, 4) == "stone" &&
                at(7, 82, 5) == "deepslate_diamond_ore" && at(7, 82, 10) == "deepslate_diamond_ore",
                "rot filtering consumes ordered template cells before ore substitution");
    }
}

CIRCUIT_TEST("tree, claw and mushroom reefs have different shoot paths on a deep water shelf") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(version, contracts::portal_rules);
        Features f;
        slab(f, 164);
        for (const int y : {77, 119})
            f.place(2, "base" + std::to_string(y), R"({"type":"minecraft:simple_block","config":{"to_place":{
                "type":"minecraft:simple_state_provider","state":{"Name":"minecraft:stone"}}}})", at_feature(7, y));
        f.place(4, "tree", R"({"type":"minecraft:coral_tree","config":{}})", at_feature(7, 27));
        f.place(4, "claw", R"({"type":"minecraft:coral_claw","config":{}})", at_feature(7, 78));
        f.place(4, "mushroom", R"({"type":"minecraft:coral_mushroom","config":{}})", at_feature(7, 120));
        f.finish();
        const auto t = f.make(b, 1271313).value();
        const auto cells = t->column({});
        const auto at = [&](int x, int y, int z) { return name(t->palette()[cells[cell(x, y, z)]]); };
        const auto count = [&](std::string_view suffix, int h) {
            int n{};
            for (int x = 0; x < 16; ++x) for (int z = 0; z < 16; ++z)
                for (int y = h - 3; y <= h + 13; ++y) n += at(x, y, z).ends_with(suffix);
            return n;
        };
        require(at(7, 27, 7) == "bubble_coral_block" && at(7, 27, 6) == "bubble_coral_wall_fan" &&
                at(5, 34, 7) == "fire_coral" && count("_coral_block", 27) == 9 &&
                count("_wall_fan", 27) == 9, "two angled branches with a decorated tip");
        require(at(7, 78, 7) == "horn_coral_block" && at(12, 82, 8) == "horn_coral_block" &&
                count("_coral_block", 78) == 17 && count("_wall_fan", 78) == 11, "three prongs");
        require(at(7, 120, 7) == "water" && at(9, 119, 8) == "tube_coral_block" &&
                count("_coral_block", 120) == 58 && count("sea_pickle", 120) == 1, "hollow sides and porous roof");
    }
}

CIRCUIT_TEST("icebergs straddle the generator sea level and retain the selected ice after clipping") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (const bool blue : {false, true}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(version, contracts::portal_rules);
        Features f;
        slab(f, 96);
        const std::string type = blue ? "blue_ice" : "packed_ice";
        f.place(4, "berg", R"({"type":"minecraft:iceberg","config":{"state":{"Name":"minecraft:)" + type +
                R"("}}})", at_feature(7, 74));
        f.finish();
        const auto t = f.make(b, 1271313).value();
        const auto cells = t->column({});
        bool above{}, below{}, snow{};
        for (int y = 64; y < 150; ++y) for (int x = 0; x < 16; ++x) for (int z = 0; z < 16; ++z) {
            const auto key = name(t->palette()[cells[cell(x, y, z)]]);
            if (key == type) {
                above |= y >= 96;
                below |= y < 96;
                require(y > 96 - 18 && y < 96 + 42, "generated envelope");
            }
            snow |= key == "snow_block";
        }
        require(above && below && snow, "seeded snow cap, exposed ice and submerged foot");
        const auto left = t->column({-1, 0});
        const auto other = f.make(b, 1271313).value();
        require(left == other->column({-1, 0}) && cells == other->column({}), "independent iceberg visit order");
    }
}

CIRCUIT_TEST("sculk generation starts with a converted floor, four exposed veins and a sleeping catalyst") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(version, contracts::portal_rules);
        Features f;
        slab(f);
        for (int i = 0; i < 4; ++i) {
            f.place(2, "pad" + std::to_string(i), R"({"type":"minecraft:disk","config":{
                "half_height":1,"radius":7,"target":{"type":"minecraft:matching_blocks","blocks":"minecraft:air"},
                "state_provider":{"fallback":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:stone"}},
                "rules":[]}}})", at_feature(7, 34 + 20 * i));
            f.place(4, "patch" + std::to_string(i),
                    R"({"type":"minecraft:sculk_patch","config":{"charge_count":1,"amount_per_charge":32,
                       "growth_rounds":0,"spread_rounds":1,"catalyst_chance":0.5,"extra_rare_growths":0,
                       "spread_attempts":)" + std::to_string(1 + i) + "}}", at_feature(7, 36 + 20 * i));
        }
        f.finish();
        const auto t = f.make(b, 1271313).value();
        const auto cells = t->column({});
        const auto boxes = t->initial_blocks({}, cells);
        const auto at = [&](int x, int y, int z) { return name(t->palette()[cells[cell(x, y, z)]]); };
        for (const int y : {36, 56, 76, 96}) {
            int stones{}, faces{};
            for (int x = 0; x < 16; ++x) for (int z = 0; z < 16; ++z) {
                stones += at(x, y - 1, z) == "sculk";
                faces += at(x, y, z) == "sculk_vein";
            }
            require(stones == (y < 76 ? 1 : 2) && faces == (y < 76 ? 4 : 6), "alternate cursor delay and spread");
        }
        require(at(7, 75, 6) == "sculk" && at(8, 95, 7) == "sculk" && boxes.size() == 2,
                "both spread directions and catalyst draws");
        for (const int y : {56, 76}) {
            const auto& box = boxes.at({7, y, 7});
            require(box.catalyst && box.catalyst->empty() && box.valid_catalyst(), "no running worldgen cursors");
        }
    }
}

CIRCUIT_TEST("extra shriekers stand on the floor of a sculk patch, anywhere in a square of five by five") {
    // 45 of the 48 shriekers in two official ancient cities stand at the height
    // of their patch, one in the middle, 15 beside it and 27 two cells away.
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(game, contracts::portal_rules);
        Features f;
        f.files[f.shape] = R"({"type":"minecraft:y_clamped_gradient","from_y":188,"to_y":189,"from_value":1,"to_value":-1})";
        f.place(4, "patch", R"({"type":"minecraft:sculk_patch","config":{"charge_count":1,"amount_per_charge":1,
            "growth_rounds":0,"spread_rounds":1,"catalyst_chance":0,"extra_rare_growths":32,"spread_attempts":1}})",
            R"([{"type":"minecraft:fixed_placement","positions":[[8,189,8]]}])");
        f.finish();
        f.save();
        const auto packs = data::DataPacks::load(b, {{}, {f.root}}, {}).value();
        const auto t = server::read_spatial_preset(b, packs, "lab:hollow", 1271313, true, gameplay::ClimateTies::column,
                                                   false, server::GeneratorRevision::latest).value();
        const auto cells = t->column({});
        int count = 0, corners = 0;
        for (const auto& [p, box] : t->initial_blocks({}, cells)) {
            require(box.shrieker && p.y == 189 && std::abs(p.x - 8) <= 2 && std::abs(p.z - 8) <= 2, "beside the patch");
            ++count;
            corners += std::abs(p.x - 8) == 2 && std::abs(p.z - 8) == 2;
        }
        require(count >= 14 && corners >= 2, "32 even draws leave few of the 25 cells empty: " + std::to_string(count));
        // A world of revision 1 keeps its own places.
        const auto old = server::read_spatial_preset(b, packs, "lab:hollow", 1271313, true, gameplay::ClimateTies::column,
                                                     false, server::GeneratorRevision::official).value();
        std::string places;
        for (const auto& [p, box] : old->initial_blocks({}, old->column({})))
            places += std::to_string(p.x) + ' ' + std::to_string(p.y) + ' ' + std::to_string(p.z) + ';';
        require(places == "7 189 9;8 189 8;9 189 6;9 189 7;", "revision 1: " + places);
    }
}

CIRCUIT_TEST("an isolated long sculk spread stops exactly fifteen horizontal cells away") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(game, contracts::portal_rules);
        Features f;
        f.files[f.shape] = R"({"type":"minecraft:y_clamped_gradient","from_y":231,"to_y":232,"from_value":1,"to_value":-1})";
        // The observed source at (39,232,7) has placement index 14.
        // Lower source points inside the solid slab leave no open surfaces.
        for (int i = 0; i <= 14; ++i) {
            auto modifiers = at_feature(7, 36 + 14 * i);
            modifiers.insert(1, R"({"type":"minecraft:rarity_filter","chance":8},)");
            f.place(4, "isolated" + std::to_string(i),
                    R"({"type":"minecraft:sculk_patch","config":{"charge_count":10,"amount_per_charge":32,
                       "growth_rounds":0,"spread_rounds":1,"catalyst_chance":0.5,"extra_rare_growths":0,
                       "spread_attempts":64}})", modifiers);
        }
        f.finish();
        const auto source = f.make(b,1271313).value();
        const auto west = source->column({1,-1});
        const auto ground = [&](int x, int z) { return name(source->palette()[west[cell(x,231,z)]]); };
        require(ground(27,-2) == "stone" && ground(28,-2) == "sculk" && ground(29,-2) == "sculk",
                "the (-12,-9) destination is outside, adjacent nearer cells are converted");
        const auto core = source->column({2,0});
        int converted = 0, coated = 0;
        for (int x = 32; x < 48; ++x) for (int z = 0; z < 16; ++z) {
            converted += name(source->palette()[core[cell(x,231,z)]]) == "sculk";
            coated += name(source->palette()[core[cell(x,232,z)]]) == "sculk_vein";
        }
        require(converted == 141 && coated == 54, "official column totals after 64 attempts");
    }
}
} // namespace
