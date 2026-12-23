// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/scenario.hpp"
#include "../support/spatial_jigsaw.hpp"
#include "../../src/server/density_preset.hpp"
#include "../../src/server/structure_fossil.hpp"
#include <cmath>

namespace circuit::test {
namespace {
// Both versions observed with fourteen copies of our asymmetric marker.
// Only its ID differs between draws. The game supplies no geometry here.
void fossils(DensityPack& pack, const VersionBundle& bundle, bool thin, bool cave = false) {
    jigsaw::spatial(pack, bundle);
    DensityPack source;
    jigsaw::write(source, bundle);
    const auto root = pack.root / "data/minecraft/structure/nether_fossils";
    std::filesystem::create_directories(root);
    for (int i = 1; i <= 14; ++i)
        std::filesystem::copy_file(source.root / jigsaw::template_name,
                                   root / ("fossil_" + std::to_string(i) + ".nbt"));
    for (const auto& name : jigsaw::sets) {
        const bool frame = name == "lab:frame";
        const std::string biome = frame ? "minecraft:plains" : "minecraft:desert";
        const std::string adaptation = thin ? "beard_thin" : "none";
        const std::string height = !cave ?
            R"({"type":"minecraft:uniform","min_inclusive":{"absolute":32},"max_inclusive":{"absolute":69}})" :
            frame ? R"({"type":"minecraft:uniform","min_inclusive":{"above_bottom":96},"max_inclusive":{"below_top":224}})" :
                    R"({"absolute":91})";
        pack.files["data/lab/worldgen/structure/" + name.substr(4) + ".json"] =
            R"({"type":"minecraft:nether_fossil","biomes":")" + biome + R"(","height":)" + height +
            R"(,"spawn_overrides":{},"terrain_adaptation":")" + adaptation + R"(","step":"underground_decoration"})";
        pack.files["data/lab/worldgen/structure_set/" + name.substr(4) + ".json"] =
            R"({"structures":[{"structure":")" + name + R"(","weight":1}],"placement":{"type":"minecraft:random_spread",)"
            R"("spacing":)" + std::to_string(cave ? 3 : 2) + R"(,"separation":1,"salt":14357921}})";
    }
    if (cave)
        pack.files[pack.shape] = R"({"type":"minecraft:range_choice","input":{"type":"minecraft:y_clamped_gradient",
            "from_y":-64,"to_y":256,"from_value":-64,"to_value":256},"min_inclusive":30,"max_exclusive":46,
            "when_in_range":-1,"when_out_of_range":{"type":"minecraft:y_clamped_gradient",
            "from_y":-64,"to_y":208,"from_value":1,"to_value":-1}})";
    pack.save();
}

auto generate(const DensityPack& pack, const VersionBundle& bundle, bool enabled = true) {
    return server::read_spatial_preset(bundle, jigsaw::load(bundle, pack), "lab:hollow", jigsaw::seed,
                                       true, ClimateTies::column, enabled);
}

std::optional<ColumnStructures> fresh(ChunkPos) { return {}; }

BlockState cell(const Terrain& terrain, BlockPos p) {
    const auto cells = terrain.column(chunk_of(p));
    const auto at = (p.y - terrain.shape().min_y) * 256 + (p.z & 15) * 16 + (p.x & 15);
    return terrain.palette()[cells.at(at)];
}

void child(const ColumnStructures& data, std::string_view name, int y, int index, std::string_view rotation) {
    const auto* saved = data.start(name);
    require(saved && saved->pieces.size() == 1 && saved->pieces[0].box.low.y == y &&
            saved->pieces[0].orientation == 2 && saved->pieces[0].id == "minecraft:nefos",
            "one underground piece at the unpainted anchor");
    protocol::Reader reader(data.bytes());
    const auto root = protocol::nbt::read_network(reader).value();
    const auto& payload = root.find("starts")->find(name)->find("Children")->items().front();
    require(payload.find("Rot")->text() == rotation &&
            payload.find("Template")->text() == "minecraft:nether_fossils/fossil_" + std::to_string(index) &&
            payload.find("TPY")->integer() == y, "rotation, template and signed anchor survive the metadata pass");
}

CIRCUIT_TEST("nether fossils use a raw survey and keep the adjusted reference box separate from the piece") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (bool thin : {false, true}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        fossils(pack, bundle, thin);
        const auto field = generate(pack, bundle).value();
        const auto& pass = field->structures();
        require(pass && !generate(pack, bundle, false).value()->structures(), "explicit staged source");
        const auto current = pass->column({}, fresh).value();
        child(current.index, "lab:frame", 47, 5, "COUNTERCLOCKWISE_90");
        const auto& box = current.index.start("lab:frame")->pieces.front().box;
        require(box.low == BlockPos{8,47,13} && box.high == BlockPos{11,48,15} && current.writes.empty(),
                "the nominal piece retains its own bounds and the block layer runs once");
        const auto edge = pass->column({0,1}, fresh).value();
        require(edge.origins.contains({0,0}) == thin, "only the thin footprint overlaps the south column");
        if (thin)
            require(!pass->column({0,1}, [](ChunkPos p) -> std::optional<ColumnStructures> {
                if (p == ChunkPos{}) return ColumnStructures{};
                return {};
            }), "an absent start in a saved neighbour cannot reappear through the expanded footprint");
        const auto west = pass->column({-1,4}, fresh).value();
        const auto& stage = west.origins.at({0,4});
        child(stage.structures(), "lab:frame", 47, 6, "CLOCKWISE_90");
        require(!cell(*field, {-3,48,79}).is_air() && cell(*field, {0,47,81}) != blocks::stone(),
                "both sides of the negative column edge sample the same rotated footprint");
        const auto resumed = pass->resume({0,4}, stage, [&](ChunkPos p) -> std::optional<ColumnStructures> {
            if (p == ChunkPos{0,4}) return stage.structures();
            if (p == ChunkPos{-1,4}) return west.index;
            return {};
        }).value();
        require(resumed.index == pass->column({0,4}, fresh).value().index, "deferred start finishes in either order");
    }
}

CIRCUIT_TEST("nether fossils scan down through solid ceilings and stop at the sea") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        fossils(pack, bundle, false, true);
        const auto dry = generate(pack, bundle).value();
        const auto& plan = dry->structures();
        child(plan->initial({-3,1}).value().structures(), "lab:frame", 29, 2, "NONE");
        child(plan->initial({1,3}).value().structures(), "lab:frame", 71, 14, "CLOCKWISE_180");
        child(plan->initial({0,1}).value().structures(), "lab:beam", 71, 12, "NONE");
        pack.replace(pack.settings, R"("sea_level":-64)", R"("sea_level":40)");
        pack.save();
        const auto wet = generate(pack, bundle).value();
        require(wet->structures()->predict({-3,1}).value().empty(), "lower cavity cannot be selected");
        child(wet->structures()->initial({1,3}).value().structures(), "lab:frame", 71, 14, "CLOCKWISE_180");
        pack.replace(jigsaw::frame, "above_bottom", "unknown");
        pack.save();
        require(!generate(pack, bundle), "unsupported height cannot silently change start positions");
        pack.replace(jigsaw::frame, "unknown", "above_bottom");
        pack.save();
        std::filesystem::remove(pack.root / "data/minecraft/structure/nether_fossils/fossil_13.nbt");
        require(!generate(pack, bundle), "all possible template draws must be available");
    }
}

CIRCUIT_TEST("a fossil floor must stand above sea level and template air leaves the support intact") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (int sea : {46, 47}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        fossils(pack, bundle, false);
        pack.replace(pack.settings, R"("sea_level":-64)", std::string(R"("sea_level":)") + std::to_string(sea));
        for (const auto& name : jigsaw::sets) {
            const auto key = "data/lab/worldgen/structure/" + name.substr(4) + ".json";
            pack.replace(key.c_str(),
                R"({"type":"minecraft:uniform","min_inclusive":{"absolute":32},"max_inclusive":{"absolute":69}})",
                R"({"absolute":48})");
        }
        pack.save();
        using protocol::nbt::Tag;
        using protocol::nbt::TagType;
        auto marker = Tag::compound();
        marker.set("DataVersion", Tag::int_(bundle.data_version));
        const auto coord = [](int x, int yz) {
            auto out = Tag::list(TagType::int_);
            for (const auto n : {x,yz,yz}) out.push(Tag::int_(n));
            return out;
        };
        marker.set("size", coord(2,1));
        marker.set("entities", Tag::list(TagType::compound));
        auto palette = Tag::list(TagType::compound);
        auto cells = Tag::list(TagType::compound);
        for (int i : {0,1}) {
            auto state = Tag::compound();
            state.set("Name", Tag::string(i ? "minecraft:air" : "minecraft:lime_concrete"));
            palette.push(std::move(state));
            auto block = Tag::compound();
            block.set("pos", coord(i,0));
            block.set("state", Tag::int_(i));
            cells.push(std::move(block));
        }
        marker.set("palette", std::move(palette));
        marker.set("blocks", std::move(cells));
        for (int i = 1; i <= 14; ++i)
            jigsaw::save(pack, "data/minecraft/structure/nether_fossils/fossil_" + std::to_string(i) + ".nbt", marker);
        const auto field = generate(pack, bundle).value();
        const auto start = field->structures()->column({}, fresh).value().index;
        require((start.start("lab:frame") != nullptr) == (sea == 46), "support strict sea threshold");
        if (sea == 46) {
            const auto& box = start.start("lab:frame")->pieces.front().box;
            const auto material = cell(*field, box.low);
            const auto other = cell(*field, box.high);
            require((material == blocks::stone()) != (other == blocks::stone()) &&
                    !material.is_air() && !other.is_air(), "the marker replaces one cell and ignores the other");
        }
    }
}

CIRCUIT_TEST("thin relief uses the distance to the footprint and clips both edges of a noise column") {
    std::vector<double> samples(32u * 256);
    const auto layer = [&](int dx, int dy) { return samples.at((dy + 16) * 256 + dx); };
    server::jigsaw::thin_relief({}, samples, {{0, 16, 0}, {1, 17, 0}}, 0);
    require(layer(0, -13) == 0. && layer(0, -12) > 0. && layer(0, 11) < 0. && layer(0, 12) == 0. &&
            layer(0, 0) == layer(1, 0) && layer(12, 0) < 0. && layer(13, 0) == 0.,
            "support is asymmetric vertically and extends eleven cells beyond each horizontal face");
    for (int dy : {-12, -7, -2, 0, 4, 11}) {
        const auto r = (dy + 17) % 10;
        const auto h = dy + .5;
        const auto w = r * r + h * h;
        const auto value = -.8 * h / std::sqrt(2 * w) * std::exp(-w / 16);
        require(std::abs(layer(1 + r, dy) - value) <= std::abs(value) * .01, "measured radial envelope");
    }
}
} // namespace
} // namespace circuit::test
