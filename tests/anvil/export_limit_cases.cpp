// SPDX-License-Identifier: AGPL-3.0-only
#include "column_fixture.hpp"
#include "nested_fixture.hpp"
#include <circuit/server/anvil.hpp>
#include <algorithm>
#include <random>

// What one export does with content that has no saved form, or that the
// importer would refuse: name it, and keep everything else.
namespace {
using namespace circuit::test;
using namespace circuit::test::nested_fixture;
namespace fixture = circuit::test::column_fixture;
namespace anvil = circuit::server::anvil;
using fixture::Tag;
constexpr PlayerKey owner{0x1234, 0x5678};

ItemStack counted(ItemStack stack, int count) {
    stack.count = static_cast<std::uint8_t>(count);
    return stack;
}

// custom_data with `levels` compounds in one another
ItemStack deep(const Items& items, std::string_view name, int levels) {
    auto tag = Tag::compound();
    tag.set("end", Tag::int_(1));
    for (int i = 1; i < levels; ++i) {
        auto outer = Tag::compound();
        outer.set("a", std::move(tag));
        tag = std::move(outer);
    }
    const auto value = items.codec.from_save(items.codec.type_id("custom_data").value(), tag, items.context);
    require(value.has_value(), "deep custom data");
    return items.attach(name, "custom_data", *value);
}

WorldDump chest(std::vector<ItemStack> slots) {
    WorldDump state;
    state.entity_namespace = space;
    state.next_entity_id = 1;
    auto& level = state.level(DimensionId::overworld);
    level.chunks.push_back({.pos = {0, 0}});
    level.blocks.emplace_back(origin, blocks::chest(Direction::north).raw());
    slots.resize(27);
    level.block_entities.emplace_back(origin, BlockEntity{.kind = BlockType::chest, .slots = std::move(slots)});
    return state;
}

const std::string* noted(const anvil::ExportReport& report, std::initializer_list<std::string_view> parts) {
    const auto it = std::ranges::find_if(report.notes, [&](const std::string& note) {
        return std::ranges::all_of(parts, [&](auto part) { return note.contains(part); });
    });
    return it == report.notes.end() ? nullptr : &*it;
}

CIRCUIT_TEST("one item without a saved form is named with its place and the rest of the world is exported") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(id);
        const auto stone = items.parse("stone"), sword = items.parse("diamond_sword[damage=9]");
        // A creative client can send a container that ends in empty slots.
        std::vector<ItemStack> box(27);
        box[1] = counted(stone, 5);
        box[4] = sword;
        const auto gaps = items.inside("shulker_box", "container", box);
        box.resize(5);
        const auto tidy = items.inside("shulker_box", "container", box);
        // The bundle keeps the good neighbour of an item that is too deep.
        const auto bundle = items.inside("bundle", "bundle_contents", {deep(items, "stick", 505), sword});
        const auto plain = items.inside("bundle", "bundle_contents", {items.parse("stick"), sword});
        auto state = chest({gaps, counted(stone, 12), bundle, sword});
        auto& level = state.level(DimensionId::overworld);
        Entity drop(EntityKind::item);
        drop.id = {1};
        drop.uuid = {7, 9};
        drop.position = {3.5, 1., 4.5};
        drop.item().stack = gaps;
        level.entities.push_back(drop);
        state.next_entity_id = 2;
        auto& p = state.players.emplace_back();
        p.player = owner;
        p.avatar.emplace();
        p.slots[9] = gaps;
        p.slots[10] = sword;
        p.ender[3] = deep(items, "stick", 505);

        fixture::Directory dir;
        anvil::ExportOptions out{.expected_entity_namespace = space};
        out.players.emplace();
        const auto report = anvil::export_world(state, items.bundle, dir.root / "world", out);
        require(report.has_value(), report ? "" : report.error());
        require(noted(*report, {"minecraft:overworld block 0 0 0, slot 0", "minecraft:shulker_box", "empty slots"}), "chest slot named");
        require(noted(*report, {"minecraft:overworld block 0 0 0, slot 2", "minecraft:stick", "minecraft:custom_data"}),
                "item in a bundle named");
        require(!noted(*report, {"block 0 0 0, slot 1:"}) && !noted(*report, {"block 0 0 0, slot 3:"}), "sound items are not named");
        require(noted(*report, {"minecraft:item", "at 3.50 1.00 4.50", "empty slots"}), "item entity named");
        require(noted(*report, {"player 00000000-0000-1234-0000-000000005678", "slot 9", "empty slots"}), "player slot named");
        require(noted(*report, {"player ", "ender chest slot 3", "minecraft:custom_data"}), "ender chest slot named");

        anvil::ImportOptions in{.entity_namespace = space};
        in.players.emplace();
        const auto back = anvil::import_world(dir.root / "world", items.bundle, in);
        require(back.has_value(), back ? "" : back.error());
        const auto* block = block_entity_at(back->state, origin);
        require(block && block->slots[0] == tidy && block->slots[1] == counted(stone, 12) && block->slots[2] == plain &&
                block->slots[3] == sword, "chest keeps all it can");
        const auto& entities = back->state.level(DimensionId::overworld).entities;
        require(entities.size() == 1 && entities[0].item().stack == tidy, "item entity kept");
        require(back->state.players.size() == 1 && back->state.players[0].slots[9] == tidy &&
                back->state.players[0].slots[10] == sword && back->state.players[0].ender[3] == items.parse("stick"),
                "player inventory kept");
    }
}

CIRCUIT_TEST("an exported chunk is never nested deeper than the importer reads") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(id);
        for (const int levels : {508, 400, 490, 500}) {
            fixture::Directory dir;
            const auto stack = deep(items, "stone", levels);
            const auto state = chest({stack});
            const auto report = anvil::export_world(state, items.bundle, dir.root / "world", {.expected_entity_namespace = space});
            require(report.has_value(), report ? "" : report.error());
            const auto back = anvil::import_world(dir.root / "world", items.bundle, {.entity_namespace = space});
            require(back.has_value(), std::to_string(levels) + (back ? "" : back.error()));
            const auto& slot = block_entity_at(back->state, origin)->slots[0];
            const bool named = noted(*report, {"slot 0", "minecraft:custom_data", "nested too deep"});
            require(named ? slot == items.parse("stone") : slot == stack, "kept whole or named");
            require(named == (levels > 490), "only what does not fit is left out");
        }
    }
}

CIRCUIT_TEST("an export keeps to the chunk and region sizes the importer accepts") {
    const Items items("java-1.21.8");
    std::mt19937 random(7);
    std::vector<std::int8_t> noise(60000);
    for (auto& b : noise) b = static_cast<std::int8_t>(random());
    auto tag = Tag::compound();
    tag.set("noise", Tag::byte_array(std::move(noise)));
    const auto stack = items.attach("stone", "custom_data",
        items.codec.from_save(items.codec.type_id("custom_data").value(), tag, items.context).value());
    auto state = chest({stack});
    auto& level = state.level(DimensionId::overworld);
    for (int x = 1; x < 4; ++x) {
        const BlockPos pos{x * 16, 0, 0};
        level.chunks.push_back({.pos = {x, 0}});
        level.blocks.emplace_back(pos, blocks::chest(Direction::north).raw());
        level.block_entities.emplace_back(pos, level.block_entities.front().second);
    }
    fixture::Directory dir;
    const auto limited = anvil::export_world(state, items.bundle, dir.root / "small",
        {.expected_entity_namespace = space, .max_chunk_bytes = 50000});
    require(!limited && limited.error().contains("chunk 0 0") && limited.error().contains("limit") &&
            !fixture::fs::exists(dir.root / "small") && !fixture::fs::exists(dir.root / "small.partial"),
            "a chunk over the limit is named and nothing is left behind");
    const std::size_t room = 160000;
    const auto report = anvil::export_world(state, items.bundle, dir.root / "world",
        {.expected_entity_namespace = space, .max_region_bytes = room});
    require(report.has_value(), report ? "" : report.error());
    require(fixture::fs::file_size(dir.root / "world/region/r.0.0.mca") <= room, "region file within its limit");
    require(fixture::fs::exists(dir.root / "world/region/c.3.0.mcc"), "the rest goes beside it");
    const auto back = anvil::import_world(dir.root / "world", items.bundle, {.entity_namespace = space});
    require(back.has_value(), back ? "" : back.error());
    for (const auto& [pos, be] : level.block_entities) {
        const auto* chest = block_entity_at(back->state, pos);
        require(chest && chest->slots == be.slots, "every chest returns");
    }
}

CIRCUIT_TEST("equipment, cargo and projectiles with a part that cannot be saved are kept without it") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(id);
        auto state = chest({});
        state.time = 46;
        auto& entities = state.level(DimensionId::overworld).entities;
        const auto add = [&](EntityKind kind) -> Entity& {
            auto& e = entities.emplace_back(kind);
            e.assign_spawn_id({state.next_entity_id++});
            e.uuid = {9, 100 + e.id.value};
            e.last_tick = state.time;
            e.position = {2.5 + 2. * static_cast<double>(e.id.value), 1.0625, 2.5};
            return e;
        };
        const auto bad = [&](std::string_view name) { return deep(items, name, 505); };
        auto& skeleton = add(EntityKind::skeleton);
        skeleton.velocity.y = -.08 * .98f;
        skeleton.skeleton().persistent = true;
        UndeadProfile gear;
        gear.equipment[0] = items.parse("bow");
        gear.equipment[5] = bad("iron_helmet");
        if (items.bundle.protocol == 769) gear.drop_chances.fill(.085f);
        else gear.drop_chances[0] = gear.drop_chances[5] = .085f;
        require(skeleton.skeleton().loadout.set(gear), "equipped skeleton");
        CartData load;
        load.type = CartType::chest;
        load.slots.resize(CartData::capacity(load.type));
        load.slots[3] = bad("stone");
        load.slots[4] = items.parse("torch");
        add(EntityKind::minecart).vehicle_load() = CartRecord(std::move(load));
        auto& flying = add(EntityKind::trident);
        flying.velocity = {-.01, .0125, 1.6125};
        flying.seeded = true;
        flying.own_random = circuit::gameplay::LevelRandom(7).state();
        auto& trident = flying.trident();
        trident.owner = owner;
        trident.pickup = 1;
        trident.projectile = bad("trident");
        trident.launched = trident.left_owner = true;
        trident.fire = items.bundle.protocol == 769 ? -1 : 0;

        fixture::Directory dir;
        const auto report = anvil::export_world(state, items.bundle, dir.root / "world", {.expected_entity_namespace = space});
        require(report.has_value(), report ? "" : report.error());
        require(noted(*report, {"minecraft:skeleton", "equipment slot 5", "minecraft:custom_data"}) &&
                noted(*report, {"minecart", "slot 3", "minecraft:custom_data"}) &&
                noted(*report, {"minecraft:trident", "projectile", "minecraft:custom_data"}), "each is named");
        const auto back = anvil::import_world(dir.root / "world", items.bundle, {.entity_namespace = space});
        require(back.has_value(), back ? "" : back.error());
        const auto& read = back->state.level(DimensionId::overworld).entities;
        require(read.size() == 3, "all three return");
        for (const auto& e : read) {
            if (e.kind == EntityKind::skeleton)
                require(e.undead().loadout.get().equipment[5] == items.parse("iron_helmet") &&
                        e.undead().loadout.get().equipment[0] == items.parse("bow"), "helmet kept");
            else if (e.kind == EntityKind::minecart)
                require(e.minecart().load->slots[3] == items.parse("stone") && e.minecart().load->slots[4] == items.parse("torch"),
                        "cargo kept");
            else require(e.trident().projectile == items.parse("trident"), "trident kept");
        }
    }
}
} // namespace
