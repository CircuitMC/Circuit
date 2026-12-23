// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/splash_effects.hpp"
#include "../../src/server/consumption.hpp"
#include <circuit/gameplay/items.hpp>
#include <limits>

namespace circuit::test {
namespace {
using namespace gameplay;
using namespace protocol;
using contracts::ComponentPatch;
using contracts::ItemStack;

ComponentPatch potion_patch(const ComponentCodec& codec, Bytes body) {
    return ComponentPatch::make(codec.protocol(), {{*codec.type_id("potion_contents"), std::move(body)}}, {}, {});
}

CIRCUIT_TEST("splash presets keep full effects and distinguish plain water from empty and non-effect bottles") {
    for (const int version : {769, 772}) {
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto project = [&](std::string_view name) {
            const auto patch = codec.with_potion({}, potions::id(name).value(), {}).value();
            const auto result = server::splash_effects(codec, {items::splash_potion, 1, 0, patch}).value();
            require(result.effects == server::consumed_effects(codec, {items::potion, 1, 0, patch}), "full durations");
            return result;
        };
        for (auto name : potions::names()) {
            const auto result = project(name);
            require(result.water == (name == "minecraft:water"), "only the water preset");
            require(result.instant == (name.ends_with("healing") || name.ends_with("harming")), "instant preset");
        }
        const auto empty = server::splash_effects(codec, {items::splash_potion, 1}).value();
        require(empty.effects.empty() && !empty.water && !empty.instant && empty.color == 0xff385dc6u, "plain bottle");
        require(project("minecraft:water").color == empty.color && project("minecraft:awkward").color == empty.color,
                "same uncolored burst");
        // Event data and effect ids from the two official impact recordings.
        const auto swift = project("minecraft:swiftness");
        require(swift.color == 0xff33ebffu && swift.effects == GameData::ItemEffects{{0, {0, 3600}}}, "speed");
        const auto turtle = project("minecraft:turtle_master");
        require(turtle.color == 0xff8d82e6u && turtle.effects == GameData::ItemEffects{{1, {3, 400}}, {10, {2, 400}}},
                "weighted color and ordered simultaneous effects");
        require(project("minecraft:healing").color == 0xfff82423u && project("minecraft:harming").color == 0xffa9656au,
                "instant colors");
        require(project("minecraft:wind_charged").color == 0xffbdc9ffu && project("minecraft:weaving").color == 0xff78695au &&
                project("minecraft:oozing").color == 0xff99ffa3u && project("minecraft:infested").color == 0xff8c9b8cu,
                "non-default particle colors");
    }
}

CIRCUIT_TEST("splash custom effects preserve flags and explicit colors while the preset selects the break event") {
    for (const int version : {769, 772}) {
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto apply = [&](std::optional<int> preset, int effect, bool visible, std::optional<int> color) {
            Writer data;
            data.boolean(preset.has_value());
            if (preset) data.varint(*preset);
            data.boolean(color.has_value());
            if (color) data.i32(*color);
            data.varint(1).varint(effect).varint(1).varint(100).boolean(false).boolean(visible)
                .boolean(visible).boolean(false).boolean(true).string("test");
            const auto patch = potion_patch(codec, data.take());
            const auto result = server::splash_effects(codec, {items::splash_potion, 1, 0, patch}).value();
            require(codec.potion_contents_of(patch)->custom_name == "test", "name survives projection");
            return result;
        };
        const auto mixed = apply(24, 0, false, 0x112233);
        require(mixed.instant && !mixed.water && mixed.color == 0x112233 &&
                mixed.effects == GameData::ItemEffects{{5, {0, 1}}, {0, {1, 100, false, false, false}}}, "preset then custom");
        const auto custom = apply({}, 5, true, {});
        require(!custom.instant && !custom.water && custom.color == 0xfff82423u &&
                custom.effects == GameData::ItemEffects{{5, {1, 1}}}, "custom-only instant healing");
        require(apply({}, 0, false, {}).color == 0xff385dc6u && apply({}, 0, true, 0).color == 0 &&
                !apply(0, 0, true, {}).water, "hidden particles, explicit black and non-water payload");
    }
}

CIRCUIT_TEST("splash effect projection rejects foreign stacks, invalid holders, malformed values and unsupported layers") {
    for (int version : {769, 772}) {
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto other = ComponentCodec::for_protocol(version == 769 ? 772 : 769);
        const auto bad = [&](const ItemStack& stack) { return !server::splash_effects(codec, stack); };
        require(bad({}) && bad({items::splash_potion, 2}) && bad({items::splash_potion, 1, 1}) &&
                bad({items::potion, 1}) && bad({items::lingering_potion, 1}) &&
                bad({items::splash_potion, 1, 0, other->with_potion({}, 13, {}).value()}), "shape and protocol");
        const auto invalid = [&](Bytes body) { return bad({items::splash_potion, 1, 0, potion_patch(codec, std::move(body))}); };
        require(invalid(Writer{}.boolean(true).varint(46).u8(0).u8(0).u8(0).take()) &&
                invalid(Writer{}.u8(0).u8(0).u8(0).u8(1).u8(1).take()), "unknown preset and truncated name");
        Writer hidden;
        hidden.u8(0).u8(0).u8(1).u8(0).u8(0).u8(80).u8(0).u8(1).u8(1).u8(1).u8(0).u8(45).u8(0).u8(1).u8(1).u8(0).u8(0);
        require(invalid(hidden.take()), "hidden layer");
        const auto marker = *codec.type_id("custom_data");
        const auto marked = [&](Bytes bytes) {
            return ItemStack{items::splash_potion, 1, 0, ComponentPatch::make(version, {{marker, std::move(bytes)}}, {}, {})};
        };
        require(!bad(marked(Writer{}.u8(10).u8(0).take())) && bad(marked(Writer{}.u8(10).take())), "custom data structure");
    }
}

CIRCUIT_TEST("splash duration scaling changes preset and custom times without changing the event tint") {
    const auto& codec = *ComponentCodec::for_protocol(772);
    const auto type = codec.type_id("potion_contents").value();
    const auto scale = codec.type_id("potion_duration_scale").value();
    require(type == 42 && scale == 43 && !ComponentCodec::for_protocol(769)->type_id("potion_duration_scale"),
            "versioned component ids");
    const auto apply = [&](float multiplier) {
        Writer contents;
        contents.u8(1).u8(13).u8(0).u8(1).u8(4).u8(0).u8(123).u8(0).u8(1).u8(1).u8(0).u8(1).string("test");
        const auto patch = ComponentPatch::make(772, {{type, contents.take()}, {scale, Writer{}.f32(multiplier).take()}}, {}, {});
        return server::splash_effects(codec, {items::splash_potion, 1, 0, patch});
    };
    // Captured direct hit durations from the 772 effect packets. A zero
    // scale still produces the same world event as the other two.
    const auto half = apply(.5f).value(), twice = apply(2.f).value(), zero = apply(0.f).value();
    require(half.effects == GameData::ItemEffects{{0, {0, 1800}}, {4, {0, 62}}} &&
            twice.effects == GameData::ItemEffects{{0, {0, 7200}}, {4, {0, 246}}} && zero.effects.empty(),
            "half tick rounds up before projection");
    require(half.color == 0xff99d97fu && half.color == twice.color && twice.color == zero.color, "same visible tint");
    require(!apply(-1.f) && !apply(std::numeric_limits<float>::infinity()) &&
            !apply(std::numeric_limits<float>::quiet_NaN()) && !apply(std::numeric_limits<float>::max()), "unsafe scales");
}
CIRCUIT_TEST("lingering custom durations retain the older dose and floor the newer scaled value") {
    for (const int version : {769, 772}) {
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto type = *codec.type_id("potion_contents");
        const auto apply = [&](int duration, std::optional<float> multiplier, bool flask = true) {
            Writer contents;
            contents.boolean(false).boolean(true).i32(1122867).varint(1).varint(0).varint(1).varint(duration)
                    .boolean(false).boolean(true).boolean(true).boolean(false).boolean(false);
            std::vector<ComponentPatch::Added> parts{{type, contents.take()}};
            if (multiplier)
                parts.push_back({*codec.type_id("potion_duration_scale"), Writer{}.f32(*multiplier).take()});
            const auto patch = ComponentPatch::make(version, std::move(parts), {}, {});
            const ItemStack item{flask ? items::lingering_potion : items::splash_potion, 1, 0, patch};
            return server::thrown_effects(codec, item, true);
        };
        for (int ticks : {-1, 0, 1, 3, 31, 259}) {
            const auto dose = apply(ticks, {}).value();
            const int expected = version == 769 || ticks <= 0 ? ticks : std::max(1, ticks / 4);
            require(dose.color == 1122867 && dose.effects.size() == 1 && dose.effects.front().second.duration == expected,
                    "custom dose duration before the first contact");
            require(server::thrown_effects(codec, dose.cloud_item, true)->effects == dose.effects,
                    "resolving a saved dose scales it exactly once");
        }
        const auto carried = apply(259, {}, false);
        if (version == 769) require(!carried, "legacy carried splash cannot create a cloud");
        else {
            require(carried && carried->effects.front().second.duration == 259 &&
                    server::thrown_effects(codec, carried->cloud_item, true)->effects == carried->effects,
                    "a modern lingering entity can carry a full-strength splash potion");
            require(apply(259, .5f)->effects.front().second.duration == 129 &&
                    apply(259, 0.f)->effects.front().second.duration == 1 &&
                    !apply(259, -1.f) && !apply(259, std::numeric_limits<float>::infinity()),
                    "duration override and invalid range");
        }
    }
}
} // namespace
} // namespace circuit::test
