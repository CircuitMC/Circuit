// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/protocol/components.hpp>
#include <limits>

namespace circuit::test {
namespace {
using namespace protocol;
using nbt::Tag;
using nbt::TagType;

CIRCUIT_TEST("death protection stores an action list without a consumable header on both releases") {
    for (int version : {769, 772}) {
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto type = codec.type_id("death_protection").value();
        require(type == 32, "the captured component number");
        const auto empty = codec.from_save(type, Tag::compound(), {});
        require(empty && *empty == Bytes{std::byte{0}} && codec.to_save(type, *empty, {}) == Tag::compound(),
                "an empty action list is still a present component");
        // The clear action in the two component fixtures is 20 01 02.
        const auto clear = Writer{}.varint(1).varint(2).take();
        const auto saved = codec.to_save(type, clear, {}).value();
        const auto* script = saved.find("death_effects");
        require(script && script->items().size() == 1 &&
                *script->items().front().find("type") == Tag::string("minecraft:clear_all_effects") &&
                codec.from_save(type, saved, {}) == clear, "clear uses the death-specific key");

        ComponentContext ctx;
        ctx.name_of = [](std::string_view key, std::uint32_t n) -> std::optional<std::string_view> {
            if (key == "mob_effect" && n == 0) return "minecraft:speed";
            return {};
        };
        ctx.id_of = [](std::string_view key, std::string_view id) -> std::optional<std::uint32_t> {
            if (key == "mob_effect" && id == "minecraft:speed") return 0;
            return {};
        };
        const auto raw = Writer{}.varint(5).varint(0).varint(1).varint(0)
            .varint(255).varint(-1).boolean(true).boolean(false).boolean(true).boolean(true)
            .varint(0).varint(99).boolean(false).boolean(true).boolean(true).boolean(false).f32(.25f)
            .varint(1).varint(2).varint(0).varint(2).varint(3).f32(5.f)
            .varint(4).varint(0).string("x:bell").boolean(true).f32(-3.f).take();
        const auto fields = codec.to_save(type, raw, ctx).value();
        const auto& actions = fields.find("death_effects")->items();
        require(actions.size() == 5 && actions[0].find("effects")->items()[0].find("hidden_effect") &&
                actions[4].find("sound")->find("range")->real() == -3.f, "nested levels and signed sound ranges");
        require(codec.from_save(type, fields, ctx) == raw, "all five actions retain their complete bytes");
        require(!codec.to_save(type, raw, {}) && !codec.from_save(type, fields, {}),
                "a missing effect registry cannot manufacture a level");
        auto trailing = raw;
        trailing.push_back(std::byte{0});
        require(!codec.to_save(type, trailing, ctx), "reject trailing data");
        for (std::size_t n = 0; n < raw.size(); ++n)
            require(!codec.to_save(type, std::span(raw).first(n), ctx), "no truncated action may disappear");
        for (const auto& bad : {Writer{}.varint(1).varint(5).take(),
                               Writer{}.varint(1).varint(3).f32(0.f).take(),
                               Writer{}.varint(1).varint(3).f32(std::numeric_limits<float>::infinity()).take(),
                               Writer{}.varint(1).varint(0).varint(0).f32(1.1f).take()})
            require(!codec.to_save(type, bad, ctx), "unknown action, invalid diameter or chance");
        auto extra = fields;
        extra.set("on_consume_effects", *script);
        require(!codec.from_save(type, extra, ctx), "a foreign field may not vanish from a saved item");
        auto choices = Tag::list(TagType::compound);
        for (int i = 0; i < 1024; ++i) choices.push(script->items().front());
        auto maximum = Tag::compound();
        maximum.set("death_effects", choices);
        require(codec.from_save(type, maximum, {}).has_value(), "the exact action limit fits");
        choices.push(script->items().front());
        maximum.set("death_effects", std::move(choices));
        require(!codec.from_save(type, maximum, {}), "a list past the limit rejects the entire component");
    }
}
} // namespace
} // namespace circuit::test
