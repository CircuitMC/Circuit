// SPDX-License-Identifier: AGPL-3.0-only
#include "column_fixture.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/campfire.hpp>
#include <circuit/server/anvil.hpp>

namespace {
using namespace circuit::test;
namespace fixture = circuit::test::column_fixture;
namespace anvil = circuit::server::anvil;
using fixture::Tag;
using fixture::TagType;

CIRCUIT_TEST("Anvil campfires retain slot indices, progress after ejection and clocks independent of occupancy") {
    constexpr BlockPos at{0, 0, 0};
    constexpr circuit::entity::Uuid space{15, 14};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (auto name : {"campfire", "soul_campfire"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto type = registry::find_block(bundle.schema.content_release, name).value();
        WorldDump world;
        world.entity_namespace = space;
        world.next_entity_id = 1;
        auto& level = world.level(DimensionId::overworld);
        level.chunks.push_back({.pos = {0, 0}});
        level.blocks.emplace_back(at, BlockState::registered(registry::block(type).default_state).raw());
        level.next_block_entity_order = 1;
        auto& be = level.block_entities.emplace_back(at, BlockEntity{}).second;
        be.kind = BlockType::other;
        be.slots.resize(4);
        be.slots[1] = {items::cod, 2};
        be.slots[3] = {items::beef, 1};
        auto& times = be.campfire.emplace();
        times.progress = {600, 5, INT32_MIN, INT32_MAX};
        times.total = {600, 600, -3, 1};
        const anvil::ExportOptions out{.expected_entity_namespace = space};
        const anvil::ImportOptions in{.entity_namespace = space, .read_flat_biome = true};
        fixture::Directory dir;
        const auto path = dir.root / "stored";
        const auto saved = anvil::export_world(world, bundle, path, out);
        require(saved.has_value(), saved ? "" : saved.error());
        const auto column = fixture::read(path);
        const auto& row = column.find("block_entities")->items().at(0);
        require(*row.find("id") == Tag::string("minecraft:campfire") &&
                *row.find("CookingTimes") == Tag::int_array({600, 5, INT32_MIN, INT32_MAX}) &&
                *row.find("CookingTotalTimes") == Tag::int_array({600, 600, -3, 1}), "saved integer arrays");
        const auto& food = row.find("Items")->items();
        require(food.size() == 2 && *food[0].find("Slot") == Tag::byte(1) &&
                *food[1].find("Slot") == Tag::byte(3), "sparse items");
        const auto loaded = anvil::import_world(path, bundle, in);
        require(loaded && loaded->state.overworld().block_entities.at(0).second == be, "typed round trip");
        auto sample = fixture::basic(bundle.data_version);
        for (const auto& part : column.find("sections")->items()) {
            if (part.find("Y")->integer() != 0) continue;
            auto section = Tag::compound();
            section.set("Y", Tag::byte(0));
            section.set("block_states", *part.find("block_states"));
            sample.set("sections", Tag::list(TagType::compound)).push(std::move(section));
        }
        auto trial = row;
        trial.set("CookingTimes", Tag::int_array({100, 3}));
        trial.set("CookingTotalTimes", Tag::int_array({15, 3, 600, 2, 98}));
        sample.set("block_entities", Tag::list(TagType::compound)).push(trial);
        fixture::write(path, sample);
        const auto sized = anvil::import_world(path, bundle, in);
        times.progress = {100, 3, 0, 0};
        times.total = {15, 3, 600, 2};
        require(sized && sized->state.overworld().block_entities.at(0).second == be, "short and long arrays");
        trial.set("CookingTimes", Tag::string("new encoding"));
        sample.set("block_entities", Tag::list(TagType::compound)).push(trial);
        fixture::write(path, sample);
        const auto opaque = anvil::import_world(path, bundle, in);
        require(opaque && !opaque->state.overworld().block_entities.at(0).second.campfire,
                "unknown encoding does not create an active inventory");
        const auto restored = dir.root / "opaque";
        require(anvil::export_world(opaque->state, bundle, restored, out).has_value(), "opaque export");
        const auto again = fixture::read(restored);
        require(*again.find("block_entities")->items().at(0).find("CookingTimes") == Tag::string("new encoding"),
                "retained extension");
    }
}
} // namespace
