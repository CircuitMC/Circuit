// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/protocol/components.hpp>

namespace circuit::test {
namespace {
using namespace protocol;
using nbt::Tag;
using nbt::TagType;

CIRCUIT_TEST("both save formats preserve observed item flags, identifiers and NBT maps") {
    for (int version : {769, 772}) {
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto round_trip = [&](std::string_view key, const Tag& tag) {
            const auto type = codec.type_id(key).value();
            const auto bytes = codec.from_save(type, tag, {});
            require(bytes.has_value(), bytes ? "" : bytes.error());
            const auto back = codec.to_save(type, *bytes, {});
            require(back && *back == nbt::canonical(tag) && codec.from_save(type, *back, {}) == bytes, key);
        };
        round_trip("glider", Tag::compound());
        round_trip("intangible_projectile", Tag::compound());
        round_trip("tooltip_style", Tag::string("x:style"));
        round_trip("note_block_sound", Tag::string("minecraft:block.note_block.harp"));
        auto recipes = Tag::list(TagType::end);
        round_trip("recipes", recipes);
        recipes.push(Tag::string("minecraft:stick"));
        recipes.push(Tag::string("x:recipe"));
        round_trip("recipes", recipes);
        auto lock = Tag::compound();
        lock.set("items", Tag::string("minecraft:tripwire_hook"));
        round_trip("lock", lock);
        auto loot = Tag::compound();
        loot.set("seed", Tag::long_(12));
        loot.set("loot_table", Tag::string("minecraft:chests/simple_dungeon"));
        round_trip("container_loot", loot);
        auto state = Tag::compound();
        state.set("minecraft:grass_block", Tag::string("snowy"));
        round_trip("debug_stick_state", state);
        auto actor = Tag::compound(), tags = Tag::list(TagType::string);
        tags.push(Tag::string("x"));
        actor.set("id", Tag::string("minecraft:pig"));
        actor.set("Age", Tag::int_(3));
        actor.set("Tags", std::move(tags));
        round_trip("entity_data", actor);
        auto fish = Tag::compound();
        fish.set("NoAI", Tag::byte(1));
        fish.set("Age", Tag::int_(9));
        round_trip("bucket_entity_data", fish);
        auto chest = Tag::compound();
        chest.set("id", Tag::string("minecraft:chest"));
        chest.set("x", Tag::int_(3));
        chest.set("y", Tag::int_(4));
        chest.set("z", Tag::int_(5));
        round_trip("block_entity_data", chest);
        auto map = Tag::compound(), marker = Tag::compound();
        marker.set("x", Tag::double_(12));
        marker.set("z", Tag::double_(-13));
        marker.set("rotation", Tag::float_(90));
        marker.set("type", Tag::string("minecraft:target_x"));
        map.set("x", std::move(marker));
        round_trip("map_decorations", map);
        for (auto key : {"hide_additional_tooltip", "hide_tooltip"}) {
            if (version == 769) round_trip(key, Tag::compound());
            else require(!codec.type_id(key), "legacy display flags are absent in 772");
        }
    }
}

CIRCUIT_TEST("legacy save components reject unknown shapes and unrepresentable values") {
    const auto& codec = *ComponentCodec::for_protocol(769);
    const auto bad = [&](std::string_view key, const Tag& tag) {
        require(!codec.from_save(codec.type_id(key).value(), tag, {}), key);
    };
    auto extra = Tag::compound();
    extra.set("unexpected", Tag::byte(1));
    for (auto key : {"glider", "hide_additional_tooltip", "hide_tooltip", "entity_data", "block_entity_data", "recipes"})
        bad(key, extra);
    auto ids = Tag::list(TagType::string);
    ids.push(Tag::string("Not an id"));
    bad("recipes", ids);
    bad("recipes", Tag::list(TagType::int_));
    bad("tooltip_style", Tag::string("Bad value"));
    bad("note_block_sound", Tag::int_(3));
    bad("map_decorations", Tag::list(TagType::compound));
    bad("container_loot", Tag::int_(4));
    require(!codec.to_save(codec.type_id("hide_tooltip").value(), Bytes{std::byte{1}}, {}), "no trailing flag data");
    auto invalid = Writer{}.string("Bad value").take();
    require(!codec.to_save(codec.type_id("tooltip_style").value(), invalid, {}), "invalid saved id");
}

} // namespace
} // namespace circuit::test
