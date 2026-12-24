// SPDX-License-Identifier: AGPL-3.0-only
#include "column_fixture.hpp"
#include "nested_fixture.hpp"
#include "../../src/server/anvil_nested.hpp"
#include <circuit/server/anvil.hpp>
#include <algorithm>
#include <iterator>

namespace {
using namespace circuit::test;
using namespace circuit::test::nested_fixture;
namespace fixture = circuit::test::column_fixture;
namespace anvil = circuit::server::anvil;
namespace nested = anvil::nested;
namespace wire = circuit::protocol;
using fixture::Tag;
using fixture::TagType;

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

const Tag& field(const Tag& parent, std::string_view key) {
    const auto* value = parent.find(key);
    require(value != nullptr, key);
    return *value;
}

Tag item(std::string_view name = "minecraft:stone") {
    auto stack = Tag::compound();
    stack.set("id", Tag::string(std::string(name)));
    stack.set("count", Tag::int_(1));
    return stack;
}

Tag row(int slot, Tag stack) {
    auto entry = Tag::compound();
    entry.set("slot", Tag::int_(slot));
    entry.set("item", std::move(stack));
    return entry;
}

Tag list(Tag entry) {
    auto result = Tag::list(TagType::compound);
    result.push(std::move(entry));
    return result;
}

Tag component(const std::string& key, Tag value) {
    auto result = Tag::compound();
    result.set(key, std::move(value));
    return result;
}

CIRCUIT_TEST("Anvil stacks use sparse Int slots, dense lists and a single remainder with exact nested patch bytes") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(id);
        const auto& bundle = items.bundle;
        const auto type = items.codec.type_id("container").value();
        std::vector<ItemStack> sparse(256);
        sparse[255] = items.parse("stone");
        sparse[255].count = 64;
        auto removed = items.parse("shulker_box");
        removed.components = ComponentPatch::make(bundle.protocol, {}, {type}, {});
        const auto state = chest({items.box(), items.inside("stone", "container", std::move(sparse)),
            items.inside("stone", "use_remainder", {removed}), items.inside("stone", "bundle_contents", {}),
            items.inside("stone", "charged_projectiles", {}), items.inside("stone", "container", {})});
        fixture::Directory dir;
        const auto path = dir.root / "world";
        const auto out = anvil::export_world(state, bundle, path, {.expected_entity_namespace = space});
        require(out.has_value(), out ? "" : out.error());
        const auto record = fixture::read(path);
        const auto& rows = field(field(record, "block_entities").items().at(0), "Items").items();
        require(rows.size() == 6, "all six outer stacks");
        const auto at = [&](std::size_t i, std::string_view key) -> const Tag& {
            return field(field(rows.at(i), "components"), key);
        };
        const auto& box = at(0, "minecraft:container").items();
        require(box.size() == 3 && field(box.at(0), "slot") == Tag::int_(2) && field(box.at(1), "slot") == Tag::int_(9) &&
                field(box.at(2), "slot") == Tag::int_(26), "sparse entries in slot order");
        const auto inside = [&](std::size_t i, std::string_view key) -> const Tag& {
            return field(field(field(box.at(i), "item"), "components"), key);
        };
        require(inside(0, "minecraft:damage") == Tag::int_(17), "nested durability");
        const auto& contents = inside(1, "minecraft:bundle_contents").items();
        const auto& shots = inside(2, "minecraft:charged_projectiles").items();
        require(contents.size() == 2 && !contents.at(0).find("slot") &&
                field(contents.at(1), "id") == Tag::string("minecraft:splash_potion") &&
                shots.size() == 2 && field(shots.at(0), "id") == Tag::string("minecraft:arrow") &&
                field(shots.at(1), "id") == Tag::string("minecraft:spectral_arrow"), "ordered dense entries");
        require(at(1, "minecraft:container") == list(row(255, [] {
            auto stone = item();
            stone.set("count", Tag::int_(64));
            return stone;
        }())), "last legal slot and Int count");
        require(field(at(2, "minecraft:use_remainder"), "components") == component("!minecraft:container", Tag::compound()),
                "nested removal");
        const auto empty = Tag::list(TagType::end);
        require(at(3, "minecraft:bundle_contents") == empty && at(4, "minecraft:charged_projectiles") == empty &&
                at(5, "minecraft:container") == empty, "empty overrides are End lists");
        const auto back = anvil::import_world(path, bundle, {.entity_namespace = space});
        require(back.has_value(), back ? "" : back.error());
        const auto* block = block_entity_at(back->state, origin);
        require(block && block->slots == block_entity_at(state, origin)->slots, "all raw bytes and removals");
    }
}

CIRCUIT_TEST("Anvil preserves extended charge lists, loose counts and instant arrows within the shared slot budget") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(id);
        const auto& bundle = items.bundle;
        const auto state = chest({items.charged(), items.parse("crossbow[!charged_projectiles]")});
        fixture::Directory dir;
        const auto path = dir.root / "world";
        const auto out = anvil::export_world(state, bundle, path, {.expected_entity_namespace = space});
        require(out.has_value(), out ? "" : out.error());
        const auto record = fixture::read(path);
        const auto& rows = field(field(record, "block_entities").items().at(0), "Items").items();
        const auto& shots = field(field(rows.at(0), "components"), "minecraft:charged_projectiles").items();
        require(shots.size() == 257 && field(shots[0], "count") == Tag::int_(99) &&
                field(shots[2], "id") == Tag::string("minecraft:stone") && field(shots[2], "count") == Tag::int_(9) &&
                field(shots[3], "id") == Tag::string("minecraft:firework_rocket"), "mixed projectile order and counts");
        const auto& rocket = field(field(shots[4], "components"), "minecraft:fireworks");
        const auto& colors = field(field(rocket, "explosions").items().at(0), "colors");
        require(field(rocket, "flight_duration") == Tag::byte(-1) &&
                colors.type() == (bundle.protocol == 769 ? TagType::int_array : TagType::list) &&
                field(field(shots[5], "components"), "!minecraft:fireworks") == Tag::compound(),
                "rocket flight, versioned palette and removed default");
        const auto& arrow = field(shots[1], "components");
        require(field(arrow, "minecraft:intangible_projectile") == Tag::compound() &&
                field(field(arrow, "minecraft:potion_contents"), "potion") == Tag::string("minecraft:harming") &&
                field(field(shots.back(), "components"), "minecraft:intangible_projectile") == Tag::compound(),
                "marker occupies one empty compound");
        const auto back = anvil::import_world(path, bundle, {.entity_namespace = space});
        require(back.has_value(), back ? "" : back.error());
        const auto* block = block_entity_at(back->state, origin);
        require(block && block->slots == block_entity_at(state, origin)->slots, "restored charge bytes and explicit removal");
        std::vector<ItemStack> children(4095, items.parse("arrow"));
        children[0] = items.inside("bundle", "bundle_contents", {items.parse("arrow"), items.parse("stone")});
        const auto excess = anvil::export_world(chest({items.inside("crossbow", "charged_projectiles", children)}),
                                                bundle, dir.root / "excess", {.expected_entity_namespace = space});
        require(excess && std::ranges::any_of(excess->notes, [](const auto& note) {
                    return note.contains("block 0 0 0, slot 0") && note.contains("minecraft:bundle_contents") && note.contains("slot limit");
                }), "the descendant past the shared budget is named");
        const auto rest = anvil::import_world(dir.root / "excess", bundle, {.entity_namespace = space});
        children[0] = items.parse("bundle");
        require(rest && block_entity_at(rest->state, origin)->slots[0] == items.inside("crossbow", "charged_projectiles", children),
                "only the contents past the shared budget are left out");
    }
}

CIRCUIT_TEST("Anvil damage resistance tags round trip across chests, nested items and explicit removals") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(id);
        const auto& bundle = items.bundle;
        const auto marked = items.parse("stone[damage_resistant={types:'#circuit:flame'}]");
        const auto removed = items.parse("nether_star[!damage_resistant]");
        const auto state = chest({marked, removed, items.inside("bundle", "bundle_contents", {marked, removed})});
        fixture::Directory dir;
        const auto path = dir.root / "world";
        const auto out = anvil::export_world(state, bundle, path, {.expected_entity_namespace = space});
        require(out.has_value(), out ? "" : out.error());
        const auto record = fixture::read(path);
        const auto& rows = field(field(record, "block_entities").items().at(0), "Items").items();
        const auto& data = field(field(rows.at(0), "components"), "minecraft:damage_resistant");
        require(data == component("types", Tag::string("#circuit:flame")) &&
                field(rows.at(1), "components") == component("!minecraft:damage_resistant", Tag::compound()),
                "compound keeps the hash, removal keeps the empty object");
        const auto back = anvil::import_world(path, bundle, {.entity_namespace = space});
        require(back.has_value(), back ? "" : back.error());
        const auto* block = block_entity_at(back->state, origin);
        require(block && block->slots == block_entity_at(state, origin)->slots, "outer and inner patch bytes");
        const auto type = items.codec.type_id("damage_resistant").value();
        auto extra = data;
        extra.set("unknown", Tag::int_(7));
        for (const auto& bad : {extra, component("types", Tag::string("minecraft:lava")),
                                component("types", Tag::string("#is_fire")), component("types", Tag::int_(1))})
            require(!items.codec.from_save(type, bad, items.context), "reject lossy or invalid stored resistance");
    }
}

CIRCUIT_TEST("a crafter's repaired stone keeps its damage and limit without inventing a stack override") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const Items source(id);
        const auto& bundle = source.bundle;
        // Both releases combine two individually stack-limited stones with
        // damage 21 and 17 into this stack. The output omits max_stack_size.
        const auto patch = circuit::contracts::ComponentPatch::make(
            bundle.protocol, {{2, {std::byte{20}}}}, {}, {.max_stack_size = {}, .max_damage = 20});
        const ItemStack stone{items::stone, 1, 16, patch};
        const auto parts = items::split_damage(stone).value();
        wire::Writer writer;
        source.codec.write(writer, parts.damage, parts.rest);
        wire::Reader reader(writer.bytes());
        const auto network = source.codec.read(reader, source.context);
        require(network && !reader.remaining() && network->damage == 16 && network->rest == patch,
                "protocol round-trip retains exactly two added components");
        require(!circuit::server::item_argument("stone[max_damage=20,damage=16]", source.tables, source.codec, source.context),
                "a command cannot directly create a damageable stack with this inherited stack size");
        const auto box = source.inside("shulker_box", "container", {stone});
        const auto state = chest({stone, box});
        fixture::Directory directory;
        const auto path = directory.root / "repaired";
        const auto out = anvil::export_world(state, bundle, path, {.expected_entity_namespace = space});
        require(out.has_value(), out ? "" : out.error());
        const auto saved = fixture::read(path);
        const auto& rows = field(field(saved, "block_entities").items().at(0), "Items").items();
        const auto& inside = field(field(rows.at(1), "components"), "minecraft:container").items().at(0);
        for (const auto* item : {&rows.at(0), &field(inside, "item")}) {
            const auto& fields = field(*item, "components");
            require(fields.keys().size() == 2 && field(fields, "minecraft:damage") == Tag::int_(16) &&
                    field(fields, "minecraft:max_damage") == Tag::int_(20), "no implicit stack override on disk");
        }
        const auto back = anvil::import_world(path, bundle, {.entity_namespace = space});
        require(back.has_value(), back ? "" : back.error());
        const auto* block = block_entity_at(back->state, origin);
        require(block && block->slots == block_entity_at(state, origin)->slots, "crafted result and nested copy");
    }
}

CIRCUIT_TEST("Anvil keeps consumption fields and their removals on both outer and nested items") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const Items source(id);
        const auto text = "stone[food={nutrition:0,saturation:6,can_always_eat:true},"
                          "consumable={consume_seconds:0.5,animation:bundle,sound:{sound_id:'x:sip',range:2},"
                          "has_consume_particles:false},use_remainder={id:bowl,count:2}]";
        const auto parsed = circuit::server::item_argument(text, source.tables, source.codec, source.context);
        require(parsed && parsed->consumed == std::string_view(text).size(), text);
        const auto meal = parsed->stack;
        const auto removed = source.parse("mushroom_stew[!food,!consumable,!use_remainder]");
        const auto bundle = source.inside("bundle", "bundle_contents", {meal, removed});
        const auto state = chest({meal, removed, bundle});
        fixture::Directory directory;
        const auto path = directory.root / "consumption";
        const auto out = anvil::export_world(state, source.bundle, path, {.expected_entity_namespace = space});
        require(out.has_value(), out ? "" : out.error());
        const auto saved = fixture::read(path);
        const auto& rows = field(field(saved, "block_entities").items().at(0), "Items").items();
        const auto& children = field(field(rows.at(2), "components"), "minecraft:bundle_contents").items();
        for (const auto* list : {&rows, &children}) {
            const auto& patch = field(list->at(0), "components");
            const auto& food = field(patch, "minecraft:food");
            const auto& use = field(patch, "minecraft:consumable");
            require(field(food, "nutrition") == Tag::int_(0) && field(food, "saturation") == Tag::float_(6) &&
                    field(food, "can_always_eat") == Tag::boolean(true), "food types");
            require(field(use, "animation").text() == "bundle" && field(use, "consume_seconds") == Tag::float_(0.5f) &&
                    field(field(use, "sound"), "range") == Tag::float_(2) &&
                    field(use, "has_consume_particles") == Tag::boolean(false), "duration, sound and particles");
            require(field(field(patch, "minecraft:use_remainder"), "count") == Tag::int_(2), "two bowls");
            const auto& clear = field(list->at(1), "components");
            for (auto key : {"!minecraft:food", "!minecraft:consumable", "!minecraft:use_remainder"})
                require(field(clear, key) == Tag::compound(), key);
        }
        const auto back = anvil::import_world(path, source.bundle, {.entity_namespace = space});
        require(back.has_value(), back ? "" : back.error());
        const auto* block = block_entity_at(back->state, origin);
        require(block && block->slots == block_entity_at(state, origin)->slots, "outer and nested consumption bytes");
    }
}

CIRCUIT_TEST("Anvil preserves a hive item's block properties, signed timers and nested bee records") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const Items source(id);
        const auto hive = source.parse(R"(bee_nest[block_state={honey_level:"3"},bees=[)"
                                       "{ticks_in_hive:-1,min_ticks_in_hive:600,entity_data:{Age:-100,id:bee}},"
                                       "{ticks_in_hive:0,min_ticks_in_hive:0}]]");
        const auto light = source.parse("light[!block_state]");
        const auto vacant = source.parse("beehive[!bees]");
        const auto bundle = source.inside("bundle", "bundle_contents", {hive, light, vacant});
        const auto state = chest({hive, light, vacant, bundle});
        fixture::Directory directory;
        const auto path = directory.root / "hives";
        const auto out = anvil::export_world(state, source.bundle, path, {.expected_entity_namespace = space});
        require(out.has_value(), out ? "" : out.error());
        const auto saved = fixture::read(path);
        const auto& rows = field(field(saved, "block_entities").items().at(0), "Items").items();
        const auto& children = field(field(rows.at(3), "components"), "minecraft:bundle_contents").items();
        for (const auto* list : {&rows, &children}) {
            const auto& patch = field(list->at(0), "components");
            const auto& bees = field(patch, "minecraft:bees").items();
            require(field(field(patch, "minecraft:block_state"), "honey_level") == Tag::string("3") &&
                    bees.size() == 2 && field(bees[0], "min_ticks_in_hive") == Tag::int_(600) &&
                    field(bees[0], "ticks_in_hive") == Tag::int_(-1) &&
                    field(field(bees[0], "entity_data"), "Age") == Tag::int_(-100) &&
                    !bees[1].find("entity_data"), "optional actor compound and two required Int timers");
            require(field(field(list->at(1), "components"), "!minecraft:block_state") == Tag::compound() &&
                    field(field(list->at(2), "components"), "!minecraft:bees") == Tag::compound(), "empty removal markers");
        }
        const auto back = anvil::import_world(path, source.bundle, {.entity_namespace = space});
        require(back.has_value(), back ? "" : back.error());
        const auto* block = block_entity_at(back->state, origin);
        require(block && block->slots == block_entity_at(state, origin)->slots, "outer and nested hive item bytes");
    }
}

CIRCUIT_TEST("Anvil keeps entity, bucket and block entity item data in chests and bundles") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const Items source(id);
        const auto egg = source.parse("cow_spawn_egg[entity_data={id:pig,Age:-100,NoAI:1b}]");
        const auto empty = source.parse("cod_bucket[!bucket_entity_data]");
        const auto bucket = source.parse("tropical_fish_bucket[bucket_entity_data={BucketVariantTag:137}]");
        const auto barrel = source.parse("barrel[block_entity_data={id:'Bad name',Items:[]}]");
        const auto bundle = source.inside("bundle", "bundle_contents", {egg, empty, bucket, barrel});
        const auto state = chest({egg, empty, bucket, barrel, bundle});
        fixture::Directory directory;
        const auto path = directory.root / "entity_data";
        const auto out = anvil::export_world(state, source.bundle, path, {.expected_entity_namespace = space});
        require(out.has_value(), out ? "" : out.error());
        const auto saved = fixture::read(path);
        const auto& rows = field(field(saved, "block_entities").items().at(0), "Items").items();
        const auto& children = field(field(rows.at(4), "components"), "minecraft:bundle_contents").items();
        for (const auto* list : {&rows, &children}) {
            const auto components = [list](int slot) -> const Tag& { return field(list->at(slot), "components"); };
            const auto& animal = field(components(0), "minecraft:entity_data");
            const auto& block = field(components(3), "minecraft:block_entity_data");
            require(field(animal, "id") == Tag::string("pig") && field(animal, "Age") == Tag::int_(-100) &&
                    field(animal, "NoAI") == Tag::byte(1) &&
                    field(components(1), "!minecraft:bucket_entity_data") == Tag::compound() &&
                    field(field(components(2), "minecraft:bucket_entity_data"), "BucketVariantTag") == Tag::int_(137) &&
                    field(block, "id") == Tag::string("Bad name") && field(block, "Items").items().empty(),
                    "unmodified string ids, typed fields and removal markers");
        }
        const auto back = anvil::import_world(path, source.bundle, {.entity_namespace = space});
        require(back.has_value(), back ? "" : back.error());
        const auto* block = block_entity_at(back->state, origin);
        require(block && block->slots == block_entity_at(state, origin)->slots, "entity item patches round-trip exactly");
    }
}

CIRCUIT_TEST("Anvil keeps raw and effective damage distinct in both outer and nested stacks") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(id);
        const auto& bundle = items.bundle;
        const auto raw = items.parse("diamond_pickaxe[damage=65536]");
        const auto disabled = items.parse("flint_and_steel[!damage]");
        const auto inert = items.parse("flint_and_steel[!max_damage,damage=5]");
        const auto zero = items.parse("stone[damage=0]");
        const auto clamped = items.parse("stone[max_stack_size=1,max_damage=20,damage=2147483647]");
        const auto nested = items.inside("bundle", "bundle_contents", {raw, disabled, inert, zero, clamped});
        const auto state = chest({raw, disabled, inert, zero, clamped, nested});
        fixture::Directory directory;
        const auto path = directory.root / "wear";
        const auto out = anvil::export_world(state, bundle, path, {.expected_entity_namespace = space});
        require(out.has_value(), out ? "" : out.error());
        const auto saved = fixture::read(path);
        const auto& rows = field(field(saved, "block_entities").items().at(0), "Items").items();
        const auto& children = field(field(rows.at(5), "components"), "minecraft:bundle_contents").items();
        for (const auto* list : {&rows, &children}) {
            const auto components = [list](int slot) -> const Tag& { return field(list->at(slot), "components"); };
            require(field(components(0), "minecraft:damage") == Tag::int_(65536) &&
                    field(components(1), "!minecraft:damage") == Tag::compound() &&
                    field(components(2), "minecraft:damage") == Tag::int_(5) &&
                    field(components(2), "!minecraft:max_damage") == Tag::compound() &&
                    field(components(3), "minecraft:damage") == Tag::int_(0) &&
                    field(components(4), "minecraft:damage") == Tag::int_(INT32_MAX), "untouched raw Int values");
        }
        const auto back = anvil::import_world(path, bundle, {.entity_namespace = space});
        require(back.has_value(), back ? "" : back.error());
        const auto* block = block_entity_at(back->state, origin);
        require(block && block->slots == block_entity_at(state, origin)->slots &&
                block->slots.at(0).damage == 1561 && block->slots.at(4).damage == 20,
                "effective counters and component deltas round-trip together");
        auto inconsistent = clamped;
        inconsistent.damage = 19;
        const auto bad = directory.root / "invalid";
        require(!anvil::export_world(chest({inconsistent}), bundle, bad, {.expected_entity_namespace = space}) &&
                !std::filesystem::exists(bad / "region/r.0.0.mca"), "no region from a contradictory counter");
    }
}

CIRCUIT_TEST("Anvil preserves item text, stack overrides and wear limits in chests and nested inventories") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(id);
        const auto& bundle = items.bundle;
        const bool legacy = bundle.protocol == 769;
        const auto parse = [&](std::string_view text) {
            const auto result = circuit::server::item_argument(text, items.tables, items.codec, items.context);
            require(result && result->consumed == text.size(), text);
            return result->stack;
        };
        const auto named = parse(legacy ?
            R"(stone[custom_name='{"text":"Title","color":"blue"}',lore=['"one"','{"text":"two","bold":true}']])" :
            R"(stone[custom_name={text:Title,color:blue},lore=[one,{text:two,bold:true}]])");
        auto stack = parse("diamond_pickaxe[!max_damage,max_stack_size=8]");
        stack.count = 8;
        const auto tool = parse("diamond_pickaxe[damage=1800,max_damage=1840]");
        const auto meta = parse("stone[!max_stack_size,rarity=epic,glider={},item_model=paper]");
        const auto state = chest({named, stack, tool, meta, items.inside("bundle", "bundle_contents", {named, stack, tool})});
        fixture::Directory directory;
        const auto path = directory.root / "metadata";
        const auto out = anvil::export_world(state, bundle, path, {.expected_entity_namespace = space});
        require(out.has_value(), out ? "" : out.error());
        const auto saved = fixture::read(path);
        const auto& rows = field(field(saved, "block_entities").items().at(0), "Items").items();
        const auto& text = field(rows.at(0), "components");
        const auto& lore = field(text, "minecraft:lore").items();
        const auto& title = field(text, "minecraft:custom_name");
        require(lore.size() == 2, "both lines");
        if (legacy)
            require(title.text() == R"({"color":"blue","text":"Title"})" && lore.front().text() == R"("one")" &&
                    lore.back().text() == R"({"bold":true,"text":"two"})", "JSON text in the old format");
        else
            require(field(title, "color").text() == "blue" && field(lore.front(), "").text() == "one" &&
                    field(lore.back(), "bold") == Tag::boolean(true), "native heterogeneous text list");
        const auto& limits = field(rows.at(1), "components");
        const auto& damage = field(rows.at(2), "components");
        require(field(limits, "!minecraft:max_damage") == Tag::compound() &&
                field(limits, "minecraft:max_stack_size") == Tag::int_(8) &&
                field(damage, "minecraft:damage") == Tag::int_(1800) &&
                field(damage, "minecraft:max_damage") == Tag::int_(1840), "explicit component deltas");
        const auto back = anvil::import_world(path, bundle, {.entity_namespace = space});
        require(back.has_value(), back ? "" : back.error());
        const auto* block = block_entity_at(back->state, origin);
        require(block && block->slots == block_entity_at(state, origin)->slots, "all component bytes survive import");
    }
}

CIRCUIT_TEST("Anvil preserves adventure item predicates in chests and bundles without a loaded tag pack") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Items items(id);
        const auto& bundle = items.bundle;
        const bool legacy = bundle.protocol == 769;
        items.context.has_block_tag = [](std::string_view name) { return name == "minecraft:logs"; };
        const auto parse = [&](std::string_view text) {
            const auto result = circuit::server::item_argument(text, items.tables, items.codec, items.context);
            require(result && result->consumed == text.size(), text);
            return result->stack;
        };
        const auto place = parse(legacy ?
            R"(stone[can_place_on={predicates:[{blocks:"#logs"},{blocks:barrel,nbt:{mark:1b}}],show_in_tooltip:false}])" :
            R"(stone[can_place_on=[{blocks:"#logs"},{blocks:barrel,nbt:{mark:1b}}]])");
        const auto pick = parse(legacy ?
            R"(diamond_pickaxe[can_break={blocks:composter,state:{level:{min:"4"}}}])" :
            R"(diamond_pickaxe[can_break={blocks:composter,state:{level:{min:"4"}},predicates:{damage:{damage:{min:3}}}}])");
        const auto state = chest({place, pick, items.inside("bundle", "bundle_contents", {place, pick})});
        fixture::Directory directory;
        const auto path = directory.root / "predicates";
        const auto out = anvil::export_world(state, bundle, path, {.expected_entity_namespace = space});
        require(out.has_value(), out ? "" : out.error());
        const auto saved = fixture::read(path);
        const auto& rows = field(field(saved, "block_entities").items().at(0), "Items").items();
        const auto& predicates = field(field(rows.at(0), "components"), "minecraft:can_place_on");
        const auto& list = legacy ? field(predicates, "predicates") : predicates;
        if (legacy) require(field(predicates, "show_in_tooltip") == Tag::byte(0), "hidden tooltip");
        require(field(list.items().at(0), "blocks").text() == "#minecraft:logs" &&
                field(list.items().at(1), "nbt").text() == "{mark:1b}", "preserved tag name and SNBT predicate");
        const auto back = anvil::import_world(path, bundle, {.entity_namespace = space});
        require(back.has_value(), back ? "" : back.error());
        const auto* block = block_entity_at(back->state, origin);
        require(block && block->slots == block_entity_at(state, origin)->slots, "predicate bytes survive import");
    }
}

CIRCUIT_TEST("Anvil preserves horn holders, cooldown groups and removals in inventory slots and nested items") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(id);
        const auto& bundle = items.bundle;
        const auto parse = [&](std::string_view text) {
            return circuit::server::item_argument(text, items.tables, items.codec, items.context).value().stack;
        };
        const auto sing = parse("goat_horn[instrument=sing_goat_horn,use_cooldown={seconds:2f}]");
        const auto custom = parse(R"(goat_horn[instrument={sound_event:{sound_id:"x:call",range:-1f},use_duration:1.99f,range:19.5f,description:"Bell"},use_cooldown={seconds:2.5f,cooldown_group:"x:group"}])");
        const auto pearl = parse("ender_pearl[!use_cooldown]");
        const auto removed = parse("goat_horn[!instrument]");
        const auto state = chest({sing, custom, pearl, removed,
            items.inside("stone", "bundle_contents", {sing, custom, pearl, removed})});
        fixture::Directory directory;
        const auto path = directory.root / "instruments";
        const auto out = anvil::export_world(state, bundle, path, {.expected_entity_namespace = space});
        require(out.has_value(), out ? "" : out.error());
        const auto saved = fixture::read(path);
        const auto& rows = field(field(saved, "block_entities").items().at(0), "Items").items();
        const auto& inline_fields = field(rows.at(1), "components");
        const auto& holder = field(inline_fields, "minecraft:instrument");
        require(field(field(rows.at(0), "components"), "minecraft:instrument") == Tag::string("minecraft:sing_goat_horn") &&
                field(holder, "description") == Tag::string("Bell") &&
                field(field(holder, "sound_event"), "range") == Tag::float_(-1.f), "instrument save forms");
        require(field(field(inline_fields, "minecraft:use_cooldown"), "cooldown_group") == Tag::string("x:group") &&
                field(field(rows.at(2), "components"), "!minecraft:use_cooldown") == Tag::compound(), "group and removal");
        if (bundle.protocol == 772)
            require(field(field(rows.at(3), "components"), "!minecraft:instrument") == Tag::compound(), "removed default");
        else require(!rows.at(3).find("components"), "no instrument default in 769");
        const auto back = anvil::import_world(path, bundle, {.entity_namespace = space});
        require(back.has_value(), back ? "" : back.error());
        const auto* block = block_entity_at(back->state, origin);
        require(block && block->slots == block_entity_at(state, origin)->slots, "exact component bytes on reimport");
    }
}

CIRCUIT_TEST("Anvil rejects ambiguous, malformed and unsupported nested children without importing a partial chest") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(id);
        const auto& bundle = items.bundle;
        fixture::Directory dir;
        const auto path = dir.root / "source";
        require(anvil::export_world(chest({items.parse("stone")}), bundle, path,
                                    {.expected_entity_namespace = space}).has_value(), "source chest");
        const auto saved = fixture::read(path);
        auto root = fixture::basic(bundle.data_version);
        for (const auto& part : field(saved, "sections").items()) {
            if (field(part, "Y").integer() != 0) continue;
            auto section = component("Y", Tag::byte(0));
            section.set("block_states", field(part, "block_states"));
            root.set("sections", list(std::move(section)));
        }
        const auto key = "minecraft:container";
        const auto source = [&] {
            std::ifstream file(path / "region/r.0.0.mca", std::ios::binary);
            require(file.good(), "source region available");
            return std::string(std::istreambuf_iterator<char>(file), {});
        };
        const auto check = [&](const std::string& name, Tag value, bool valid = false) {
            auto block = field(saved, "block_entities").items().at(0);
            auto stack = field(block, "Items").items().at(0);
            stack.set("components", component(name, std::move(value)));
            block.set("Items", list(std::move(stack)));
            root.set("block_entities", list(std::move(block)));
            fixture::write(path, root);
            const auto before = source();
            const auto back = anvil::import_world(path, bundle, {.entity_namespace = space});
            if (valid) require(back.has_value(), back ? "" : back.error());
            else {
                require(!back && back.error().contains(name), name);
                require(!before.empty() && source() == before, "unsupported nested data leaves the entire source region untouched");
            }
        };
        check(key, list(row(255, item())), true);
        check(key, list(row(-1, item())));
        check(key, list(row(256, item())));
        auto twice = list(row(0, item()));
        twice.push(row(0, item("minecraft:dirt")));
        check(key, std::move(twice));
        auto bad = row(1, item());
        bad.set("slot", Tag::byte(1));
        check(key, list(bad));
        bad.set("slot", Tag::int_(1));
        bad.set("extra", Tag::compound());
        check(key, list(bad));
        check(key, list(row(0, item("mod:missing"))));
        check(key, list(row(0, Tag::compound())));
        check(key, list(row(0, component("id", Tag::string("minecraft:stone")))), true);
        check("!minecraft:container", Tag::byte(0));
        check("!minecraft:can_place_on", Tag::byte(0));
        check("!minecraft:max_damage", component("extra", Tag::int_(3)));
        check("!minecraft:custom_name", Tag::string("lost"));
        check("!minecraft:lore", list(Tag::compound()));
        check("!minecraft:damage", Tag::int_(0));
        check("!minecraft:entity_data", Tag::int_(0));
        check("!minecraft:bees", Tag::list(TagType::end));
        check("!minecraft:food", Tag::int_(0));
        check("!minecraft:consumable", component("animation", Tag::string("drink")));
        check("minecraft:food", component("nutrition", Tag::int_(1)));
        auto food = component("nutrition", Tag::int_(2));
        food.set("saturation", Tag::int_(1));
        check("minecraft:food", food);
        check("minecraft:consumable", component("consume_seconds", Tag::int_(1)));
        check("minecraft:consumable", component("has_consume_particles", Tag::byte(2)));
        check("minecraft:consumable", component("on_consume_effects", list(component("type", Tag::string("x:none")))));
        check("!minecraft:block_state", component("age", Tag::string("3")));
        check("minecraft:block_state", component("age", Tag::int_(3)));
        check("minecraft:bees", list(component("min_ticks_in_hive", Tag::int_(0))));
        auto occupant = component("min_ticks_in_hive", Tag::int_(0));
        occupant.set("ticks_in_hive", Tag::int_(3));
        occupant.set("extra", Tag::byte(1));
        check("minecraft:bees", list(std::move(occupant)));
        check("!minecraft:bucket_entity_data", component("Age", Tag::int_(3)));
        check("!minecraft:block_entity_data", Tag::byte(0));
        check("minecraft:entity_data", Tag::compound());
        check("minecraft:block_entity_data", component("id", Tag::int_(0)));
        check("minecraft:bucket_entity_data", Tag::string("{}"));
        check("!minecraft:can_break", component("blocks", Tag::string("minecraft:stone")));
        check("minecraft:can_break", component("blocks", Tag::string("minecraft:not_a_block")));
        check("minecraft:can_place_on", component("unknown", Tag::int_(3)));
        check("minecraft:can_place_on", component("state", component("level", Tag::int_(4))));
        check("minecraft:can_break", component("nbt", Tag::string("{invalid")));
        check("!minecraft:instrument", Tag::byte(0));
        check("!minecraft:use_cooldown", component("seconds", Tag::float_(2.f)));
        check("minecraft:instrument", Tag::string("minecraft:unknown_horn"));
        check("minecraft:use_cooldown", component("seconds", Tag::int_(2)));
        check("minecraft:use_remainder", list(item()));
        check("minecraft:bundle_contents", list(row(0, item())));
        auto wrong_type = Tag::list(TagType::int_);
        wrong_type.push(Tag::int_(1));
        check("minecraft:charged_projectiles", wrong_type);
        auto removed = component("minecraft:damage", Tag::int_(3));
        removed.set("!minecraft:damage", Tag::compound());
        for (const auto& [name, value] : std::vector<std::pair<std::string, Tag>>{
                {"Slot", Tag::byte(1)}, {"count", Tag::byte(1)}, {"count", Tag::int_(0)}, {"count", Tag::int_(2)},
                {"components", Tag::byte(1)}, {"components", component("!minecraft:custom_data", Tag::int_(1))},
                {"components", component("minecraft:damage", Tag::int_(0))},
                {"components", component("minecraft:damage", Tag::int_(-1))}, {"components", removed}}) {
            auto child = item("minecraft:diamond_pickaxe");
            child.set(name, value);
            check(key, list(row(3, std::move(child))));
        }
        for (auto damage : {65536, 65537}) {
            auto tool = item("minecraft:diamond_sword");
            auto parts = component("minecraft:max_damage", Tag::int_(70000));
            parts.set("minecraft:damage", Tag::int_(damage));
            tool.set("components", std::move(parts));
            check(key, list(row(3, std::move(tool))));
        }
        auto child = item();
        for (int depth = 1; depth <= 17; ++depth) {
            const auto value = list(row(0, std::move(child)));
            if (depth >= 16) check(key, value, depth == 16);
            child = item();
            child.set("components", component(key, value));
        }
    }
}

CIRCUIT_TEST("nested item limits count sparse gaps and bytes across siblings and reject unrepresentable wire values") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(id);
        const auto& bundle = items.bundle;
        const auto stone = items.parse("stone");
        const auto indexed = [&](std::size_t width) {
            std::vector<ItemStack> slots(width);
            slots.back() = stone;
            return items.inside("shulker_box", "container", std::move(slots));
        };
        fixture::Directory dir;
        std::vector<ItemStack> children(16, indexed(256));
        children.back() = indexed(240); // 16 + 15 * 256 + 240 = 4096
        const auto path = dir.root / "valid";
        const auto state = chest({items.inside("stone", "bundle_contents", children)});
        const auto out = anvil::export_world(state, bundle, path, {.expected_entity_namespace = space});
        require(out.has_value(), out ? "" : out.error());
        const auto back = anvil::import_world(path, bundle, {.entity_namespace = space});
        require(back.has_value(), back ? "" : back.error());
        const auto* block = block_entity_at(back->state, origin);
        require(block && block->slots == block_entity_at(state, origin)->slots, "exact aggregate slot limit");
        children.back() = indexed(241);
        const auto oversized = dir.root / "oversized";
        const auto excess = anvil::export_world(chest({items.inside("stone", "bundle_contents", children)}), bundle,
                                                oversized, {.expected_entity_namespace = space});
        require(excess && std::ranges::any_of(excess->notes, [](const auto& note) {
                    return note.contains("block 0 0 0, slot 0") && note.contains("minecraft:container") && note.contains("slot limit");
                }), "the container with one excess slot is named");
        const auto rest = anvil::import_world(oversized, bundle, {.entity_namespace = space});
        children.back() = items.parse("shulker_box");
        require(rest && block_entity_at(rest->state, origin)->slots[0] == items.inside("stone", "bundle_contents", children),
                "only the contents past the slot limit are left out");

        const nested::Stacks stacks{items.tables, items.codec, items.context};
        const auto data = items.codec.type_id("custom_data").value();
        const auto blob = [&](std::size_t n) {
            const auto saved = component("payload", Tag::byte_array(std::vector<std::int8_t>(n, 1)));
            return items.attach("stone", "custom_data", items.codec.from_save(data, saved, items.context).value());
        };
        const auto count = [&](const ItemStack& stack, unsigned n) {
            auto input = Tag::list(TagType::compound);
            for (unsigned i = 0; i < n; ++i) input.push(item());
            nested::Budget budget;
            return stacks.read(nested::Layout::dense, input, {&budget}, [&](const auto&, auto) { return stack; });
        };
        require(count(blob(65536), 15).has_value() && !count(blob(65536), 16), "combined child bytes bounded by replay limit");
        require(count(stone, 256).has_value() && !count(stone, 257), "per-list bound independent of total slots");
        const auto reject = [&](nested::Layout layout, const wire::Bytes& raw) {
            nested::Budget budget;
            const auto result = stacks.write(layout, raw, {&budget}, [](auto&, const auto&, auto) {
                return std::expected<void, std::string>{};
            });
            require(!result, "invalid child must not be saved as an empty slot or truncated");
        };
        reject(nested::Layout::indexed, wire::Writer{}.varint(1).varint(0).take());
        reject(nested::Layout::dense, wire::Writer{}.varint(2).varint(0).varint(0).take());
        reject(nested::Layout::single, wire::Writer{}.varint(1).varint(-1).take());
        reject(nested::Layout::single, wire::Writer{}.varint(100).take());
        reject(nested::Layout::single, wire::Writer{}.varint(1).varint(1).varint(0).varint(0).varint(0).take());
        reject(nested::Layout::dense, wire::Bytes(nested::max_bytes + 1));
    }
}

CIRCUIT_TEST("Anvil dense item components allow counts above the ordinary item limit without relaxing inventory slots") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(id);
        const auto& bundle = items.bundle;
        auto oversized = items.parse("stone");
        oversized.count = 65;
        const auto state = chest({items.inside("bundle", "bundle_contents", {oversized}),
                                  items.inside("crossbow", "charged_projectiles", {oversized}),
                                  items.inside("stone", "use_remainder", {oversized})});
        fixture::Directory dir;
        const auto path = dir.root / "dense";
        const auto out = anvil::export_world(state, bundle, path, {.expected_entity_namespace = space});
        require(out.has_value(), out ? "" : out.error());
        const auto back = anvil::import_world(path, bundle, {.entity_namespace = space});
        require(back.has_value(), back ? "" : back.error());
        const auto* block = block_entity_at(back->state, origin);
        require(block && block->slots == block_entity_at(state, origin)->slots, "all three counts preserved");
        const auto bad = chest({items.inside("stone", "container", {oversized})});
        const auto trimmed = anvil::export_world(bad, bundle, dir.root / "indexed", {.expected_entity_namespace = space});
        require(trimmed && std::ranges::any_of(trimmed->notes, [](const auto& note) {
                    return note.contains("block 0 0 0, slot 0") && note.contains("1 of 65 items");
                }), "indexed container still checks the item limit");
        const auto rest = anvil::import_world(dir.root / "indexed", bundle, {.entity_namespace = space});
        oversized.count = 64;
        require(rest && block_entity_at(rest->state, origin)->slots[0] == items.inside("stone", "container", {oversized}),
                "a full stack is kept");
    }
}

CIRCUIT_TEST("Anvil distinguishes absent, empty and removed death protection in chests and bundles") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const Items source(id);
        const auto parse = [&](const std::string& text) {
            const auto result = circuit::server::item_argument(text, source.tables, source.codec, source.context);
            require(result && result->consumed == text.size(), text);
            return result->stack;
        };
        const auto plain = parse("totem_of_undying");
        const auto removed = parse("totem_of_undying[!death_protection]");
        const auto empty = parse("stone[death_protection={}]");
        const auto guarded = parse("stone[death_protection={death_effects:[{type:clear_all_effects},"
            "{type:apply_effects,effects:[{id:speed,duration:-1,hidden_effect:{duration:77}}]},"
            "{type:play_sound,sound:{sound_id:\"x:bell\",range:4f}}]}]");
        const auto pack = parse("bundle[bundle_contents=[{id:totem_of_undying,components:{\"!death_protection\":{}}},"
                                "{id:stone,components:{death_protection:{}}}]]");
        const auto state = chest({plain, removed, empty, guarded, pack});
        fixture::Directory directory;
        const auto path = directory.root / "protection";
        const auto out = anvil::export_world(state, source.bundle, path, {.expected_entity_namespace = space});
        require(out.has_value(), out ? "" : out.error());
        const auto record = fixture::read(path);
        const auto& rows = field(field(record, "block_entities").items().at(0), "Items").items();
        const auto& actions = field(field(field(rows.at(3), "components"), "minecraft:death_protection"), "death_effects");
        require(actions.items().size() == 3 &&
                field(field(field(actions.items()[1], "effects").items().at(0), "hidden_effect"), "duration") == Tag::int_(77) &&
                field(field(actions.items()[2], "sound"), "range") == Tag::float_(4.f), "typed actions in the saved chest");
        const auto& nested = field(field(rows.at(4), "components"), "minecraft:bundle_contents").items();
        require(field(field(rows.at(1), "components"), "!minecraft:death_protection") == Tag::compound() &&
                field(field(rows.at(2), "components"), "minecraft:death_protection") == Tag::compound() &&
                field(nested.at(0), "components") == field(rows.at(1), "components") &&
                field(nested.at(1), "components") == field(rows.at(2), "components"),
                "a removal and an empty script remain distinct at both levels");
        const auto back = anvil::import_world(path, source.bundle, {.entity_namespace = space});
        require(back.has_value(), back ? "" : back.error());
        const auto* block = block_entity_at(back->state, origin);
        require(block && block->slots == block_entity_at(state, origin)->slots, "all component bytes survive reload");
    }
}
} // namespace
