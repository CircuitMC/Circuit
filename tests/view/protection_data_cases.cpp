// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/item_argument.hpp"
#include "../../src/server/item_predicate.hpp"
#include "../../src/server/server_data.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/content.hpp>

namespace circuit::test {
namespace {
using namespace protocol;
namespace food = gameplay::food;
namespace items = gameplay::items;
using contracts::ItemStack;
using Patch = contracts::ComponentPatch;

CIRCUIT_TEST("totem defaults, removals and action ordering agree with the bound death protection filter") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        const auto version = bundle.protocol;
        const auto jar = official_jar(version == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = server::load_server_data(bundle, {jar, {}}).value();
        const auto& lookup = data.game->death_protection_of;
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto& tables = *ContentTables::for_protocol(version);
        const auto parse = [&](const std::string& text) {
            const auto result = server::item_argument(text, tables, codec, data.components);
            require(result && result->consumed == text.size(), text);
            return result->stack;
        };
        const auto matches = [&](const ItemStack& stack, const std::string& text) {
            std::size_t used = 0;
            const auto filter = server::parse_item_filter(text, tables, &data.components, used);
            require(filter && used == text.size(), text);
            const auto bound = filter->bind(nullptr, &data.components);
            require(bound.has_value(), "bind the complete item predicate");
            return bound->matches(stack);
        };
        const auto totem = parse("totem_of_undying");
        const auto defaults = lookup(totem);
        require(defaults && defaults->size() == 2 && std::holds_alternative<food::ClearEffects>(defaults->front()),
                "the default protection starts with a full clear");
        const auto& give = std::get<food::ApplyEffects>(defaults->back());
        require(give.probability == 1 && give.effects.size() == 3 &&
                give.effects[0].first == 9 && give.effects[0].second == gameplay::effects::Level{1, 900} &&
                give.effects[1].first == 21 && give.effects[1].second == gameplay::effects::Level{1, 100} &&
                give.effects[2].first == 11 && give.effects[2].second == gameplay::effects::Level{0, 800},
                "one ordered grant of regeneration, absorption and fire resistance");
        const std::string exact = "[death_protection={death_effects:[{type:clear_all_effects},"
            "{type:apply_effects,effects:[{id:regeneration,duration:900,amplifier:1},"
            "{id:absorption,duration:100,amplifier:1},{id:fire_resistance,duration:800}]}]}]";
        require(parse("totem_of_undying" + exact) == totem && matches(totem, "*" + exact),
                "an explicit default has no patch and still matches the full filter");
        const auto absent = parse("totem_of_undying[!death_protection]");
        require(!lookup(absent) && matches(absent, "*[!death_protection]") && !matches(absent, "*[death_protection]"),
                "an explicit removal suppresses the default");
        require(!lookup({}) && !lookup(parse("stone")) && parse("stone[!death_protection]") == parse("stone"),
                "a plain non-totem never grants protection");
        for (const auto& name : {std::string("stone"), std::string("totem_of_undying")}) {
            const auto empty = parse(name + "[death_protection={}]");
            require(lookup(empty).value().empty() && matches(empty, "*[death_protection={death_effects:[]}]") &&
                    matches(empty, "*[death_protection]") && !matches(empty, "*" + exact),
                    "a present empty action list protects without clearing any current effect");
            require(empty == parse(name + "[death_protection={effects:[{type:clear_all_effects}]}]"),
                    "the command ignores an unrelated effects field");
        }
        const auto stacked = lookup(parse("stone[death_protection={death_effects:["
            "{type:remove_effects,effects:speed},{type:apply_effects,effects:[{id:haste,duration:-1}],probability:0.5f},"
            "{type:clear_all_effects},{type:teleport_randomly,diameter:5f},"
            "{type:play_sound,sound:{sound_id:\"x:bell\",range:4f}},{type:teleport_randomly},"
            "{type:play_sound,sound:\"minecraft:block.note_block.harp\"}]}]")).value();
        require(stacked.size() == 7 && std::get<food::RemoveEffects>(stacked[0]).effects == std::vector<std::uint8_t>{0} &&
                std::get<food::ApplyEffects>(stacked[1]).probability == .5f &&
                std::get<food::ApplyEffects>(stacked[1]).effects.front().second.duration == -1 &&
                std::holds_alternative<food::ClearEffects>(stacked[2]) && std::get<food::Teleport>(stacked[3]).diameter == 5 &&
                std::get<food::Teleport>(stacked[5]).diameter == 16, "all actions retain their original positions");
        require(std::get<food::PlaySound>(stacked[4]).sound ==
                    Writer{}.varint(0).string("x:bell").boolean(true).f32(4.f).take() &&
                std::get<food::PlaySound>(stacked[6]).sound == Writer{}.varint(version == 769 ? 1017 : 1057).take(),
                "owned inline and registered sound holders outlive the source stack");
        const auto type = codec.type_id("death_protection").value();
        for (const auto& patch : {
                 Patch::make(version == 769 ? 772 : 769, {{type, Writer{}.varint(0).take()}}, {}, {}),
                 Patch::make(version, {{type, Writer{}.varint(0).varint(0).take()}}, {}, {}),
                 Patch::make(version, {{type, Writer{}.varint(1).varint(5).take()}}, {}, {})})
            require(!lookup({items::totem_of_undying, 1, 0, patch}), "invalid data must never trigger the default");
        for (const auto& bad : {"{type:play_sound}", "{type:teleport_randomly,diameter:0f}",
                                "{type:apply_effects,effects:[],probability:1.1f}", "{type:unknown}"}) {
            const auto text = std::string("stone[death_protection={death_effects:[") + bad + "]}]";
            require(!server::item_argument(text, tables, codec, data.components), text);
        }
    }
}
} // namespace
} // namespace circuit::test
