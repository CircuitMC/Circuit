// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/protocol/components.hpp>

namespace circuit::test {
namespace {
using namespace protocol;
using nbt::Tag;
using nbt::TagType;

CIRCUIT_TEST("block state item properties retain strings and reject ambiguous maps on save") {
    for (int version : {769, 772}) {
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto type = codec.type_id("block_state").value();
        require(type == (version == 769 ? 63 : 67), "release property id");
        auto fields = Tag::compound();
        fields.set("honey_level", Tag::string("3"));
        const auto bytes = Writer{}.varint(1).string("honey_level").string("3").take();
        require(codec.from_save(type, fields, {}).value() == bytes && codec.to_save(type, bytes, {}).value() == fields,
                "bee nest fixture property");
        fields.set("age", Tag::string("00"));
        fields.set("x:y", Tag::string("a b"));
        auto raw = codec.from_save(type, fields, {}).value();
        const auto back = codec.to_save(type, raw, {}).value();
        require(nbt::canonical(back) == nbt::canonical(fields) && codec.from_save(type, back, {}).value() == raw,
                "save all strings regardless of block ownership");
        raw.push_back(std::byte{0});
        require(!codec.to_save(type, raw, {}), "trailing byte");
        const auto repeated = Writer{}.varint(2).string("a").string("1").string("a").string("2").take();
        require(!codec.to_save(type, repeated, {}), "a repeated name has no lossless compound form");
        fields.set("age", Tag::int_(3));
        require(!codec.from_save(type, fields, {}), "no numeric property coercion");
        fields.set("age", Tag::string(std::string(32768, 'a')));
        require(!codec.from_save(type, fields, {}), "too many UTF-16 units");
        fields.set("age", Tag::string(std::string(32767, '\0') + "a"));
        require(!codec.from_save(type, fields, {}), "string limits apply before writing");
        std::string wide;
        for (int i = 0; i < 22000; ++i) wide += "\xe6\xb0\xb4";
        fields.set("age", Tag::string(wide));
        require(!codec.from_save(type, fields, {}) &&
                !codec.to_save(type, Writer{}.varint(1).string("age").string(wide).bytes(), {}),
                "the same property must also fit modified UTF-8 in a region");
    }
}

CIRCUIT_TEST("bees keep ordered optional compounds and two signed Int timers in both releases") {
    for (int version : {769, 772}) {
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto type = codec.type_id("bees").value();
        require(type == (version == 769 ? 64 : 68), "release bee id");
        auto actor = Tag::compound();
        actor.set("id", Tag::string("minecraft:bee"));
        auto entry = Tag::compound();
        entry.set("entity_data", actor);
        entry.set("ticks_in_hive", Tag::int_(5));
        entry.set("min_ticks_in_hive", Tag::int_(10));
        auto bees = Tag::list(TagType::compound);
        bees.push(entry);
        Writer fixture;
        fixture.varint(1);
        nbt::write_network(fixture, actor);
        fixture.varint(5).varint(10);
        require(codec.from_save(type, bees, {}).value() == fixture.bytes() &&
                codec.to_save(type, fixture.bytes(), {}).value() == bees, "bee nest fixture payload");
        auto second = Tag::compound();
        second.set("ticks_in_hive", Tag::int_(-3));
        second.set("min_ticks_in_hive", Tag::int_(INT32_MIN));
        bees.push(second);
        actor.set("id", Tag::int_(3));
        entry.set("entity_data", actor);
        bees.push(entry);
        const auto raw = codec.from_save(type, bees, {}).value();
        require(codec.to_save(type, raw, {}).value() == bees, "omitted compound, negative values and an untyped id");
        for (std::size_t n = 0; n < raw.size(); ++n)
            require(!codec.to_save(type, std::span(raw).first(n), {}), "truncated bees");
        auto extra = raw;
        extra.push_back(std::byte{1});
        require(!codec.to_save(type, extra, {}), "trailing byte");
        Writer malformed;
        malformed.varint(1);
        nbt::write_network(malformed, Tag::int_(1));
        malformed.varint(0).varint(0);
        require(!codec.canonical_value(type, malformed.bytes(), {}) && !codec.to_save(type, malformed.bytes(), {}),
                "bee data on the wire must be a compound");
        const auto invalid = [&](Tag value) {
            auto list = Tag::list(TagType::compound);
            list.push(std::move(value));
            require(!codec.from_save(type, list, {}), "unsupported bee field is never silently discarded");
        };
        invalid(Tag::compound());
        second.set("entity_data", Tag::string("{}"));
        invalid(second);
        entry.set("extra", Tag::int_(1));
        invalid(entry);
        entry = Tag::compound();
        entry.set("ticks_in_hive", Tag::short_(5));
        entry.set("min_ticks_in_hive", Tag::int_(10));
        invalid(entry);
        require(!codec.from_save(type, Tag::list(TagType::string), {}), "wrong empty element type");
    }
}

} // namespace
} // namespace circuit::test
