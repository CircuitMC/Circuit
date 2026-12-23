// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/scenario.hpp"
#include "../support/igloo_pack.hpp"
#include "../../src/server/ship_template.hpp"
#include "../../src/server/structure_resource.hpp"
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/structure_window.hpp>
#include <circuit/storage/checkpoint.hpp>

namespace circuit::test {
namespace {
namespace snow = igloo_sample;
using snow::Mode;
using ship_sample::make;
using ship_sample::empty;

const StructureStart& igloo(const ColumnStructures& index) {
    const auto* start = index.start("lab:frame");
    require(start && start->valid() && std::ranges::all_of(start->pieces, [](const auto& p) {
        return p.id == "minecraft:iglu" && p.depth == 0 && p.orientation == 2;
    }), "the reference resolves to an igloo");
    return *start;
}

std::string_view material(const Terrain& terrain, BlockPos point) {
    const auto cells = terrain.column(chunk_of(point));
    const auto i = (point.y - terrain.shape().min_y) * 256 + (point.z & 15) * 16 + (point.x & 15);
    const auto raw = physics::registry_state_of(terrain.palette()[cells.at(i)]);
    require(raw.has_value(), "placed state");
    return registry::game_name(registry::block_of(*raw).value());
}

CIRCUIT_TEST("igloo rotation and cellar depth share the front step while the template anchors stay fixed") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (int sea : {-64,60}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        snow::populate(pack, bundle, Mode::solid, sea);
        const auto world = Terrain::cache_columns(make(pack, bundle).value());
        const auto pass = world->structures();
        const auto y = sea > 0 ? 59 : 47;
        const auto roof = pass->column({},empty).value();
        require(igloo(roof.index).pieces.size() == 1 &&
                igloo(roof.index).pieces.back().box == StructureBox{{0,y,3},{6,y+4,10}}, "roof without shaft");
        for (const auto& [z,count] : std::array<std::pair<int,int>,4>{{{-2,12},{-4,10},{0,7},{2,6}}}) {
            const ChunkPos key{-2,z};
            const auto origin = pass->initial(key).value();
            const auto& before = igloo(origin.structures()).pieces;
            require(std::ssize(before) == count && before.back().box.low.y == 90 &&
                    before.front().box.low.y == 90 - count*3, "unplaced marker ranges");
            const auto placed = ship_sample::resume(*pass, key, origin).value();
            const auto& after = igloo(placed.index).pieces;
            require(after.size() == before.size() && placed.writes.empty(), "no late decoration pass");
            for (std::size_t k = 0; k < before.size(); ++k)
                require(after[k].box.low.y == before[k].box.low.y + y - 90 &&
                        after[k].box.high.y == before[k].box.high.y + y - 90, "consistent offsets");
            require(material(*world, {-29,y,16*z+5}) == "snow_block", "solid floor seals the entrance");
        }
        const BlockPos chest{-24,y-35,-29};
        const auto column = chunk_of(chest);
        const auto boxes = world->initial_blocks(column,world->column(column));
        const auto& box = boxes.at(chest);
        require(box.valid_loot() && box.loot.id() == "minecraft:chests/igloo_chest" &&
                box.loot.seed == -1936136640567968934LL && box.slots.size() == 27 &&
                material(*world,chest.relative(Direction::up)) == "air", "clipped chest marker becomes air");
    }
}

CIRCUIT_TEST("a ladder or an air shaft leaves the measured entrance uncovered") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (const auto mode : {Mode::ladder, Mode::open}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        snow::populate(pack, bundle, mode);
        const auto world = make(pack,bundle).value();
        require(material(*world,{-29,47,-27}) == "lime_stained_glass", "no cover over a shaft");
        require(material(*world,{3,47,5}) == "snow_block", "roof without lower sections");
        require(material(*world,{-29,46,-27}) == (mode == Mode::open ? "air" : "ladder"),
                "the supporting material is still present");
    }
}

CIRCUIT_TEST("a neighbouring igloo slice settles only the sections reaching that column") {
    constexpr ChunkPos owner{-2,0}, edge{-3,0};
    constexpr auto level = DimensionId::overworld;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        snow::populate(pack, bundle);
        const auto world = make(pack,bundle).value();
        const auto pass = world->structures();
        const auto adjacent = pass->column(edge,empty).value();
        const auto& partial = adjacent.origins.at(owner);
        const auto& pieces = igloo(partial.structures()).pieces;
        require(pieces.size() == 7 && pieces[0].box.low.y == 26 && pieces[1].box.low.y == 87 &&
                pieces.back().box.low.y == 47, "the shaft is still a marker");
        const auto boxes = world->initial_blocks(edge,world->column(edge));
        require(boxes.at({-34,27,7}).loot.seed == -819588315434170042LL, "the adjacent stream owns the chest");
        const auto expected = pass->column(owner, empty).value().index;
        const auto resumed = ship_sample::resume(*pass, owner, partial).value();
        require(resumed.index == expected, "the complete index is independent of the first slice");
        const auto initial = pass->initial(owner).value();
        const auto lookup = [&](ChunkPos p) -> std::optional<ColumnStructures> {
            if (p == owner) return initial.structures();
            return {};
        };
        auto update = pass->column(edge,lookup).value();
        std::size_t budget = 8u<<20;
        const auto prior = [&](ChunkPos p) { return p == owner ? &initial : nullptr; };
        auto illegal = update;
        illegal.adjustments.at(owner).igloos.at("lab:frame")[1] = 44;
        require(!illegal.prepare(bundle,level,edge,lookup,prior,budget), "the other column owns this shaft");
        illegal = update;
        illegal.adjustments.at(owner).igloos.at("lab:frame")[0]++;
        require(!illegal.prepare(bundle,level,edge,lookup,prior,budget), "different offsets refused");
        require(update.prepare(bundle,level,edge,lookup,prior,budget) &&
                update.adjustments.at(owner).pending == partial, "pending change retains the entire original record");
    }
}

CIRCUIT_TEST("igloo templates bind their contents and reject unrepresentable residents and markers") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        for (auto mode : {Mode::occupied, Mode::wrong_extent, Mode::missing, Mode::bad_marker}) {
            DensityPack pack;
            snow::populate(pack, bundle, mode);
            require(!make(pack,bundle), "reject missing or unsupported section data");
        }
        DensityPack pack;
        snow::populate(pack, bundle, Mode::furnace);
        const auto world = make(pack,bundle).value();
        const auto boxes = world->initial_blocks({},world->column({}));
        const auto& oven = boxes.at({3,48,5});
        require(oven.kind == BlockType::furnace && oven.slots.size() == 3 && !oven.lit_time &&
                !oven.cook_time && oven.recipes_used.empty(), "structured inactive furnace");
    }
}

CIRCUIT_TEST("the basement sign of a built-in igloo has the lines that official servers save") {
    // Black-box servers of both releases placed the template and generated
    // six basements. Every saved sign had plain lines, no filtered copy, no
    // wax and black text without a glow.
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto* jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto packs = data::DataPacks::load(bundle, {jar, {}},
            [](std::string_view, std::string_view) -> std::optional<bool> { return true; }).value();
        const std::string name = "minecraft:igloo/bottom";
        const auto root = server::template_nbt::load(bundle, packs, name, server::template_nbt::read_root).value();
        const auto hull = server::jigsaw::load_igloo(bundle, packs, name,
                                                     server::template_nbt::coordinates(root.find("size")).value());
        int signs = 0;
        for (const auto& cell : hull->cells) {
            if (!cell.object || !cell.object->sign) continue;
            ++signs;
            const auto& text = *cell.object->sign;
            require(text.front.lines == std::array<std::string, 4>{"", "<----", "---->", ""} &&
                    text.back.lines == std::array<std::string, 4>{} && !text.waxed && !text.front.glowing &&
                    !text.back.glowing && text.front.color == 15 && text.back.color == 15, "recorded sign");
        }
        require(signs == 1, "one sign in the basement");
    }
}
} // namespace
} // namespace circuit::test
