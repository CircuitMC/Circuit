// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/scenario.hpp"
#include "../support/spatial_jigsaw.hpp"
#include "../../src/server/density_preset.hpp"
#include "../../src/server/structure_treasure.hpp"
#include <circuit/gameplay/physics.hpp>

namespace circuit::test {
namespace {
void sites(DensityPack& pack, const VersionBundle& bundle, int sea = -64, bool together = false, bool vertical = false) {
    jigsaw::spatial(pack, bundle, vertical);
    if (sea != -64) pack.replace(pack.settings, R"("sea_level":-64)", std::string(R"("sea_level":)") + std::to_string(sea));
    for (const auto& id : jigsaw::sets) {
        const auto name = id.substr(4);
        const std::string biome = together ? R"(["minecraft:plains","minecraft:desert"])" :
            name == "beam" ? R"("minecraft:desert")" : R"("minecraft:plains")";
        pack.files["data/lab/worldgen/structure/" + name + ".json"] =
            R"({"type":"minecraft:buried_treasure","biomes":)" + biome +
            R"(,"step":"underground_structures","spawn_overrides":{}})";
        pack.files["data/lab/worldgen/structure_set/" + name + ".json"] =
            R"({"structures":[{"structure":")" + id + R"(","weight":1}],"placement":{"type":"minecraft:random_spread",)"
            R"("spacing":1,"separation":0,"salt":0,"locate_offset":[9,0,9]}})";
    }
    pack.save();
}

auto terrain(const DensityPack& pack, const VersionBundle& bundle, bool enable = true) {
    return server::read_spatial_preset(bundle, jigsaw::load(bundle, pack), "lab:hollow", jigsaw::seed,
                                       true, ClimateTies::column, enable);
}

std::optional<ColumnStructures> none(ChunkPos) { return {}; }

int height(const ColumnStructures& index, std::string_view key, ChunkPos pos) {
    const auto* entry = index.start(key);
    require(entry && entry->pieces.size() == 1, "one treasure marker");
    const auto& marker = entry->pieces.front();
    const auto p = marker.box.low;
    require(marker.id == "minecraft:btp" && marker.orientation == -1 && marker.depth == 0 &&
            marker.box.high == p && p.x == pos.x * 16 + 9 && p.z == pos.z * 16 + 9,
            "treasure occupies a single point at the locate offset");
    return p.y;
}

void chest(const Terrain& source, BlockPos pos, std::int64_t seed, Direction front = Direction::east) {
    const auto key = chunk_of(pos);
    const auto cells = source.column(key);
    const auto objects = source.initial_blocks(key, cells);
    const auto i = (pos.y - source.shape().min_y) * 256 + (pos.z & 15) * 16 + (pos.x & 15);
    require(objects.size() == 1 && objects.contains(pos) && source.palette()[cells.at(i)] == blocks::chest(front),
            "one chest at the decorated site");
    const auto& box = objects.at(pos);
    require(box.valid_loot() && box.loot.id() == "minecraft:chests/buried_treasure" && box.loot.seed == seed,
            "defer the exact signed decoration seed without opening the box");
}

CIRCUIT_TEST("buried treasure separates its marker from the final chest in dry and submerged columns") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (int sea : {-64, 60}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        sites(pack, bundle, sea);
        const auto source = Terrain::cache_columns(terrain(pack, bundle).value());
        const auto& pass = source->structures();
        require(pass && !terrain(pack, bundle, false).value()->structures(), "honour the structure switch");
        const auto marker = pass->initial({}).value();
        require(height(marker.structures(), "lab:frame", {}) == 90, "unplaced marker height");
        const auto final = pass->column({}, none).value();
        require(height(final.index, "lab:frame", {}) == 48 && final.writes.empty(),
                "the structure layer owns the edits");
        const auto resumed = pass->resume({}, marker, [&](ChunkPos p) -> std::optional<ColumnStructures> {
            if (p == ChunkPos{}) return marker.structures();
            return {};
        }).value();
        require(resumed.index == final.index, "decorating a saved start changes its height exactly once");
        chest(*source, {-7,48,9}, -5413294443091972432LL);
        chest(*source, {9,48,9}, -5686371305500829506LL);
        const auto cells = source->column({});
        const auto at = [&](int x, int y, int z) {
            const auto state = source->palette()[cells.at((y + 64) * 256 + z * 16 + x)];
            return gameplay::physics::registry_state_of(state);
        };
        const auto sand = registry::find_block(bundle.schema.content_release, "minecraft:sand");
        require(sand.has_value(), "sand material");
        for (auto d : {Direction::north, Direction::south, Direction::east, Direction::west, Direction::up}) {
            const auto p = BlockPos{9,48,9}.relative(d);
            require(at(p.x,p.y,p.z) == registry::block(*sand).default_state, "seal all five exposed faces with sand");
        }
    }
}

CIRCUIT_TEST("buried treasure consumes the full underground registry order even for inactive structures") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        sites(pack, bundle);
        const auto entry = pack.files.at(jigsaw::frame);
        for (const auto name : {"lab/abc", "lab/cc", "lab/before", "zzz/a", "zzz/e", "zzz/frame", "zzz/beam"}) {
            const std::string_view label{name};
            const auto split = label.find('/');
            pack.files["data/" + std::string(label.substr(0, split)) + "/worldgen/structure/" +
                std::string(label.substr(split + 1)) + ".json"] = entry;
        }
        pack.save();
        const auto order = server::jigsaw::underground_order(jigsaw::load(bundle, pack));
        require(order.at("lab:beam") == 2 && order.at("lab:frame") == 8, "path precedes namespace in the sort");
        const auto field = terrain(pack, bundle).value();
        chest(*field, {9,48,9}, -6910416729230523609LL);
        chest(*field, {-7,48,9}, -5417522921895063370LL);
    }
}

CIRCUIT_TEST("coincident treasure starts retain both pieces and the first inventory") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        sites(pack, bundle, -64, true);
        pack.replace(pack.settings, R"("sequence":[])", R"("sequence":[{"type":"minecraft:condition",
            "if_true":{"type":"minecraft:y_above","anchor":{"absolute":44},
            "surface_depth_multiplier":0,"add_stone_depth":false},"then_run":{"type":"minecraft:block",
            "result_state":{"Name":"minecraft:sand"}}}])");
        pack.save();
        const auto source = terrain(pack, bundle).value();
        const auto complete = source->structures()->column({}, none).value();
        require(height(complete.index, "lab:frame", {}) == 44 && height(complete.index, "lab:beam", {}) == 44,
                "two pieces can select the same supporting stone");
        chest(*source, {9,44,9}, -5975036184150319892LL);
    }
}

CIRCUIT_TEST("buried treasure reads the biome of the last solid quart before painting or filling the sea") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (int floor : {47, 48}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        sites(pack, bundle, floor == 47 ? 60 : -64, false, true);
        pack.replace(pack.settings, R"("from_y":40,"to_y":54,"from_value":-1,"to_value":1)",
            R"("from_y":43,"to_y":49,"from_value":-0.25,"to_value":0.25)");
        if (floor == 48) pack.replace(pack.shape, R"("to_y":160)", R"("to_y":162)");
        pack.save();
        const auto source = terrain(pack, bundle).value();
        const auto current = source->structures()->column({}, none).value();
        require(height(current.index, floor == 47 ? "lab:frame" : "lab:beam", {}) == floor + 1,
                "different eligibility on the two sides of a quart boundary");
        chest(*source, {9,floor+1,9}, floor == 47 ? -5686371305500829506LL : -5975036184150319892LL);
    }
}

CIRCUIT_TEST("an earlier feature changes the burial depth and transparent faces affect orientation") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        sites(pack, bundle);
        for (const auto* biome : {DensityPack::plains, "data/minecraft/worldgen/biome/desert.json"})
            pack.replace(biome, "[[],[],[],[],[],[],[],[],[],[],[]]",
                         R"([[],[],["lab:red_sandstone","lab:glass"],[],[],[],[],[],[],[],[]])");
        for (const std::string name : {"red_sandstone","glass"}) {
            pack.files["data/lab/worldgen/configured_feature/" + name + ".json"] =
                R"({"type":"minecraft:simple_block","config":{"to_place":{"type":"minecraft:simple_state_provider",)"
                R"("state":{"Name":"minecraft:)" + name + R"("}}}})";
            pack.files["data/lab/worldgen/placed_feature/" + name + ".json"] =
                R"({"feature":"lab:)" + name + R"(","placement":[{"type":"minecraft:fixed_placement","positions":[)" +
                (name == "glass" ? R"([8,47,9]]}]})" : R"([9,47,9]]}]})");
        }
        pack.save();
        const auto source = terrain(pack, bundle).value();
        chest(*source, {9,47,9}, -5686371305500829506LL, Direction::west);
        const auto cells = source->column({});
        const auto at = [&](int x, int y) {
            return source->palette()[cells.at((y + 64) * 256 + 9 * 16 + x)];
        };
        require(at(8,47) == blocks::glass() && gameplay::physics::registry_state_of(at(9,48)) ==
                registry::block(*registry::find_block(bundle.schema.content_release, "minecraft:red_sandstone")).default_state,
                "red sandstone is a cap, glass remains to the west");
    }
}

CIRCUIT_TEST("a buried treasure site with no supporting material stays searchable without an invented chest") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        sites(pack, bundle);
        pack.replace(pack.settings, "minecraft:stone", "minecraft:netherrack");
        pack.save();
        const auto source = terrain(pack, bundle).value();
        const auto complete = source->structures()->column({}, none).value();
        require(height(complete.index, "lab:frame", {}) == 90 &&
                source->initial_blocks({}, source->column({})).empty(), "no valid backing, no chest");
        pack.replace(jigsaw::frame, R"("spawn_overrides":{})", R"("spawn_overrides":{},"extra":false)");
        pack.save();
        require(!terrain(pack, bundle), "do not ignore an unknown placement option");
    }
}
} // namespace
} // namespace circuit::test
