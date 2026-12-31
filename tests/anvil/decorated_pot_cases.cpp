// SPDX-License-Identifier: AGPL-3.0-only
#include "column_fixture.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/decorated_pot.hpp>
#include <circuit/server/anvil.hpp>

namespace {
using namespace circuit::test;
namespace fixture = circuit::test::column_fixture;
namespace anvil = circuit::server::anvil;
using fixture::Tag;
using fixture::TagType;

CIRCUIT_TEST("Anvil hearts preserve both signed halves of the guardian UUID") {
    constexpr BlockPos at{0, 0, 0};
    constexpr circuit::entity::Uuid space{15, 14};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool linked : {false,true}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto type = registry::find_block(bundle.schema.content_release, "creaking_heart").value();
        WorldDump world;
        world.entity_namespace = space;
        world.next_entity_id = 1;
        auto& level = world.level(DimensionId::overworld);
        level.chunks.push_back({.pos = {0, 0}});
        level.blocks.emplace_back(at, BlockState::registered(registry::block(type).default_state).raw());
        level.next_block_entity_order = 1;
        auto& be = level.block_entities.emplace_back(at, BlockEntity{}).second;
        be.kind = BlockType::other;
        auto& h = be.heart.edit();
        if (linked) h = Heart{0xfedcba9876543210ULL,0x0000000180000000ULL};
        fixture::Directory dir;
        const auto path = dir.root / "stored";
        const auto saved = anvil::export_world(world, bundle, path, {.expected_entity_namespace = space});
        require(saved.has_value(), saved ? "" : saved.error());
        const auto column = fixture::read(path);
        const auto& row = column.find("block_entities")->items().at(0);
        require(row.find("id") && row.find("id")->text() == "minecraft:creaking_heart" &&
                bool(row.find("components")) == (bundle.protocol == 772) &&
                bool(row.find("creaking")) == linked, "only a linked heart publishes its UUID");
        if (linked) {
            const auto& words = row.find("creaking")->array();
            require(words.size() == 4 && words[0] == -19088744 && words[1] == 1985229328 &&
                    words[2] == 1 && words[3] == INT32_MIN,"signed word order");
        }
        const auto loaded = anvil::import_world(path, bundle, {.entity_namespace = space, .read_flat_biome = true});
        require(loaded && loaded->state.overworld().block_entities.at(0).second == be, "typed cold start");
    }
}

CIRCUIT_TEST("Anvil hives preserve a sparse nest beside a tagged nectar carrier on both releases") {
    constexpr BlockPos at{0, 0, 0};
    constexpr circuit::entity::Uuid space{15, 14};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (auto name : {"bee_nest","beehive"}) {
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
        auto& hive = be.hive.edit();
        hive.flower = BlockPos{4,-31,7};
        hive.bees.emplace_back().ticks = 417;
        auto& carrier = hive.bees.emplace_back();
        carrier.fields = apiary::Bee::regular | apiary::Bee::tags_field;
        carrier.tags = {"mount"};
        carrier.nectar = true;
        carrier.health = 7.5f;
        carrier.age = -500;
        carrier.ticks = 41;
        carrier.minimum = 2400;
        fixture::Directory dir;
        const auto path = dir.root / "stored";
        const auto saved = anvil::export_world(world, bundle, path, {.expected_entity_namespace = space});
        require(saved.has_value(), saved ? "" : saved.error());
        const auto column = fixture::read(path);
        const auto& row = column.find("block_entities")->items().at(0);
        require(row.find("id") && row.find("id")->text() == "minecraft:beehive" &&
                bool(row.find("components")) == (bundle.protocol == 772) &&
                row.find("bees") && row.find("bees")->items().size() == 2, "public hive schema");
        const auto& list = row.find("bees")->items();
        require(list[0].find("entity_data")->keys().size() == 1 &&
                list[1].find("entity_data")->find("HasNectar")->integer() == 1 &&
                !list[1].find("entity_data")->find("UUID"), "identity and world motion do not follow a resident");
        const auto loaded = anvil::import_world(path, bundle, {.entity_namespace = space, .read_flat_biome = true});
        require(loaded && loaded->state.overworld().block_entities.at(0).second == be, "typed cold start");
    }
}

CIRCUIT_TEST("Anvil hives keep the name and the effects of a bee as the official servers write them") {
    // Recorded with probe creatures/bee_hive.
    constexpr BlockPos at{0, 0, 0};
    constexpr circuit::entity::Uuid space{15, 14};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto type = registry::find_block(bundle.schema.content_release, "bee_nest").value();
        WorldDump world;
        world.entity_namespace = space;
        world.next_entity_id = 1;
        auto& level = world.level(DimensionId::overworld);
        level.chunks.push_back({.pos = {0, 0}});
        level.blocks.emplace_back(at, BlockState::registered(registry::block(type).default_state).raw());
        level.next_block_entity_order = 1;
        auto& be = level.block_entities.emplace_back(at, BlockEntity{}).second;
        be.kind = BlockType::other;
        auto& bee = be.hive.edit().bees.emplace_back();
        bee.fields = apiary::Bee::regular | apiary::Bee::extra_field;
        bee.minimum = 2400;
        bee.name = named(items::name_tag, 1, "Buzz", 0, bundle.protocol).components;
        bee.name_visible = bee.glowing = true;
        bee.frozen = 100;
        bee.effects = {{9, {{1, 3999, false, false, false}}}};
        fixture::Directory dir;
        const auto path = dir.root / "stored";
        const auto saved = anvil::export_world(world, bundle, path, {.expected_entity_namespace = space});
        require(saved.has_value(), saved ? "" : saved.error());
        const auto column = fixture::read(path);
        const auto& data = *column.find("block_entities")->items().at(0).find("bees")->items().at(0).find("entity_data");
        require(data.find("CustomName") && data.find("CustomName")->text() == (bundle.protocol == 769 ? "\"Buzz\"" : "Buzz") &&
                data.find("CustomNameVisible")->integer() == 1 && data.find("Glowing")->integer() == 1 &&
                data.find("TicksFrozen")->integer() == 100, "the name of the release");
        const auto& effect = data.find("active_effects")->items().at(0);
        require(effect.find("id")->text() == "minecraft:regeneration" && effect.find("duration")->integer() == 3999 &&
                effect.find("amplifier")->integer() == 1 && effect.find("show_particles")->integer() == 0 &&
                effect.find("show_icon")->integer() == 0 && !effect.find("ambient"), "the effect of the recording");
        const auto loaded = anvil::import_world(path, bundle, {.entity_namespace = space, .read_flat_biome = true});
        require(loaded && loaded->state.overworld().block_entities.at(0).second == be, "typed cold start");
    }
}

CIRCUIT_TEST("Anvil brushable data preserves sealed loot or revealed items without private progress") {
    constexpr BlockPos at{0, 0, 0};
    constexpr circuit::entity::Uuid space{15, 14};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (int mode : {0, 1, 2}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto type = registry::find_block(bundle.schema.content_release, "suspicious_gravel").value();
        WorldDump world;
        world.entity_namespace = space;
        world.next_entity_id = 1;
        auto& level = world.level(DimensionId::overworld);
        level.chunks.push_back({.pos = {0, 0}});
        level.blocks.emplace_back(at, BlockState::registered(registry::block(type).default_state).raw());
        level.next_block_entity_order = 1;
        auto& be = level.block_entities.emplace_back(at, BlockEntity{}).second;
        be.kind = BlockType::other;
        Excavation e;
        if (mode == 1) e = {{}, "minecraft:archaeology/ocean_ruin_cold", -108};
        if (mode == 2) e = {{items::emerald, 2}, {}, 0, 2, Direction::up, 12, 42};
        be.treasure = Brushable{e};
        fixture::Directory dir;
        const auto path = dir.root / "stored";
        const auto saved = anvil::export_world(world, bundle, path, {.expected_entity_namespace = space});
        require(saved.has_value(), saved ? "" : saved.error());
        const auto column = fixture::read(path);
        const auto& row = column.find("block_entities")->items().at(0);
        require(row.find("id") && row.find("id")->text() == "minecraft:brushable_block" &&
                !row.find("hit_direction") && bool(row.find("item")) == (mode == 2) &&
                bool(row.find("LootTable")) == (mode == 1) && bool(row.find("LootTableSeed")) == (mode == 1),
                "the saved source excludes the network face");
        const auto loaded = anvil::import_world(path, bundle, {.entity_namespace = space, .read_flat_biome = true});
        if (mode == 2) be.treasure = Brushable{Excavation{e.item}};
        require(loaded && loaded->state.overworld().block_entities.at(0).second == be, "typed cold start");
    }
}

CIRCUIT_TEST("Anvil decorated pots store the lower-case item and ordered sherds without an Items queue") {
    constexpr BlockPos at{0, 0, 0};
    constexpr circuit::entity::Uuid space{15, 14};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool plain : {false, true}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto type = registry::find_block(bundle.schema.content_release, "decorated_pot").value();
        WorldDump world;
        world.entity_namespace = space;
        world.next_entity_id = 1;
        auto& level = world.level(DimensionId::overworld);
        level.chunks.push_back({.pos = {0, 0}});
        level.blocks.emplace_back(at, BlockState::registered(registry::block(type).default_state).raw());
        level.next_block_entity_order = 1;
        auto& be = level.block_entities.emplace_back(at, BlockEntity{}).second;
        be.kind = BlockType::other;
        be.slots.resize(1);
        be.pot_sherds = brick_sides;
        if (!plain) {
            be.pot_sherds = PotSides{items::angler_pottery_sherd, items::brick,
                                     items::miner_pottery_sherd, items::heart_pottery_sherd};
            be.slots[0] = {items::apple, 3};
        }
        const anvil::ExportOptions out{.expected_entity_namespace = space};
        const anvil::ImportOptions in{.entity_namespace = space, .read_flat_biome = true};
        fixture::Directory dir;
        const auto path = dir.root / "stored";
        const auto saved = anvil::export_world(world, bundle, path, out);
        require(saved.has_value(), saved ? "" : saved.error());
        const auto column = fixture::read(path);
        const auto& row = column.find("block_entities")->items().at(0);
        require(!row.find("Items") && *row.find("id") == Tag::string("minecraft:decorated_pot"), "typed tile");
        if (plain) require(!row.find("item") && !row.find("sherds"), "plain and empty fields omitted");
        else {
            const auto* faces = row.find("sherds");
            const auto* item = row.find("item");
            require(faces && faces->element() == TagType::string && faces->items().size() == 4 &&
                    faces->items()[0].text() == "minecraft:angler_pottery_sherd" &&
                    faces->items()[1].text() == "minecraft:brick" &&
                    faces->items()[2].text() == "minecraft:miner_pottery_sherd" &&
                    faces->items()[3].text() == "minecraft:heart_pottery_sherd", "saved side order");
            require(item && item->find("id")->text() == "minecraft:apple" &&
                    *item->find("count") == Tag::int_(3), "a single compound retains the stack");
        }
        const auto loaded = anvil::import_world(path, bundle, in);
        require(loaded && loaded->state.overworld().block_entities.at(0).second == be, "typed round trip");
        if (!plain) continue;

        // Extension fields cannot be discarded when a future block entity
        // shares the same id as a currently supported one.
        auto sample = fixture::basic(bundle.data_version);
        for (const auto& part : column.find("sections")->items()) {
            if (part.find("Y")->integer() != 0) continue;
            auto section = Tag::compound();
            section.set("Y", Tag::byte(0));
            section.set("block_states", *part.find("block_states"));
            sample.set("sections", Tag::list(TagType::compound)).push(std::move(section));
        }
        auto sealed = row;
        sealed.set("LootTable", Tag::string("example:sealed"));
        sample.set("block_entities", Tag::list(TagType::compound)).push(std::move(sealed));
        fixture::write(path, sample);
        const auto opaque = anvil::import_world(path, bundle, in);
        require(opaque && !opaque->state.overworld().block_entities.at(0).second.pot_sherds,
                "unknown loot does not open a writable slot");
        const auto restored = dir.root / "opaque";
        require(anvil::export_world(opaque->state, bundle, restored, out).has_value(), "opaque export");
        const auto again = fixture::read(restored);
        const auto& preserved = again.find("block_entities")->items().at(0);
        require(preserved.find("LootTable") && preserved.find("LootTable")->text() == "example:sealed",
                "the original table survives");
    }
}
} // namespace
