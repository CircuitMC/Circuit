// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/arrow_effects.hpp"
#include "../support/check.hpp"
#include <circuit/gameplay/item_ids.hpp>
#include <circuit/gameplay/potions.hpp>
#include <bit>

namespace circuit::test {
namespace {

using gameplay::GameData;
using gameplay::items::arrow;
using gameplay::items::spectral_arrow;
using gameplay::items::tipped_arrow;

contracts::ComponentPatch arrow_component(const protocol::ComponentCodec& codec, std::string_view name,
                                          std::initializer_list<std::uint8_t> value) {
    protocol::Bytes body;
    for (auto x : value) body.push_back(std::byte{x});
    return contracts::ComponentPatch::make(codec.protocol(), {{codec.type_id(name).value(), std::move(body)}}, {}, {});
}

CIRCUIT_TEST("arrow effects distinguish plain, spectral and empty tipped stacks") {
    for (auto version : {769, 772}) {
        const auto& codec = *protocol::ComponentCodec::for_protocol(version);
        for (auto item : {arrow, tipped_arrow}) {
            const auto plain = server::arrow_effects(codec, {item, 1});
            require(plain && !plain->color && plain->effects.empty(), "plain or tipped without contents");
        }
        const auto spectral = server::arrow_effects(codec, {spectral_arrow, 2});
        require(spectral && spectral->effects == GameData::ItemEffects{{23, {0, 200}}} && !spectral->color, "spectral glow");
        const auto tag = arrow_component(codec, "custom_data", {10, 3, 0, 5, 't', 'r', 'i', 'a', 'l', 0, 0, 0, 5, 0});
        const contracts::ItemStack marked{arrow, 1, 0, tag};
        const auto data = server::arrow_effects(codec, marked);
        require(data && !data->color && data->effects.empty() && marked.components == tag, "ordinary marked arrow");
    }
}

CIRCUIT_TEST("arrow potion presets use shortened durations and the observed entity colors") {
    for (auto version : {769, 772}) {
        const auto& codec = *protocol::ComponentCodec::for_protocol(version);
        const auto preset = [&](std::string_view name) {
            const auto contents = codec.with_potion({}, gameplay::potions::id(name).value(), {}).value();
            return server::arrow_effects(codec, {tipped_arrow, 1, 0, contents}).value();
        };
        for (const auto name : gameplay::potions::names()) require(preset(name).color.has_value(), name);
        const auto speed = preset("minecraft:swiftness");
        require(speed.effects == GameData::ItemEffects{{0, {0, 450}}} &&
                    speed.color == std::bit_cast<std::int32_t>(0xff33ebffu), "preset swiftness");
        require(preset("minecraft:healing").effects == GameData::ItemEffects{{5, {0, 1}}}, "instant health");
        const auto shell = preset("minecraft:turtle_master");
        require(shell.effects == GameData::ItemEffects{{1, {3, 50}}, {10, {2, 50}}} &&
                    shell.color == std::bit_cast<std::int32_t>(0xff8d82e6u), "weighted visible colors");
        require(preset("minecraft:water").color == std::bit_cast<std::int32_t>(0xff385dc6u) &&
                    preset("minecraft:wind_charged").color == std::bit_cast<std::int32_t>(0xffbdc9ffu) &&
                    preset("minecraft:weaving").color == std::bit_cast<std::int32_t>(0xff78695au) &&
                    preset("minecraft:oozing").color == std::bit_cast<std::int32_t>(0xff99ffa3u) &&
                    preset("minecraft:infested").color == std::bit_cast<std::int32_t>(0xff8c9b8cu), "non-particle tints");
    }
}

CIRCUIT_TEST("arrow custom effects retain order and flags with version-specific durations") {
    for (auto version : {769, 772}) {
        const auto& codec = *protocol::ComponentCodec::for_protocol(version);
        const auto tipped = [&](std::initializer_list<std::uint8_t> values) {
            const auto patch = arrow_component(codec, "potion_contents", values);
            return server::arrow_effects(codec, {tipped_arrow, 1, 0, patch}).value();
        };
        // Exact component bodies from set_slot after release on both versions.
        const auto custom = tipped({0, 0, 1, 0, 2, 96, 0, 1, 1, 0, 0});
        require(custom.effects == GameData::ItemEffects{{0, {2, version == 769 ? 96 : 12}}}, "effect on target");
        const auto spell = tipped({1, 28, 0, 1, 0, 1, 80, 0, 1, 1, 0, 0});
        require(spell.effects == GameData::ItemEffects{{18, {0, 112}}, {0, {1, version == 769 ? 80 : 10}}} &&
                    spell.color == std::bit_cast<std::int32_t>(0xff4fd3cbu), "preset first, then additional effects");
        const auto hidden = tipped({0, 0, 1, 0, 0, 80, 0, 0, 0, 0, 0});
        require(hidden.effects == GameData::ItemEffects{{0, {0, version == 769 ? 80 : 10, false, false, false}}} &&
                    hidden.color == std::bit_cast<std::int32_t>(0xff385dc6u), "invisible effects do not tint");
        require(tipped({1, 28, 1, 0, 0x12, 0x34, 0x56, 0, 0}).color == 0x123456 &&
                    tipped({1, 28, 1, 0, 0, 0, 0, 0, 0}).color == 0, "explicit color is authoritative");
    }
}

CIRCUIT_TEST("arrow pickup restrictions are independent of effects, decoration and ammunition cost") {
    for (auto version : {769, 772}) {
        const auto& codec = *protocol::ComponentCodec::for_protocol(version);
        const auto type = codec.type_id("intangible_projectile").value();
        const auto marker = arrow_component(codec, "intangible_projectile", {10, 0});
        require(codec.check(marker, {}).has_value(), "empty compound is a complete marker");
        for (auto item : {arrow, tipped_arrow, spectral_arrow}) {
            const auto normal = server::arrow_effects(codec, {item, 2});
            const auto ghost = server::arrow_effects(codec, {item, 2, 0, marker});
            require(normal && !normal->intangible && ghost && ghost->intangible && ghost->effects == normal->effects &&
                        ghost->color == normal->color, "pickup permission only");
        }
        const auto speed = codec.with_potion(marker, gameplay::potions::id("minecraft:swiftness").value(), {}).value();
        const auto tipped = server::arrow_effects(codec, {tipped_arrow, 1, 0, speed});
        require(tipped && tipped->intangible && tipped->effects == GameData::ItemEffects{{0, {0, 450}}} &&
                    tipped->color == std::bit_cast<std::int32_t>(0xff33ebffu), "tipped projectile keeps its effects");
        const auto removed = contracts::ComponentPatch::make(version, {}, {type}, {});
        const auto wrong = [&](std::initializer_list<std::uint8_t> bytes) {
            const auto bad = arrow_component(codec, "intangible_projectile", bytes);
            return !server::arrow_effects(codec, {arrow, 1, 0, bad});
        };
        require(wrong({}) && wrong({10}) && wrong({10, 0, 0}) && wrong({10, 1, 0, 1, 'x', 1, 0}) &&
                    !server::arrow_effects(codec, {arrow, 1, 0, removed}), "bad or unsupported pickup flag");
    }
}

CIRCUIT_TEST("stray and bogged ammunition is an ordinary arrow with one saved custom effect") {
    for (auto version : {769, 772}) {
        const auto& codec = *protocol::ComponentCodec::for_protocol(version);
        GameData data;
        require(server::load_skeleton_arrows(codec, data), "registered ammunition");
        const auto check = [&](const contracts::ItemStack& ammo, std::string_view name, int ticks) {
            const auto id = gameplay::effects::id(name).value();
            const auto potion = codec.potion_contents_of(ammo.components);
            require(ammo.item == arrow && ammo.count == 1 && !ammo.damage && potion && !potion->potion &&
                    potion->effects == std::vector<protocol::ComponentCodec::ItemEffect>{{id, 0, ticks}},
                    "the saved arrow carries the full duration");
            const auto resolved = server::arrow_effects(codec, ammo);
            require(resolved && resolved->color && !resolved->intangible &&
                    resolved->effects == GameData::ItemEffects{{id, {0, ticks}}}, "ordinary arrow custom effect");
            auto tip = ammo;
            tip.item = tipped_arrow;
            const auto tipped = server::arrow_effects(codec, tip);
            require(tipped && tipped->color == resolved->color &&
                    tipped->effects == GameData::ItemEffects{{id, {0, version == 769 ? ticks : ticks / 8}}},
                    "the tipped version has its own duration scale");
            const auto& other = *protocol::ComponentCodec::for_protocol(version == 769 ? 772 : 769);
            require(!server::arrow_effects(other, ammo), "foreign ammunition");
        };
        check(data.stray_arrow, "slowness", 600);
        check(data.bogged_arrow, "poison", 100);
        const auto loot = [&](const contracts::ItemStack& stack, std::string_view name) {
            const auto preset = gameplay::potions::id(name).value();
            require(stack == contracts::ItemStack{tipped_arrow, 1, 0, codec.with_potion({}, preset, {}).value()},
                    "the dropped tipped arrow has only the named potion");
        };
        loot(data.stray_drop, "minecraft:slowness");
        loot(data.bogged_drop, "minecraft:poison");
        const auto speed = arrow_component(codec, "potion_contents", {0, 0, 1, 0, 0, 96, 0, 1, 1, 0, 0});
        const auto custom = server::arrow_effects(codec, {arrow, 1, 0, speed});
        require(custom && custom->effects == GameData::ItemEffects{{0, {0, 96}}}, "ordinary arrow custom speed");
        const auto plain = server::arrow_effects(codec, {arrow, 1});
        require(plain && !plain->color && plain->effects.empty(), "plain arrow remains inert");
    }
}

CIRCUIT_TEST("arrow components reject malformed or unsupported data before effect projection") {
    for (auto version : {769, 772}) {
        const auto& codec = *protocol::ComponentCodec::for_protocol(version);
        const auto bad = [&](const contracts::ItemStack& stack) { return !server::arrow_effects(codec, stack); };
        const auto speed = arrow_component(codec, "potion_contents", {1, 13, 0, 0, 0});
        const auto remove = contracts::ComponentPatch::make(version, {}, {codec.type_id("potion_contents").value()}, {});
        const auto other = arrow_component(*protocol::ComponentCodec::for_protocol(version == 769 ? 772 : 769),
                                           "potion_contents", {1, 13, 0, 0, 0});
        require(bad({}) && bad({gameplay::items::bow, 1}) && bad({arrow, 65}) && bad({spectral_arrow, 1, 1}),
                "invalid arrow stack");
        const auto regular = server::arrow_effects(codec, {arrow, 1, 0, speed});
        require(regular && regular->effects == GameData::ItemEffects{{0, {0, version == 769 ? 450 : 3600}}} &&
                regular->color == std::bit_cast<std::int32_t>(0xff33ebffu), "ordinary swiftness arrow");
        require(bad({arrow, 1, 0, other}) && bad({arrow, 1, 0, remove}) &&
                    bad({arrow, 1, 0, arrow_component(codec, "potion_contents", {1, 13, 0, 0})}) &&
                    !bad({spectral_arrow, 1, 0, speed}) && bad({tipped_arrow, 1, 0, other}) &&
                    bad({tipped_arrow, 1, 0, remove}) && bad({arrow, 1, 0, arrow_component(codec, "custom_data", {10})}),
                "incompatible or incomplete components");
        require(bad({tipped_arrow, 1, 0, arrow_component(codec, "potion_contents", {1, 46, 0, 0, 0})}) &&
                    bad({tipped_arrow, 1, 0, arrow_component(codec, "potion_contents", {0, 0, 1, 33, 0, 80, 0, 1, 1, 0, 0})}),
                "unknown preset or unverified trial omen tint");
        if (version == 772)
            require(server::arrow_effects(codec, {tipped_arrow, 1, 0, arrow_component(codec, "potion_duration_scale", {0x3f, 0x80, 0, 0})}).value()
                        .effects.empty(), "a duration scale alone brings no effect");
    }
}

} // namespace
} // namespace circuit::test
