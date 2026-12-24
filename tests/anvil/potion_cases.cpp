// SPDX-License-Identifier: AGPL-3.0-only
#include "column_fixture.hpp"
#include "../support/scenario.hpp"
#include "../../src/server/item_argument.hpp"
#include <circuit/server/anvil.hpp>
#include <circuit/server/components.hpp>
#include <limits>

namespace {
using namespace circuit::test;
namespace fixture = circuit::test::column_fixture;
namespace anvil = circuit::server::anvil;
namespace wire = circuit::protocol;
using fixture::Tag;
using fixture::TagType;
constexpr circuit::entity::Uuid space{41, 42};
constexpr BlockPos origin{0, 0, 0};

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

ItemStack parsed(int version, const std::string& text) {
    const auto& codec = *wire::ComponentCodec::for_protocol(version);
    const auto& tables = *wire::ContentTables::for_protocol(version);
    const auto item = circuit::server::item_argument(text, tables, codec, circuit::server::component_context(version));
    require(item && text.size() == item->consumed, text);
    return item->stack;
}

const Tag& field(const Tag& parent, std::string_view name) {
    const auto* child = parent.find(name);
    require(child != nullptr, name);
    return *child;
}

// Keep just one block section and its chest so the uncompressed test record
// fits a single region sector. The other test uses the real zlib export.
Tag minimal(int data_version, const Tag& record, const Tag& components) {
    auto root = fixture::basic(data_version);
    auto section = Tag::compound();
    section.set("Y", Tag::byte(0));
    for (const auto& part : field(record, "sections").items())
        if (field(part, "Y").integer() == 0) section.set("block_states", field(part, "block_states"));
    auto sections = Tag::list(TagType::compound);
    sections.push(std::move(section));
    root.set("sections", std::move(sections));
    auto block = field(record, "block_entities").items().at(0);
    auto item = field(block, "Items").items().at(0);
    item.set("components", components);
    auto contents = Tag::list(TagType::compound);
    contents.push(std::move(item));
    block.set("Items", std::move(contents));
    auto entities = Tag::list(TagType::compound);
    entities.push(std::move(block));
    root.set("block_entities", std::move(entities));
    return root;
}

CIRCUIT_TEST("Anvil chest potions preserve observed component bytes, signed NBT tags, removals and suffixes") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto version = bundle.protocol;
        const auto& codec = *wire::ComponentCodec::for_protocol(version);
        const auto type = codec.type_id("potion_contents").value();
        const auto mixed = parsed(version, "splash_potion[potion_contents={potion:healing,custom_color:1122867,"
            "custom_effects:[{id:speed,duration:100,amplifier:1,show_particles:false,show_icon:false}]}]");
        const std::string named = "splash_potion[potion_contents={potion:swiftness,custom_name:test,"
            "custom_effects:[{id:strength,duration:123}]}";
        const auto scaled = parsed(version, named + (version == 772 ? ",potion_duration_scale=0.5f]" : "]"));
        auto removed = mixed;
        removed.components = ComponentPatch::make(version, {}, {type}, {});
        auto state = chest({mixed, scaled, parsed(version, "tipped_arrow[potion_contents=water]"), removed});
        fixture::Directory dir;
        const auto path = dir.root / "world";
        const auto out = anvil::export_world(state, bundle, path, {.expected_entity_namespace = space});
        require(out.has_value(), out ? "" : out.error());
        const auto record = fixture::read(path);
        const auto& rows = field(field(record, "block_entities").items().at(0), "Items").items();
        require(rows.size() == 4, "all occupied slots");
        const auto key = "minecraft:potion_contents";
        const auto& first = field(field(rows.at(0), "components"), key);
        const auto& effect = field(first, "custom_effects").items().at(0);
        require(field(first, "potion") == Tag::string("minecraft:healing") && field(first, "custom_color") == Tag::int_(1122867) &&
                field(effect, "id") == Tag::string("minecraft:speed") && field(effect, "duration") == Tag::int_(100) &&
                field(effect, "amplifier") == Tag::byte(1) && field(effect, "show_particles") == Tag::byte(0) &&
                field(effect, "show_icon") == Tag::byte(0), "typed fields from the two inventory captures");
        const auto& second = field(rows.at(1), "components");
        const auto& potion = field(second, key);
        const auto* scale = second.find("minecraft:potion_duration_scale");
        require(field(potion, "custom_name") == Tag::string("test") &&
                field(field(potion, "custom_effects").items().at(0), "show_icon") == Tag::byte(1) &&
                (version == 772 ? scale && *scale == Tag::float_(0.5f) : !scale), "suffix and versioned scale");
        require(field(field(field(rows.at(2), "components"), key), "potion") == Tag::string("minecraft:water") &&
                field(field(rows.at(3), "components"), "!minecraft:potion_contents") == Tag::compound(), "preset and removal");
        const auto back = anvil::import_world(path, bundle, {.entity_namespace = space});
        require(back.has_value(), back ? "" : back.error());
        const auto* block = block_entity_at(back->state, origin);
        require(block && block->slots == block_entity_at(state, origin)->slots, "every stack byte and removal restored");
        wire::Writer writer;
        codec.write(writer, {}, block->slots.front().components);
        const auto expected = wire::Writer{}.varint(1).varint(0).varint(version == 769 ? 41 : 42)
            .boolean(true).varint(24).boolean(true).i32(1122867).varint(1).varint(0).varint(1).varint(100)
            .boolean(false).boolean(false).boolean(false).boolean(false).boolean(false).take();
        require(writer.bytes() == expected, "component bytes captured from the official slot update");
    }
}

CIRCUIT_TEST("Anvil rejects unsupported potion fields, invalid removals, scales and cross-protocol patches") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto version = bundle.protocol;
        const auto other = version == 772 ? 769 : 772;
        fixture::Directory dir;
        const auto path = dir.root / "source";
        const auto initial = chest({parsed(version, "splash_potion[potion_contents=water]")});
        require(anvil::export_world(initial, bundle, path, {.expected_entity_namespace = space}).has_value(), "base column");
        const auto original = fixture::read(path);
        const auto key = "minecraft:potion_contents";
        const auto check = [&](const std::string& name, const Tag& value, bool good = false) {
            auto components = Tag::compound();
            components.set(name, value);
            fixture::write(path, minimal(bundle.data_version, original, components));
            const auto back = anvil::import_world(path, bundle, {.entity_namespace = space});
            if (good) require(back.has_value(), back ? "" : back.error());
            else require(!back && back.error().contains("potion"), "explicit unsupported potion");
        };
        auto contents = Tag::compound();
        contents.set("potion", Tag::string("minecraft:water"));
        check(key, contents, true);
        check("!minecraft:potion_contents", contents);
        contents.set("potion", Tag::string("mod:unknown"));
        check(key, contents);
        contents.set("potion", Tag::string("minecraft:water"));
        contents.set("hidden", Tag::byte(1));
        check(key, contents);
        for (const auto& [name, value] : std::vector<std::pair<std::string, Tag>>{
                {"hidden_effect", Tag::compound()}, {"amplifier", Tag::int_(2)}, {"id", Tag::string("mod:unknown")},
                {"duration", Tag::int_(0)}, {"show_icon", Tag::byte(2)}}) {
            auto effect = Tag::compound();
            effect.set("id", Tag::string("minecraft:speed"));
            effect.set("duration", Tag::int_(60));
            effect.set(name, value);
            auto list = Tag::list(TagType::compound);
            list.push(std::move(effect));
            auto custom = Tag::compound();
            custom.set("custom_effects", std::move(list));
            check(key, custom);
        }
        for (auto scale : {Tag::float_(-0.5f), Tag::float_(std::numeric_limits<float>::infinity()), Tag::int_(1)})
            check("minecraft:potion_duration_scale", scale);
        check("minecraft:potion_duration_scale", Tag::float_(0), version == 772);
        const auto target = dir.root / "other";
        const auto foreign = chest({parsed(other, "splash_potion[potion_contents=water]")});
        const auto blocked = anvil::export_world(foreign, bundle, target, {.expected_entity_namespace = space});
        require(!blocked && blocked.error().contains("protocol") && !fixture::fs::exists(target), "no reinterpreted component id");
    }
}

CIRCUIT_TEST("drinkable potion commands and nested saves preserve signed durations and visible levels") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto version = bundle.protocol;
        const auto& codec = *wire::ComponentCodec::for_protocol(version);
        const auto& tables = *wire::ContentTables::for_protocol(version);
        const std::string start = "potion[potion_contents={custom_effects:[{id:speed";
        const std::string end = "}]}]";
        const auto zero = parsed(version, start + end);
        require(zero == parsed(version, start + ",duration:0" + end), "omitted duration and zero share the slot bytes");
        const auto mixed = parsed(version, start + ",duration:-2,amplifier:255,show_icon:0b" + end);
        const auto hidden = parsed(version, start + ",duration:14,hidden_effect:{duration:333}" + end);
        require(hidden == parsed(version, start + ",duration:14" + end), "validate hidden details before dropping them");
        wire::Writer writer;
        codec.write(writer, {}, hidden.components);
        const auto expected = wire::Writer{}.varint(1).varint(0).varint(version == 769 ? 41 : 42)
            .boolean(false).boolean(false).varint(1).varint(0).varint(0).varint(14)
            .boolean(false).boolean(true).boolean(true).boolean(false).boolean(false).take();
        require(writer.bytes() == expected, "the two official servers send no hidden level in the potion");
        for (const auto& text : {start + ",hidden_effect:2" + end, start + ",hidden_effect:[]" + end,
                                start + ",duration:\"0\"" + end, "splash_" + start + ",duration:-1" + end})
            require(!circuit::server::item_argument(text, tables, codec, {}), text);
        const std::string nested_drink =
            R"(bundle[bundle_contents=[{id:potion,components:{potion_contents:{custom_effects:[{id:speed,duration:-1}]}}}]])";
        require(!circuit::server::item_argument(nested_drink, tables, codec, {}),
                "the child needs a populated item registry");
        const auto nested = parsed(version, nested_drink);
        const auto state = chest({zero, mixed, hidden, nested});
        fixture::Directory dir;
        const auto path = dir.root / "drinks";
        const auto written = anvil::export_world(state, bundle, path, {.expected_entity_namespace = space});
        require(written.has_value(), written ? "" : written.error());
        const auto column = fixture::read(path);
        const auto& rows = field(field(column, "block_entities").items().at(0), "Items").items();
        const auto top = [&](std::size_t n) -> const Tag& {
            return field(field(field(rows.at(n), "components"), "minecraft:potion_contents"), "custom_effects").items().at(0);
        };
        require(!top(0).find("duration") && field(top(0), "show_icon") == Tag::byte(1), "zero is the default duration");
        require(field(top(1), "duration") == Tag::int_(-2) && field(top(1), "amplifier") == Tag::byte(-1) &&
                field(top(1), "show_icon") == Tag::byte(0), "typed negative duration and unsigned amplifier");
        require(!top(2).find("hidden_effect"), "command normalization precedes saving");
        const auto back = anvil::import_world(path, bundle, {.entity_namespace = space});
        require(back && block_entity_at(back->state, origin)->slots == block_entity_at(state, origin)->slots,
                "lossless reload including the nested potion");
        auto first = top(0);
        first.set("hidden_effect", Tag::compound());
        auto list = Tag::list(TagType::compound);
        list.push(std::move(first));
        auto tag = Tag::compound();
        tag.set("custom_effects", std::move(list));
        auto components = Tag::compound();
        components.set("minecraft:potion_contents", std::move(tag));
        fixture::write(path, minimal(bundle.data_version, column, components));
        const auto refused = anvil::import_world(path, bundle, {.entity_namespace = space});
        require(!refused && refused.error().contains("potion"), "an existing hidden field cannot be silently erased");
    }
}

} // namespace
