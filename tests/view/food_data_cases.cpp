// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/server_data.hpp"
#include <circuit/contracts/instrument.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/content.hpp>
#include <limits>

namespace circuit::test {
namespace {
using namespace protocol;
namespace items = gameplay::items;
namespace food = gameplay::food;
using Patch = contracts::ComponentPatch;

CIRCUIT_TEST("consumption resolves the complete held stack and owns its sound and remainder") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        const auto version = bundle.protocol;
        const auto jar = official_jar(version == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto loaded = server::load_server_data(bundle, {jar, {}});
        require(loaded && loaded->game && loaded->game->consumption_of, "registered consumption callback");
        const auto& lookup = loaded->game->consumption_of;
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto food_id = codec.type_id("food").value();
        const auto consume = codec.type_id("consumable").value();
        const auto rest = codec.type_id("use_remainder").value();
        const auto apple = lookup({items::apple, 1});
        require(apple && !apple->modified && apple->food && !apple->always && apple->ticks == 32 &&
                apple->nutrition == 4 && apple->saturation == 2.4f && apple->remainder.empty(), "inherited food");
        const auto disabled = Patch::make(version, {}, {consume}, {});
        require(food::modified(disabled) && !lookup({items::apple, 1, 0, disabled}), "removed consumable");
        const auto milk = lookup({items::milk_bucket, 1, 0, Patch::make(version, {}, {rest}, {})});
        require(milk && milk->modified && !milk->food && milk->animation == 2 && !milk->particles &&
                milk->special == food::Special::clear_effects && milk->remainder.empty(), "keep milk's effect only");
        const auto meal = Writer{}.varint(0).f32(6.f).boolean(true).take();
        const auto without_use = Patch::make(version, {{food_id, meal}}, {}, {});
        require(!lookup({items::stone, 1, 0, without_use}), "food alone does not start a use");
        const auto custom = Writer{}.f32(1.99f).varint(2).varint(0).string("x:drink").boolean(false).boolean(false).varint(0).take();
        const auto bowl = ContentTables::for_protocol(version)->item_id("minecraft:bowl").value();
        const auto left = Writer{}.varint(2).varint(bowl).varint(0).varint(0).take();
        const auto changed = lookup({items::stone, 1, 0,
            Patch::make(version, {{food_id, meal}, {consume, custom}, {rest, left}}, {}, {})});
        require(changed && changed->modified && changed->food && !changed->nutrition && changed->always &&
                changed->saturation == 6 && changed->ticks == 39 && changed->animation == 2 && !changed->particles &&
                changed->remainder == contracts::ItemStack{items::bowl, 2}, "zero nutrition, partial seconds and two bowls");
        auto bytes = std::span<const std::byte>(changed->sound);
        require(contracts::item_sound(version, bytes).value().name == "x:drink" && bytes.empty(), "owned inline holder");
        const auto plain = Patch::make(version, {{consume, custom}}, {}, {});
        const auto fruit = lookup({items::chorus_fruit, 1, 0, plain});
        const auto meat = lookup({items::rotten_flesh, 1, 0, plain});
        require(fruit && fruit->special == food::Special::none && meat && meat->effects.empty(),
                "a replacement component displaces inherited actions");
        const auto broken = [&](std::uint16_t type, Bytes raw) {
            require(!lookup({items::apple, 1, 0, Patch::make(version, {{type, std::move(raw)}}, {}, {})}),
                    "never consume an unrepresentable component as an ordinary apple");
        };
        broken(rest, Bytes{std::byte{}});
        broken(food_id, Writer{}.varint(1).f32(std::numeric_limits<float>::infinity()).boolean(false).take());
        broken(consume, Writer{}.f32(1).varint(1).varint(1).boolean(true).varint(1).varint(5).take());
        auto sequence = Writer{}.f32(1).varint(1).varint(1).boolean(true).varint(3)
            .varint(2).varint(0).varint(1).varint(0)
            .varint(1).varint(14).boolean(true).boolean(false).boolean(true).boolean(true)
            .varint(0).varint(90).boolean(false).boolean(true).boolean(true).boolean(false).f32(0.5f)
            .varint(1).varint(2).varint(18).take();
        const auto active = lookup({items::stone, 1, 0, Patch::make(version, {{consume, sequence}}, {}, {})});
        require(active && active->actions.size() == 3 && std::holds_alternative<food::ClearEffects>(active->actions[0]),
                "the action list starts by clearing existing levels");
        const auto& group = std::get<food::ApplyEffects>(active->actions[1]);
        require(group.probability == 0.5f && group.effects.size() == 1 && group.effects.front().first == 0 &&
                group.effects.front().second == gameplay::effects::Level{1, 14, true, false, true} &&
                std::get<food::RemoveEffects>(active->actions[2]).effects == std::vector<std::uint8_t>{18},
                "a consumed effect uses only the visible level, keeping its flags and group probability");
        auto ordered = Writer{}.f32(1).varint(1).varint(1).boolean(true).varint(3)
            .varint(4).varint(1).varint(3).f32(3.f)
            .varint(4).varint(0).string("x:voice").boolean(true).f32(-4.f).take();
        const auto steps = lookup({items::stone, 1, 0, Patch::make(version, {{consume, ordered}}, {}, {})});
        require(steps && steps->actions.size() == 3 &&
                std::get<food::PlaySound>(steps->actions[0]).sound == Bytes{std::byte{1}} &&
                std::get<food::Teleport>(steps->actions[1]).diameter == 3 &&
                std::get<food::PlaySound>(steps->actions[2]).sound ==
                    Writer{}.varint(0).string("x:voice").boolean(true).f32(-4.f).take(),
                "sound holders keep their order relative to one teleport");
        broken(consume, Writer{}.f32(1).varint(1).varint(1).boolean(true).varint(2)
            .varint(3).f32(3.f).varint(3).f32(4.f).take());
        broken(consume, Writer{}.f32(1).varint(1).varint(1).boolean(true).varint(1)
            .varint(4).varint(0).string("x:wide").boolean(true).f32(std::numeric_limits<float>::infinity()).take());
        auto extra = custom;
        extra.push_back(std::byte{0});
        broken(consume, extra);
        require(!lookup({items::apple, 1, 0, Patch::make(version == 769 ? 772 : 769, {}, {consume}, {})}),
                "reject a foreign registry");
    }
}
} // namespace
} // namespace circuit::test
