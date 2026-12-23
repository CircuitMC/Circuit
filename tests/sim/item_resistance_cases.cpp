// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>

namespace {
using namespace circuit::test;
CIRCUIT_TEST("dropped stacks distinguish ignition, burning and direct lava damage across recovery") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {player_rules, portal_rules}) {
            const auto& bundle = **BundleRegistry::select_for_replay(id, rules);
            const auto registered = [&](std::string_view name) {
                const auto index = registry::find_block(bundle.schema.content_release, name).value();
                return BlockState::registered(registry::block(index).default_state);
            };
            for (std::string_view tag : {"minecraft:in_fire", "minecraft:on_fire", "minecraft:lava"}) {
                auto data = std::make_shared<GameData>();
                data->item_resists = [tag](const ItemStack& item, std::string_view source) {
                    return item.item == items::stone && tag == source;
                };
                circuit::runtime::EngineOptions options;
                options.data = data;
                WorldDump state;
                state.entity_namespace = circuit::entity::Uuid{11, 79};
                state.next_entity_id = 1;
                Admissions admit;
                const auto step = [&](std::vector<CommandBody> commands) {
                    auto strict = restore_engine(bundle, 7, state, options);
                    auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, options, &state);
                    auto batch = admit(std::move(commands));
                    strict->advance(batch);
                    oracle->advance(batch);
                    state = strict->dump();
                    require(state == oracle->dump() && strict->trace() == oracle->trace() &&
                            strict->persistence() == oracle->persistence(), "identical item effects on recovery");
                    require(of_kind(strict->trace(), TraceKind::command_rejected).empty(), "drop and block changes accepted");
                };
                const auto item = [&]() -> auto& {
                    auto& all = state.level(DimensionId::overworld).entities;
                    require(all.size() == 1, "one surviving item");
                    return all.front().item();
                };
                step({ticket(1, {}, 0)});
                step({place({8, -61, 8}, registered("netherrack")), place({7, -60, 8}, blocks::stone()),
                      place({9, -60, 8}, blocks::stone()), place({8, -60, 7}, blocks::stone()),
                      place({8, -60, 9}, blocks::stone()), SpawnItem{{8.5, -59.75, 8.5}, {}, {items::stone, 1}, 10000}});
                item().fire = 60;
                step({});
                const bool resistant = rules == portal_rules && tag == "minecraft:in_fire";
                const bool burning = rules == portal_rules && tag == "minecraft:on_fire";
                require(item().health == (resistant || burning ? 5 : 4) &&
                        item().fire == (resistant ? (bundle.protocol == 769 ? 56 : 0) : 59),
                        "direct fire immunity clears flame, burning resistance spares only the due damage");
                item().health = 5;
                item().fire = 0;
                step({place({8, -60, 8}, lava_source())});
                const bool lava = rules == portal_rules && tag == "minecraft:lava";
                require(item().health == (resistant || lava ? 5 : 1) && item().fire == (resistant ? 0 : 300),
                        "standalone lava resistance does not suppress ignition");
                step({});
                if (resistant || lava) {
                    require(item().health == 5 && item().fire == (resistant ? 0 : 300),
                            "immunity survives another lava tick and restore");
                } else {
                    require(state.overworld().entities.empty(), "two direct hits destroy an unprotected item");
                }
            }
        }
    }
}
} // namespace
