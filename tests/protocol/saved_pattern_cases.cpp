// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/protocol/components.hpp>

namespace circuit::test {
namespace {
using namespace protocol;
using nbt::Tag;
using nbt::TagType;

// Deliberately small registries with distinct ids in each direction.
ComponentContext registry() {
    ComponentContext ctx;
    ctx.synced = [](std::string_view name) -> std::optional<std::uint32_t> {
        if (name == "trim_material" || name == "trim_pattern" || name == "banner_pattern") return 2;
        return {};
    };
    ctx.name_of = [](std::string_view name, std::uint32_t id) -> std::optional<std::string_view> {
        if (id >= 2) return {};
        if (name == "trim_material") return !id ? "minecraft:iron" : "minecraft:gold";
        if (name == "trim_pattern") return !id ? "minecraft:coast" : "minecraft:sentry";
        if (name == "banner_pattern") return !id ? "minecraft:stripe_top" : "minecraft:cross";
        return {};
    };
    ctx.id_of = [lookup = ctx.name_of](std::string_view name, std::string_view key) -> std::optional<std::uint32_t> {
        for (std::uint32_t i : {0u, 1u})
            if (lookup(name, i) == key) return i;
        return {};
    };
    return ctx;
}

CIRCUIT_TEST("named armor trims retain the legacy tooltip flag and reject fields absent from modern saves") {
    const auto ctx = registry();
    for (int version : {769, 772}) {
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto type = codec.type_id("trim").value();
        auto trim = Tag::compound();
        trim.set("material", Tag::string("minecraft:gold"));
        trim.set("pattern", Tag::string("minecraft:coast"));
        auto bits = Writer{}.varint(2).varint(1).take();
        if (version == 769) bits.push_back(std::byte{1});
        require(codec.from_save(type, trim, ctx) == bits && codec.to_save(type, bits, ctx) == trim, "default visibility");
        require(!codec.from_save(type, trim, {}) && !codec.to_save(type, bits, {}), "the registry is required both ways");
        trim.set("material", Tag::string("minecraft:iron"));
        trim.set("pattern", Tag::string("minecraft:sentry"));
        trim.set("show_in_tooltip", Tag::byte(0));
        auto hidden = Writer{}.varint(1).varint(2).u8(0).take();
        if (version == 769) {
            require(codec.from_save(type, trim, ctx) == hidden && codec.to_save(type, hidden, ctx) == trim, "hidden legacy trim");
            hidden.pop_back();
            require(!codec.to_save(type, hidden, ctx), "missing tooltip flag");
        } else require(!codec.from_save(type, trim, ctx) && !codec.to_save(type, hidden, ctx), "no legacy display flag");
        trim.set("show_in_tooltip", Tag::int_(0));
        require(!codec.from_save(type, trim, ctx), "wrong tag width");
        trim.set("show_in_tooltip", Tag::byte(0));
        trim.set("unknown", Tag::byte(1));
        require(!codec.from_save(type, trim, ctx), "unknown fields are not discarded");
        require(!codec.to_save(type, Bytes{std::byte{0}}, ctx), "inline material unsupported");
    }
}

CIRCUIT_TEST("named banner patterns preserve ordered layers, registry names and base dye colors") {
    const auto ctx = registry();
    for (int version : {769, 772}) {
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto type = codec.type_id("banner_patterns").value();
        const auto base = codec.type_id("base_color").value();
        auto layers = Tag::list(TagType::compound);
        auto layer = Tag::compound();
        layer.set("pattern", Tag::string("minecraft:cross"));
        layer.set("color", Tag::string("blue"));
        layers.push(layer);
        auto direct = Tag::compound();
        direct.set("asset_id", Tag::string("minecraft:creeper"));
        direct.set("translation_key", Tag::string("k"));
        auto mixed = layers;
        layer.set("pattern", direct);
        layer.set("color", Tag::string("lime"));
        mixed.push(layer);
        const auto inline_bytes = Writer{}.varint(2).varint(2).varint(11).varint(0).string("minecraft:creeper").string("k").varint(5).take();
        require(codec.from_save(type, mixed, ctx) == inline_bytes && codec.to_save(type, inline_bytes, ctx) == mixed,
                "a registry entry followed by the inline layer of the official save");
        direct.set("extra", Tag::byte(1));
        layer.set("pattern", direct);
        mixed.push(layer);
        require(!codec.from_save(type, mixed, ctx), "a third field in the definition must not be discarded");
        layer.set("pattern", Tag::string("minecraft:stripe_top"));
        layer.set("color", Tag::string("red"));
        layers.push(layer);
        const auto bytes = Writer{}.varint(2).varint(2).varint(11).varint(1).varint(14).take();
        require(codec.from_save(type, layers, ctx) == bytes && codec.to_save(type, bytes, ctx) == layers, "two ordered layers");
        require(!codec.from_save(type, layers, {}) && !codec.to_save(type, bytes, {}), "registry required");
        require(codec.from_save(base, Tag::string("orange"), {}) == Bytes{std::byte{1}} &&
                codec.to_save(base, Bytes{std::byte{0}}, {}) == Tag::string("white"), "static dye ids");
        require(!codec.from_save(base, Tag::string("unknown"), {}) && !codec.to_save(base, Bytes{std::byte{16}}, {}), "invalid dye");
        layer.set("custom", Tag::byte(1));
        layers.push(layer);
        require(!codec.from_save(type, layers, ctx), "do not erase custom layer data");
        require(!codec.from_save(type, Tag::list(TagType::string), ctx), "wrong element type");
        require(codec.to_save(type, Bytes{std::byte{0}}, ctx) == Tag::list(TagType::end),
                "an explicit empty layer list uses the observed end tag");
        require(!codec.to_save(type, Bytes{std::byte{1}, std::byte{0}}, ctx), "inline pattern unsupported");
    }
}

} // namespace
} // namespace circuit::test
