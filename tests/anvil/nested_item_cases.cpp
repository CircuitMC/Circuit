// SPDX-License-Identifier: AGPL-3.0-only
#include "column_fixture.hpp"
#include "nested_fixture.hpp"
#include "../../src/server/anvil_nested.hpp"
#include <circuit/server/anvil.hpp>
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
                {"components", component("minecraft:damage", Tag::int_(65536))}, {"components", removed}}) {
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
        const auto invalid = dir.root / "oversized";
        const auto failed = anvil::export_world(chest({items.inside("stone", "bundle_contents", children)}), bundle,
                                                invalid, {.expected_entity_namespace = space});
        require(!failed && failed.error().contains("slot limit") && !fixture::fs::exists(invalid), "one excess slot is rejected");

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
        require(!anvil::export_world(bad, bundle, dir.root / "indexed", {.expected_entity_namespace = space}),
                "indexed container still checks the item limit");
    }
}
} // namespace
