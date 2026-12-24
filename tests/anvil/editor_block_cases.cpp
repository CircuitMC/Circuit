// SPDX-License-Identifier: AGPL-3.0-only
#include "column_fixture.hpp"
#include "../support/scenario.hpp"
#include "../../src/server/editor_data.hpp"
#include <circuit/gameplay/editor_cell.hpp>
#include <circuit/server/anvil.hpp>

namespace {
using namespace circuit::test;
namespace fixture = circuit::test::column_fixture;
namespace anvil = circuit::server::anvil;
namespace ed = circuit::contracts::editor;

CIRCUIT_TEST("Anvil keeps structure blocks, jigsaw blocks and the structures of a world") {
    constexpr circuit::entity::Uuid space{72, 54};
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        WorldDump world;
        world.entity_namespace = space;
        world.next_entity_id = 1;
        auto& level = world.level(DimensionId::overworld);
        level.chunks.push_back({.pos = {0, 0}});
        level.next_block_entity_order = 2;
        ed::Structure s;
        s.name = "t:one"; s.author = "alice"; s.metadata = "m"; s.mode = ed::Mode::corner; s.offset = {-1, 2, 3}; s.size = {4, 5, 6};
        s.mirror = ed::Mirror::front_back; s.rotation = ed::Rotation::counterclockwise_90; s.integrity = .5f; s.seed = -3;
        s.ignore_entities = false; s.powered = s.show_air = true;
        ed::Jigsaw j;
        j.name = "t:me"; j.target = "t:in"; j.pool = "t:next"; j.final_state = "nope"; j.selection = 3; j.placement = -4; j.rollable = false;
        const auto add = [&](BlockPos pos, BlockState state, ed::Record record, std::uint64_t order) {
            level.blocks.emplace_back(pos, state.raw());
            BlockEntity box{};
            box.kind = BlockType::other;
            box.editor = std::move(record);
            box.order = order;
            level.block_entities.emplace_back(pos, std::move(box));
        };
        add({3, 70, 3}, editor_cell::with_mode(s.mode), ed::Record(s), 0);
        add({7, 70, 3}, registry_block("jigsaw"), ed::Record(j), 1);
        ed::Template t;
        t.size = {1, 1, 1};
        t.author = "?";
        t.palettes = {{blocks::stone().raw()}};
        t.cells = {{0, 0, 0, 0}};
        require(world.templates.store("t:one", std::make_shared<const ed::Template>(t)), "a structure");
        fixture::Directory dir;
        const auto path = dir.root / "core";
        const auto saved = anvil::export_world(world, bundle, path, {.expected_entity_namespace = space});
        require(saved.has_value(), saved ? "" : saved.error());
        const auto column = fixture::read(path);
        const auto& row = column.find("block_entities")->items().at(0);
        require(row.find("mode")->text() == "CORNER" && row.find("rotation")->text() == "COUNTERCLOCKWISE_90" &&
                bool(row.find("strict")) == (bundle.protocol == 772) && row.find("powered"), "the official fields");
        const auto cold = anvil::import_world(path, bundle, {.entity_namespace = space, .read_flat_biome = true});
        require(cold.has_value(), cold ? "" : cold.error());
        const auto& boxes = cold->state.overworld().block_entities;
        require(boxes.size() == 2 && boxes[0].second.editor.structure() && *boxes[0].second.editor.structure() == s &&
                boxes[1].second.editor.jigsaw() && *boxes[1].second.editor.jigsaw() == j, "the same fields");
        const auto back = cold->state.templates.find("t:one");
        require(back && back->size == t.size && back->cells == t.cells && back->palettes == t.palettes, "the same structure");
    }
}

CIRCUIT_TEST("structures whose names are no file names do not stop an export") {
    constexpr circuit::entity::Uuid space{72, 54};
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        WorldDump world;
        world.entity_namespace = space;
        world.next_entity_id = 1;
        world.level(DimensionId::overworld).chunks.push_back({.pos = {0, 0}});
        ed::Template t;
        t.size = {1, 1, 1};
        t.palettes = {{blocks::stone().raw()}};
        t.cells = {{0, 0, 0, 0}};
        const auto value = std::make_shared<const ed::Template>(t);
        // As redstone saves them.
        for (const auto& name : {std::string("t:a"), std::string("t:a.nbt/b"), "t:" + std::string(300, 'y'), std::string("t:z")})
            require(world.templates.store(name, value), "a structure in memory");
        fixture::Directory dir;
        const auto path = dir.root / "core";
        const auto saved = anvil::export_world(world, bundle, path, {.expected_entity_namespace = space});
        require(saved.has_value(), saved ? "" : saved.error());
        const auto skipped = std::ranges::count_if(saved->notes, [](const auto& n) { return n.contains("was not written"); });
        require(skipped == 2, "both are named in the report");
        const auto cold = anvil::import_world(path, bundle, {.entity_namespace = space, .read_flat_biome = true});
        require(cold && cold->state.templates.entries().size() == 2 && cold->state.templates.find("t:a") && cold->state.templates.find("t:z"),
                "the others are there");
    }
}
} // namespace
