// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
enum class Projection { unreadable, overflow, bad_rest, fits, padded, absent };

void place_box(std::string_view version, Projection mode, bool survival, std::string_view rules = portal_rules) {
    const auto& bundle = **BundleRegistry::select_for_replay(version, rules);
    constexpr PlayerKey owner{41, 89};
    constexpr BlockPos floor{2, 1, 3}, target{2, 2, 3};
    const auto box = named(items::by_name("minecraft:shulker_box").value(), 1, "packed", 0, bundle.protocol);
    const ItemStack last{items::iron_ingot, 23};
    auto data = std::make_shared<GameData>();
    if (mode != Projection::absent) {
        data->container_of = [mode, last](const ComponentPatch&) -> std::optional<std::vector<ItemStack>> {
            if (mode == Projection::unreadable) return std::nullopt;
            std::vector<ItemStack> slots(mode == Projection::padded ? 256 : mode == Projection::overflow ? 28 : 27);
            slots[mode == Projection::overflow ? 27 : 26] = last;
            return slots;
        };
        data->with_container = [mode](const ComponentPatch& patch, std::span<const ItemStack>) -> std::optional<ComponentPatch> {
            if (mode == Projection::bad_rest) return std::nullopt;
            return patch;
        };
    }
    rt::EngineOptions options;
    options.data = data;
    WorldDump state;
    state.entity_namespace = circuit::entity::Uuid{41, 67};
    state.next_entity_id = 1;
    auto strict = rt::strict_engine_factory()(bundle, 41, options, &state);
    auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, options, &state);
    Admissions admit;
    const auto step = [&](std::vector<CommandBody> commands) {
        const auto actions = admit(std::move(commands));
        strict->advance(actions);
        oracle->advance(actions);
        const auto result = strict->dump();
        const auto expected = oracle->dump();
        require(result == expected && digest(result) == digest(expected), "same projected box state");
        require(strict->trace() == oracle->trace() && strict->events() == oracle->events() &&
                strict->changes() == oracle->changes() && strict->persistence() == oracle->persistence(),
                "same placement records and dirty columns");
        return result;
    };
    step({ticket(1, {}, 0)});
    step({place(floor, blocks::stone()), place({1, 1, 3}, blocks::stone()),
          PlayerPresence{owner, {1.5, 2.0, 3.5}}, PlayerMode{owner, static_cast<std::uint8_t>(survival ? 0 : 1)}});
    const auto before = step({SetPlayerSlot{owner, 36, box}});
    require(before.players.size() == 1 && before.players.front().slots[36] == box, "the original item is present");
    const auto after = step({PlayerUse{owner, 36, floor, Direction::up, Direction::north, Direction::north, false, survival, 3, 3}});
    const auto rejected = of_kind(strict->trace(), TraceKind::command_rejected);
    const auto* be = block_entity_at(after, target);
    const auto& hand = after.players.front().slots[36];
    if (rules == portal_rules && mode != Projection::fits && mode != Projection::padded) {
        require(rejected.size() == 1 && rejected.front().b == static_cast<std::uint64_t>(ErrorCode::unsupported),
                "an unrepresentable box is refused before placement");
        require(!be && state_at(before, target) == state_at(after, target) && hand == box,
                "no placement or component loss on rejection");
    } else {
        require(rejected.empty() && be && be->kind == BlockType::shulker_box && be->slots.size() == 27,
                "the placed box has exactly one container");
        require(survival ? hand.empty() : hand == box, "only a successful survival placement consumes the item");
        if (mode == Projection::absent) {
            require(be->components.empty() && std::ranges::all_of(be->slots, &ItemStack::empty),
                    "historical placements without a codec keep their empty box");
        } else {
            require(be->components == box.components && be->slots[26] == (mode == Projection::overflow ? ItemStack{} : last),
                    "the last real slot and name survive, with historical overflow kept for replay");
        }
    }
}

CIRCUIT_TEST("shulker placement is atomic when the contents or remaining components cannot be represented") {
    for (auto version : {"java-1.21.4", "java-1.21.8"})
        for (bool survival : {false, true})
            for (auto mode : {Projection::unreadable, Projection::bad_rest, Projection::absent, Projection::overflow})
                place_box(version, mode, survival);
}

CIRCUIT_TEST("shulker placement keeps the last slot and permits empty trailing slots without changing old replays") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (bool survival : {false, true})
            for (auto mode : {Projection::fits, Projection::padded}) place_box(version, mode, survival);
        place_box(version, Projection::overflow, true, player_rules);
        place_box(version, Projection::absent, true, player_rules);
    }
}
} // namespace
