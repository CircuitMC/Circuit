// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <limits>
#include <circuit/contracts/equippable.hpp>
#include <circuit/protocol/components.hpp>
#include <circuit/protocol/content.hpp>

namespace circuit::test {
namespace {
using namespace protocol;
using nbt::Tag;
using nbt::TagType;

CIRCUIT_TEST("equippable uses component slot order and preserves explicit entity ids and inline sound holders") {
    for (int version : {769, 772}) {
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto& tables = *ContentTables::for_protocol(version);
        const auto type = codec.type_id("equippable").value();
        require(type == 28, "component registry id");
        const bool modern = version == 772;
        // Equipment stack set_slot observations for a stone with a slot
        // override, a player allow list and an inline sound on both releases.
        std::int32_t slot{};
        for (auto name : {"mainhand", "feet", "legs", "chest", "head", "offhand", "body", "saddle"}) {
            auto data = Tag::compound();
            data.set("slot", Tag::string(name));
            if (slot == 7 && !modern) {
                require(!codec.from_save(type, data, {}), "no saddle in 769");
                continue;
            }
            Writer canonical;
            canonical.varint(slot++).varint(71).u8(0).u8(0).u8(0).u8(1).u8(1).u8(1);
            if (modern) canonical.u8(0).u8(0).varint(1298);
            require(codec.from_save(type, data, {}) == canonical.bytes() &&
                    codec.to_save(type, canonical.bytes(), {}) == data, "default component encoding");
        }
        auto data = Tag::compound();
        data.set("slot", Tag::string("head"));
        auto custom = Tag::compound();
        custom.set("sound_id", Tag::string("example:equip"));
        data.set("equip_sound", custom);
        data.set("allowed_entities", Tag::string("minecraft:player"));
        const auto player = modern ? 149 : 147;
        require(tables.entity_type("player") == player, "player registry id");
        Writer body;
        body.u8(4).u8(0).string("example:equip").u8(0).u8(0).u8(0).u8(1).u8(2).varint(player).u8(1).u8(1).u8(1);
        if (modern) body.u8(0).u8(0).varint(1298);
        require(codec.from_save(type, data, {}) == body.bytes() && codec.to_save(type, body.bytes(), {}) == data,
                "named form round trip");
        for (bool sized : {false, true}) {
            Writer patch;
            patch.varint(1).varint(0).varint(type);
            if (sized) patch.prefixed_bytes(body.bytes());
            else patch.raw(body.bytes());
            Reader reader(patch.bytes());
            auto result = codec.read(reader, {}, sized);
            require(result && !reader.remaining() && !result->damage && result->rest.added().size() == 1 &&
                    result->rest.added().front().value == body.bytes() && codec.check(result->rest, {}) == result->rest,
                    "both patch framings preserve all value bytes");
            const auto decoded = contracts::equippable(result->rest).value();
            require(decoded.allowed_entities.allows_player(version) == true && decoded.allowed_entities.allows(1) == false &&
                    decoded.equip_sound.name == "example:equip" && !decoded.equip_sound.range, "typed fields");
        }
        for (std::size_t length = 0; length < body.bytes().size(); ++length)
            require(!codec.canonical_value(type, std::span(body.bytes()).first(length), {}), "truncation");
        auto invalid = body.bytes();
        invalid[3] = std::byte{'X'};
        require(!codec.canonical_value(type, invalid, {}) && !codec.to_save(type, invalid, {}), "invalid sound resource");
    }
}

CIRCUIT_TEST("equippable projects item resources and sound registry entries without silently dropping unknown fields") {
    for (int version : {769, 772}) {
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto type = codec.type_id("equippable").value();
        const bool modern = version == 772;
        auto record = Tag::compound();
        record.set("slot", Tag::string("feet"));
        record.set("equip_sound", Tag::string("minecraft:block.bell.use"));
        record.set("asset_id", Tag::string("a:b"));
        record.set("camera_overlay", Tag::string("a:c"));
        auto list = Tag::list(TagType::string);
        list.push(Tag::string("minecraft:player"));
        list.push(Tag::string("minecraft:pig"));
        record.set("allowed_entities", list);
        record.set("dispensable", Tag::boolean(false));
        record.set("swappable", Tag::boolean(false));
        record.set("damage_on_hurt", Tag::boolean(false));
        if (modern) {
            record.set("equip_on_interact", Tag::boolean(true));
            record.set("can_be_sheared", Tag::boolean(true));
            auto shear = Tag::compound();
            shear.set("sound_id", Tag::string("example:snip"));
            shear.set("range", Tag::float_(4));
            record.set("shearing_sound", std::move(shear));
        }
        const auto raw = codec.from_save(type, record, {}).value();
        require(codec.to_save(type, raw, {}) == record, "all fields");
        const auto decoded = contracts::equippable_value(version, raw).value();
        require(decoded.equip_sound.id == 155 && decoded.asset_id == "a:b" && !decoded.swappable &&
                decoded.allowed_entities.allows(modern ? 95 : 94) == true &&
                (!modern || (decoded.can_be_sheared && decoded.shearing_sound.range == 4)), "registered id and fields");
        for (auto name : {"#minecraft:skeletons", "minecraft:player"}) {
            auto tagged = record;
            tagged.set("allowed_entities", Tag::string(name));
            const auto body = codec.from_save(type, tagged, {}).value();
            require(codec.to_save(type, body, {}) == tagged, "entity tag or single name");
        }
        auto removed = contracts::ComponentPatch::make(version, {}, {type}, {});
        require(codec.check(removed, {}) == removed && contracts::removes_equippable(removed), "removal");
        for (auto name : {"slot", "swappable", "dispensable", "damage_on_hurt", "equip_sound", "allowed_entities",
                          "unused_field", "shearing_sound", "equip_on_interact", "can_be_sheared"}) {
            auto bad = record;
            bad.set(name, Tag::string("missing:invalid"));
            require(!codec.from_save(type, bad, {}), "unknown field, entry or malformed value");
        }
        auto sound = Tag::compound();
        sound.set("sound_id", Tag::string("x:y"));
        sound.set("range", Tag::float_(-1));
        record.set("equip_sound", sound);
        const auto negative = codec.from_save(type, record, {}).value();
        require(codec.to_save(type, negative, {}) == record &&
                contracts::equippable_value(version, negative).value().equip_sound.range == -1.f,
                "a signed fixed sound range survives the wire and save round trip");
        sound.set("range", Tag::float_(std::numeric_limits<float>::infinity()));
        record.set("equip_sound", sound);
        require(!codec.from_save(type, record, {}), "non-finite fixed range");
    }
}
} // namespace
} // namespace circuit::test
