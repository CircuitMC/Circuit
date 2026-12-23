// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/protocol/components.hpp>

namespace circuit::test {
namespace {
using namespace protocol;
using nbt::Tag;
using nbt::TagType;

CIRCUIT_TEST("firework components preserve both color formats and the unsigned flight byte") {
    for (auto version : {769, 772}) {
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto star = codec.type_id("firework_explosion").value();
        const auto rocket = codec.type_id("fireworks").value();
        // The burst in a preloaded crossbow. Both versions send these
        // same bytes after their respective fireworks component ids.
        const auto burst = Writer{}.varint(4).varint(2).i32(1).i32(335577).varint(2).i32(8).i32(9).boolean(true).boolean(true).take();
        const auto wire = Writer{}.varint(3).varint(1).raw(burst).take();
        const auto data = codec.to_save(rocket, wire, {}).value();
        require(*data.find("flight_duration") == Tag::byte(3), "flight is a Byte");
        const auto& explosion = data.find("explosions")->items().at(0);
        require(*explosion.find("shape") == Tag::string("burst") && *explosion.find("has_trail") == Tag::boolean(true) &&
                *explosion.find("has_twinkle") == Tag::boolean(true), "burst and flags");
        const auto& colors = *explosion.find("colors");
        const auto& fades = *explosion.find("fade_colors");
        if (version == 769) {
            require(colors == Tag::int_array({1, 335577}) && fades == Tag::int_array({8, 9}), "Int arrays in 1.21.4");
        } else {
            require(colors.element() == TagType::int_ && colors.items() == std::vector{Tag::int_(1), Tag::int_(335577)} &&
                    fades.element() == TagType::int_ && fades.items() == std::vector{Tag::int_(8), Tag::int_(9)}, "Int lists in 1.21.8");
        }
        require(codec.from_save(rocket, data, {}) == wire && codec.from_save(star, explosion, {}) == burst &&
                codec.to_save(star, burst, {}) == explosion, "same format in a star and in a rocket");
        for (int flight : {0, 1, 127, 128, 255}) {
            const auto raw = Writer{}.varint(flight).varint(0).take();
            const auto saved = codec.to_save(rocket, raw, {}).value();
            require((flight ? *saved.find("flight_duration") == Tag::byte(static_cast<std::int8_t>(flight)) :
                              saved == Tag::compound()) && codec.from_save(rocket, saved, {}) == raw,
                    "unsigned flight, zero and empty list omitted");
        }
        auto stars = Tag::list(TagType::compound);
        for (int i = 0; i < 256; ++i) stars.push(explosion);
        auto full = Tag::compound();
        full.set("explosions", stars);
        const auto encoded = codec.from_save(rocket, full, {}).value();
        require(codec.to_save(rocket, encoded, {}) == full, "256 explosions");
        stars.push(explosion);
        full.set("explosions", stars);
        Writer excess;
        excess.varint(0).varint(257);
        for (int i = 0; i < 257; ++i) excess.raw(burst);
        require(!codec.from_save(rocket, full, {}) && !codec.to_save(rocket, excess.bytes(), {}),
                "a fully encoded 257th explosion cannot disappear");
        for (const auto& bad : {Writer{}.varint(256).varint(0).take(), Writer{}.varint(-1).varint(0).take(),
                                Writer{}.varint(1).varint(256).take(), Writer{}.varint(1).varint(1).take(),
                                Writer{}.raw(wire).u8(0).take()})
            require(!codec.to_save(rocket, bad, {}), "invalid, truncated or trailing rocket bytes");
        auto invalid = explosion;
        invalid.set("extra", Tag::int_(42));
        require(!codec.from_save(star, invalid, {}), "unrecognized saved fields must not disappear");
        invalid = explosion;
        invalid.set("colors", version == 769 ? Tag::list(TagType::int_) : Tag::int_array({1}));
        require(!codec.from_save(star, invalid, {}), "foreign save types are not silently converted");
        auto wrong = data;
        wrong.set("flight_duration", Tag::int_(9));
        require(!codec.from_save(rocket, wrong, {}), "wrong duration type");
        for (auto shape : {-1, 5, 99}) {
            const auto bad = Writer{}.varint(shape).varint(0).varint(0).boolean(false).boolean(false).take();
            require(!codec.to_save(star, bad, {}), "outside shape range");
        }
    }
}
} // namespace
} // namespace circuit::test
