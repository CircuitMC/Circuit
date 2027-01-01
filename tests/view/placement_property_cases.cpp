// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "../../src/server/server_data.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>

namespace circuit::test {
namespace {
CIRCUIT_TEST("block placement applies item properties to the oriented state on both releases") {
    constexpr PlayerKey owner{23, 83};
    constexpr BlockPos floor{2, 1, 3}, target{2, 2, 3};
    const PlayerUse use{owner, 36, floor, Direction::up, Direction::north, Direction::north, false, true, 3, 3};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto loaded = server::load_server_data(bundle, {jar, {}}).value();
        runtime::EngineOptions options;
        options.data = loaded.game;
        const auto codec = protocol::ComponentCodec::for_protocol(bundle.protocol);
        for (const auto& family : loaded.game->goat_horns) {
            require(family.size() == 4,"four instruments for each horn tag");
            for (const auto& patch : family) {
                ItemStack horn{items::goat_horn,1};
                horn.components = patch;
                require(loaded.game->instrument_of(horn).has_value(),"a dropped horn can be played");
            }
        }
        const auto state = codec->type_id("block_state").value();
        const auto bees = codec->type_id("bees").value();
        require(state == (bundle.protocol == 769 ? 63 : 67) && bees == state + 1, "component ids");
        WorldDump initial;
        initial.entity_namespace = entity::Uuid{41, 67};
        initial.next_entity_id = 1;
        const auto trial = [&](std::string_view name, GameData::BlockProperties properties,
                               std::initializer_list<std::string_view> expected,
                               std::optional<protocol::Bytes> occupants = std::nullopt) {
            auto strict = runtime::strict_engine_factory()(bundle, 41, options, &initial);
            auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, options, &initial);
            auto tag = protocol::nbt::Tag::compound();
            for (const auto& [key, value] : properties) tag.set(key, protocol::nbt::Tag::string(value));
            auto encoded = codec->from_save(state, tag, {}).value();
            std::vector<ComponentPatch::Added> fields{{state, std::move(encoded)}};
            const bool resident = occupants && occupants->size() > 1;
            if (occupants) fields.push_back({bees, std::move(*occupants)});
            ItemStack stack{items::by_name(std::string("minecraft:") + std::string(name)).value(), 1};
            stack.components = ComponentPatch::make(bundle.protocol, std::move(fields), {}, {});
            require(loaded.game->block_state_of(stack.components).has_value(), "canonical block state");
            Admissions admit;
            const auto step = [&](std::vector<CommandBody> commands) {
                const auto actions = admit(std::move(commands));
                strict->advance(actions);
                oracle->advance(actions);
                require(strict->dump() == oracle->dump() && strict->trace() == oracle->trace() &&
                        strict->changes() == oracle->changes() && strict->events() == oracle->events() &&
                        strict->persistence() == oracle->persistence(), "block placement parity");
            };
            step({ticket(1, {}, 0)});
            step({place(floor, name == "wheat_seeds" ? registry_block("farmland") : blocks::stone()),
                  place({1, 1, 3}, blocks::stone()), place({3, 1, 3}, blocks::stone()),
                  PlayerPresence{owner, {1.5, 2, 3.5}}, PlayerMode{owner, 0}, SetPlayerSlot{owner, 36, stack}});
            step({use});
            const auto now = strict->dump();
            const auto block = state_at(now, target);
            const auto hand = now.players.front().slots[36];
            if (!expected.size()) {
                require(block.is_air() && hand == stack && !block_entity_at(now, target) &&
                        of_kind(strict->trace(), TraceKind::command_rejected).size() == 1, "unrepresentable occupants");
                return;
            }
            const auto value = block_notation(block);
            for (const auto property : expected)
                require(value.contains(property), std::string(name) + " expected " + std::string(property) + " in " + value);
            require(hand.empty(), "item consumed exactly once");
            if (resident && name == "bee_nest") {
                require(block_entity_at(now,target) && block_entity_at(now,target)->hive &&
                        block_entity_at(now,target)->hive->bees.size() == 1, "one live resident");
                const auto& bee = block_entity_at(now,target)->hive->bees.front();
                require(bee.ticks == 44 && bee.nectar && bee.health == 7.5f, "carried resident ticks once after placement");
            }
            if (name == "oak_door") {
                const auto upper = block_notation(state_at(now, target.relative(Direction::up)));
                require(upper.contains("half=upper") && upper.contains("facing=east") && upper.contains("hinge=right"),
                        "door halves share the applied direction and hinge");
            }
            if (name == "red_bed") {
                const auto head = block_notation(state_at(now, target.relative(Direction::east)));
                require(head.contains("part=head") && head.contains("facing=east"), "bed head follows the applied direction");
            }
            require(runtime::strict_engine_factory()(bundle, 41, options, &now)->dump() == now, "block placement cold recovery");
        };
        trial("oak_log", {{"axis", "x"}, {"irrelevant", "false"}}, {"oak_log", "axis=x"});
        trial("oak_log", {{"axis", "Z"}}, {"axis=y"});
        trial("stone", {{"age", "2"}}, {"minecraft:stone"});
        for (const auto age : {"03", "+3", "3"}) trial("wheat_seeds", {{"age", age}}, {"wheat", "age=3"});
        for (const auto age : {"8", "-1", "3e0", "+-1", "2147483648"}) trial("wheat_seeds", {{"age", age}}, {"age=0"});
        trial("oak_slab", {{"type", "top"}}, {"type=top"});
        trial("oak_stairs", {{"facing", "east"}, {"half", "top"}}, {"facing=east", "half=top"});
        trial("barrel", {{"facing", "east"}}, {"facing=east"});
        trial("chest", {{"facing", "east"}}, {"facing=east", "type=single"});
        trial("dropper", {{"facing", "up"}}, {"dropper", "facing=up"});
        trial("hopper", {{"facing", "up"}}, {"facing=down"});
        trial("repeater", {{"delay", "8"}, {"facing", "east"}}, {"delay=1", "facing=east"});
        trial("repeater", {{"delay", "4"}, {"facing", "west"}}, {"delay=4", "facing=west"});
        trial("powered_rail", {{"powered", "true"}}, {"shape=north_south", bundle.protocol == 772 ? "powered=true" : "powered=false"});
        trial("oak_door", {{"facing", "east"}, {"hinge", "right"}}, {"facing=east", "hinge=right", "half=lower"});
        trial("red_bed", {{"facing", "east"}}, {"facing=east", "part=foot"});
        trial("beehive", {{"facing", "south"}, {"honey_level", "3"}}, {"facing=south", "honey_level=3"});
        apiary::Hive hive;
        auto& bee = hive.bees.emplace_back();
        bee.minimum = 2400;
        bee.ticks = 43;
        bee.nectar = true;
        bee.health = 7.5f;
        bee.fields = apiary::Bee::nectar_field | apiary::Bee::health_field;
        const auto patch = loaded.game->hive_components(hive,3).value();
        require(*loaded.game->hive_occupants(patch).value() == hive && patch.added().size() == 2 &&
                patch.added().back().type == bees, "two typed silk touch components");
        trial("bee_nest", {{"honey_level", "3"}}, {"honey_level=3"}, patch.added().back().value);
        require(loaded.game->hive_components({},0)->empty() == (bundle.protocol == 772),
                "only the older empty silk-touch item includes the zero property");
        trial("bee_nest", {{"honey_level", "5"}}, {"honey_level=5"}, protocol::Bytes{std::byte{0}});
        trial("bee_nest", {{"honey_level", "5"}}, {}, protocol::Bytes{std::byte{1}, std::byte{10}, std::byte{0},
                                                                      std::byte{0}, std::byte{0}});
    }
}
} // namespace
} // namespace circuit::test
