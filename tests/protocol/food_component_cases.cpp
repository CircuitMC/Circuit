// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/protocol/components.hpp>
#include <limits>

namespace circuit::test {
namespace {
using namespace protocol;
using nbt::Tag;
using nbt::TagType;

CIRCUIT_TEST("food retains a nonnegative Int, the Float saturation amount and the optional always-eat flag") {
    for (int version : {769, 772}) {
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto type = codec.type_id("food").value();
        require(type == (version == 769 ? 21 : 20) && codec.type_id("consumable") == type + 1 &&
                codec.type_id("use_remainder") == type + 2, "consecutive component ids");
        auto food = Tag::compound();
        food.set("nutrition", Tag::int_(3));
        food.set("saturation", Tag::float_(1.5f));
        food.set("can_always_eat", Tag::boolean(true));
        auto bytes = Writer{}.varint(3).f32(1.5f).boolean(true).take();
        require(codec.from_save(type, food, {}).value() == bytes && codec.to_save(type, bytes, {}).value() == food,
                "the apple fixture's saturation is an amount");
        bytes.pop_back();
        require(!codec.to_save(type, bytes, {}), "the wire flag is required");
        bytes.push_back(std::byte{2});
        require(!codec.to_save(type, bytes, {}), "invalid Boolean");
        for (float saturation : {-1.f, -0.f, 0.f, 1.f, std::numeric_limits<float>::infinity()}) {
            auto raw = Writer{}.varint(0).f32(saturation).boolean(false).take();
            const auto saved = codec.to_save(type, raw, {}).value();
            require(!saved.find("can_always_eat") && codec.from_save(type, saved, {}).value() == raw,
                    "preserve the exact Float bits on disk");
        }
        food.set("nutrition", Tag::int_(-1));
        require(!codec.from_save(type, food, {}), "negative food points");
        food.set("nutrition", Tag::int_(0));
        food.set("saturation", Tag::double_(2.0));
        require(!codec.from_save(type, food, {}), "the save form needs a Float");
        food.set("saturation", Tag::float_(std::numeric_limits<float>::quiet_NaN()));
        require(!codec.from_save(type, food, {}), "a NaN payload cannot be normalized safely");
    }
}

CIRCUIT_TEST("the consumable save form distinguishes registry sounds from inline sounds and rejects lost fields") {
    for (int version : {769, 772}) {
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto type = codec.type_id("consumable").value();
        const auto plain = Writer{}.f32(1.6f).varint(1).varint(version == 769 ? 602 : 615).boolean(true).varint(0).take();
        auto menu = Tag::compound();
        require(codec.from_save(type, menu, {}).value() == plain && codec.to_save(type, plain, {}).value() == menu,
                "omitted fields reproduce the ordinary eat animation and sound");
        auto sound = Tag::compound();
        sound.set("sound_id", Tag::string("minecraft:entity.generic.eat"));
        sound.set("range", Tag::float_(-4.f));
        menu.set("consume_seconds", Tag::float_(0));
        menu.set("animation", Tag::string("drink"));
        menu.set("sound", sound);
        menu.set("has_consume_particles", Tag::boolean(false));
        const auto raw = codec.from_save(type, menu, {}).value();
        require(codec.to_save(type, raw, {}).value() == menu, "an inline event keeps its range and representation");
        for (std::size_t n = 0; n < raw.size(); ++n)
            require(!codec.to_save(type, std::span(raw).first(n), {}), "no truncated records");
        auto extra = raw;
        extra.push_back(std::byte{});
        require(!codec.to_save(type, extra, {}), "no trailing bytes");
        menu.set("consume_seconds", Tag::float_(-1));
        require(!codec.from_save(type, menu, {}), "negative duration");
        menu.set("consume_seconds", Tag::float_(std::numeric_limits<float>::infinity()));
        require(!codec.from_save(type, menu, {}), "nonfinite duration");
        menu.set("consume_seconds", Tag::float_(2.f));
        auto effects = Tag::list(TagType::compound);
        effects.push(Tag::compound());
        menu.set("on_consume_effects", std::move(effects));
        require(!codec.from_save(type, menu, {}), "an unknown action cannot disappear");
    }
}

} // namespace
} // namespace circuit::test
