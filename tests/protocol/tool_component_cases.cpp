// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/protocol/components.hpp>
#include <circuit/protocol/content.hpp>

namespace circuit::test {
namespace {
using namespace protocol;
using nbt::Tag;
using nbt::TagType;

Tag object(std::initializer_list<std::pair<const char*, Tag>> fields) {
    auto out = Tag::compound();
    for (const auto& [key, value] : fields) out.set(key, value);
    return out;
}
Tag list(std::initializer_list<Tag> values) {
    auto out = Tag::list(TagType::end);
    for (const auto& value : values) out.push(value);
    return out;
}
Tag s(std::string text) { return Tag::string(std::move(text)); }

// The saved values are those of the chest contents in tests/fixtures/anvil.
CIRCUIT_TEST("tools, lodestones and repair materials convert between the sent and the saved form") {
    for (const int version : {769, 772}) {
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto& tables = *ContentTables::for_protocol(version);
        ComponentContext context;
        context.items = context.blocks = 5000;
        const auto same = [&](std::string_view key, const Bytes& wire, const Tag& saved) {
            const auto type = codec.type_id(key).value();
            const auto bytes = codec.from_save(type, saved, context);
            require(bytes.has_value(), bytes ? "" : bytes.error());
            require(*bytes == wire, std::format("{} {}: sent bytes", version, key));
            const auto back = codec.to_save(type, *bytes, context);
            require(back && nbt::canonical(*back) == nbt::canonical(saved), std::format("{} {}: saved form", version, key));
        };
        same("lodestone_tracker", Writer{}.boolean(true).string("minecraft:overworld").position({1, -60, 1}).boolean(false).take(),
             object({{"target", object({{"dimension", s("minecraft:overworld")}, {"pos", Tag::int_array({1, -60, 1})}})},
                     {"tracked", Tag::boolean(false)}}));
        same("lodestone_tracker", Writer{}.boolean(false).boolean(true).take(), Tag::compound());
        same("enchantable", Writer{}.varint(3).take(), object({{"value", Tag::int_(3)}}));
        const auto stick = tables.item_id("minecraft:stick").value(), stone = tables.item_id("minecraft:stone").value();
        same("repairable", Writer{}.varint(2).varint(stick).take(), object({{"items", s("minecraft:stick")}}));
        same("repairable", Writer{}.varint(3).varint(stone).varint(stick).take(),
             object({{"items", list({s("minecraft:stone"), s("minecraft:stick")})}}));
        auto tool = Writer{};
        tool.varint(1).varint(0).string("minecraft:logs").boolean(true).f32(4).boolean(true).boolean(true).f32(2).varint(3);
        if (version == 772) tool.boolean(true);
        same("tool", tool.take(),
             object({{"rules", list({object({{"blocks", s("#minecraft:logs")}, {"speed", Tag::float_(4)},
                                             {"correct_for_drops", Tag::boolean(true)}})})},
                     {"default_mining_speed", Tag::float_(2)}, {"damage_per_block", Tag::int_(3)}}));
        auto plain = Writer{};
        plain.varint(0).f32(1).varint(1);
        if (version == 772) plain.boolean(false);
        auto bare = object({{"rules", Tag::list(TagType::end)}});
        if (version == 772) bare.set("can_destroy_blocks_in_creative", Tag::boolean(false));
        same("tool", plain.take(), bare);
        if (version == 772)
            same("weapon", Writer{}.varint(2).f32(5).take(),
                 object({{"item_damage_per_attack", Tag::int_(2)}, {"disable_blocking_for_seconds", Tag::float_(5)}}));

        const auto bad = [&](std::string_view key, const Tag& value) {
            require(!codec.from_save(codec.type_id(key).value(), value, context), std::format("{} {}", version, key));
        };
        bad("tool", Tag::compound());
        bad("tool", object({{"rules", list({object({{"blocks", s("minecraft:nope")}})})}}));
        bad("repairable", object({{"items", s("minecraft:nope")}}));
        bad("enchantable", object({{"value", Tag::int_(0)}}));
        bad("lodestone_tracker", object({{"target", object({{"dimension", s("minecraft:overworld")}})}}));
    }
}

CIRCUIT_TEST("paintings and animal variants are saved by their registry names") {
    const auto& codec = *ComponentCodec::for_protocol(772);
    ComponentContext context;
    context.synced = [](std::string_view) { return std::optional<std::uint32_t>(4); };
    context.name_of = [](std::string_view registry, std::uint32_t id) -> std::optional<std::string_view> {
        if (id != 2) return {};
        if (registry == "painting_variant") return "minecraft:kebab";
        if (registry == "wolf_variant") return "minecraft:ashen";
        return {};
    };
    context.id_of = [](std::string_view registry, std::string_view name) -> std::optional<std::uint32_t> {
        const auto known = registry == "painting_variant" ? "minecraft:kebab" : registry == "wolf_variant" ? "minecraft:ashen" : "";
        return name == known ? std::optional<std::uint32_t>(2) : std::nullopt;
    };
    for (const auto& [key, name, wire] : {std::tuple{"painting/variant", "minecraft:kebab", 3},
                                          std::tuple{"wolf/variant", "minecraft:ashen", 2}}) {
        const auto type = codec.type_id(key).value();
        const auto bytes = codec.from_save(type, s(name), context);
        require(bytes && *bytes == Writer{}.varint(wire).take(), bytes ? key : bytes.error());
        const auto back = codec.to_save(type, *bytes, context);
        require(back && *back == s(name), key);
        require(!codec.from_save(type, s("minecraft:nope"), context), "an unknown entry");
    }
    const auto collar = codec.type_id("wolf/collar").value();
    const auto red = codec.from_save(collar, s("red"), {});
    require(red && *codec.to_save(collar, *red, {}) == s("red"), "a collar");
}
} // namespace
} // namespace circuit::test
