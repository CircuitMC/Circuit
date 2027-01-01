// SPDX-License-Identifier: AGPL-3.0-only
// Item counters and hands from the progress/statistics recordings.
#include "saved_fixture.hpp"
#include <circuit/protocol/components.hpp>

namespace {
using namespace circuit::test;
using namespace circuit::test::saved;

CIRCUIT_TEST("filling a map counts once even when creative keeps the last empty map") {
    for (auto game : games) for (bool creative : {false, true}) {
        Host h(game, DimensionId::overworld);
        const auto* codec = circuit::protocol::ComponentCodec::for_protocol(h.bundle.protocol);
        auto data = std::make_shared<GameData>();
        data->with_int_component = [codec](const ComponentPatch& patch, std::string_view name, std::optional<int> id) {
            return codec->with_varint(patch, name, id, {}).value();
        };
        h.options.data = data;
        h.open(h.strict->dump());
        h.step({near, PlayerMode{user, static_cast<std::uint8_t>(creative)},
                SetPlayerSlot{user, hotbar_first, {items::map, static_cast<std::uint8_t>(creative ? 1 : 2)}}});
        const auto state = h.saved_step({PlayerUseItem{user, hotbar_first, {}, 0, 0, creative ? 5. : 4.5, !creative, {}, true}});
        const auto& inv = state.players.at(0);
        require(inv.statistics.get(StatisticKind::used, "minecraft:map") == 1 &&
                inv.slots[hotbar_first] == ItemStack{items::map, 1}, "one use and one empty map left");
        require(state.maps.size() == 1 && std::ranges::count_if(inv.slots, [&](const ItemStack& stack) {
            return stack.item == items::filled_map && codec->varint_of(stack.components, "map_id") == state.maps.front().id;
        }) == 1, "one filled map with the new id");
    }
}
} // namespace
