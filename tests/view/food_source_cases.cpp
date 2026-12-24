// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/item_argument.hpp"
#include "../../src/server/server_data.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/content.hpp>
#include <limits>

namespace circuit::test {
namespace {
using namespace protocol;
namespace items = gameplay::items;
namespace food = gameplay::food;
namespace effects = gameplay::effects;
using Levels = gameplay::GameData::ItemEffects;

CIRCUIT_TEST("component effects on a different food respect inherited defaults and refuse ambiguous order") {
    for (auto release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(release, contracts::portal_rules);
        const auto version = bundle.protocol;
        const bool modern = version == 772;
        const auto jar = official_jar(modern ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        if (!jar) continue;
        const auto data = server::load_server_data(bundle, {jar, {}}).value();
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto& tables = *ContentTables::for_protocol(version);
        const auto& lookup = data.game->consumption_of;
        const auto parse = [&](const std::string& source) {
            const auto value = server::item_argument(source, tables, codec, data.components);
            require(value && value->consumed == source.size(), source);
            return value->stack;
        };
        const auto resolve = [&](const std::string& source) {
            const auto stack = parse(source);
            auto meal = lookup(stack);
            require(food::modified(stack) && meal && meal->modified && meal->component_effects &&
                    meal->component_effects->probability == 1.f, source);
            return *meal;
        };
        const std::string dose = "potion_contents={potion:swiftness,custom_effects:[{id:strength,duration:101}]}";
        const std::string stew = "suspicious_stew_effects=[{id:haste,duration:105}]";
        const std::string omen = "ominous_bottle_amplifier=2";
        const auto mixed = resolve("stone[consumable={consume_seconds:0.1f}," + dose + "]");
        const Levels swift{{0, {0, 3600}}, {4, {0, 101}}};
        require(mixed.component_effects->effects == swift && mixed.ticks == 2 && mixed.actions.empty() &&
                !mixed.instant_potion, "preset before custom levels");
        const auto milk = resolve("milk_bucket[" + dose + "]");
        require(milk.special == food::Special::clear_effects && milk.component_effects->effects == swift,
                "milk clears after potion contents");
        require(resolve("golden_apple[" + stew + "]").component_effects->effects == Levels{{2, {0, 105}}},
                "stew on another food");
        const auto bottle = resolve("ominous_bottle[" + stew + "]");
        require(bottle.component_effects->effects == Levels{{2, {0, 105}}, {30, {0, 120000, false, false, true}}} &&
                parse("ominous_bottle[" + stew + "]") == parse("ominous_bottle[ominous_bottle_amplifier=0," + stew + "]"),
                "an inherited omen always follows the additional component");
        require(resolve("stone[consumable={}," + omen + "]").component_effects->effects ==
                Levels{{30, {2, 120000, false, false, true}}}, "standalone omen");
        for (auto source : {"ominous_bottle[!ominous_bottle_amplifier]", "potion[!potion_contents]",
                            "suspicious_stew[!suspicious_stew_effects]"})
            require(resolve(source).component_effects->effects.empty(), "removed default is not restored");
        for (const auto& source : {"potion[" + dose + "]", "suspicious_stew[" + stew + "]", "ominous_bottle[" + omen + "]"}) {
            const auto stack = parse(source);
            require(!food::modified(stack) && lookup(stack) && !lookup(stack)->modified &&
                    !data.game->item_effects_of(stack).empty(), "keep the tag 57 path");
        }
        const auto forward = parse("potion[" + dose + "," + stew + "]");
        const auto reverse = parse("potion[" + stew + "," + dose + "]");
        require(forward == reverse && food::modified(forward) && !lookup(forward) && !lookup(reverse) &&
                !lookup(parse("ominous_bottle[" + omen + "," + dose + "]")),
                "the normalized patch has lost the order of two nonempty sources");
        require(resolve("golden_apple[" + dose + ",suspicious_stew_effects=[]]").component_effects->effects == swift,
                "an empty list creates no order dependency");
        const auto heal = resolve("stone[consumable={},potion_contents=healing]");
        const auto timed = resolve("stone[consumable={},suspicious_stew_effects=[{id:instant_health,duration:101}]]");
        require(heal.instant_potion && !timed.instant_potion && heal.component_effects->effects == Levels{{5, {0, 1}}} &&
                timed.component_effects->effects == Levels{{5, {0, 101}}}, "healing from a stew remains timed");
        const auto bad = [&](std::string_view name, Bytes bytes) {
            const auto type = codec.type_id(name).value();
            const auto patch = contracts::ComponentPatch::make(version, {{type, std::move(bytes)}}, {}, {});
            require(!lookup({items::apple, 1, 0, patch}), "do not use the apple after rejecting an effect");
        };
        bad("potion_contents", Bytes(5));
        bad("suspicious_stew_effects", Writer{}.varint(1).varint(2).take());
        bad("ominous_bottle_amplifier", Bytes{std::byte{5}});
        if (modern) {
            const auto scaled = [&](std::string_view factor) {
                return resolve("potion[" + dose + ",potion_duration_scale=" + std::string(factor) + "]").component_effects->effects;
            };
            require(scaled("0.5f") == Levels{{0, {0, 1800}}, {4, {0, 50}}} &&
                    scaled("0") == Levels{{0, {0, 1}}, {4, {0, 1}}} &&
                    scaled("0.001f") == Levels{{0, {0, 3}}, {4, {0, 1}}}, "truncate with a one-tick floor");
            const auto limit = std::numeric_limits<std::int32_t>::max();
            require(scaled("1e30f") == Levels{{0, {0, limit}}, {4, {0, limit}}}, "saturating conversion");
            require(resolve("suspicious_stew[" + stew + ",potion_duration_scale=0f]").component_effects->effects ==
                    Levels{{2, {0, 105}}}, "a potion scale does not shorten stew");
            bad("potion_duration_scale", Writer{}.f32(-1.f).take());
            bad("potion_duration_scale", Writer{}.f32(std::numeric_limits<float>::infinity()).take());
        } else require(!codec.type_id("potion_duration_scale"), "the scale is new in 772");
    }
}
} // namespace
} // namespace circuit::test
