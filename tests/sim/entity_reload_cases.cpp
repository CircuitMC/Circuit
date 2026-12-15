// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/scenario.hpp"
#include <memory>
#include <stdexcept>
#include <vector>

namespace {
using namespace circuit::test;
constexpr auto overworld = DimensionId::overworld;

// The same item and tickets as the rule test for a normal unload at tick 6.
// On a second unload at tick 11 the item is still waiting to return.
std::vector<CommandBody> item_inputs(Tick t, bool interrupt) {
    switch (t) {
    case 1: return {ticket(1, {0, 0}, 0), SetGameRule{"randomTickSpeed", 0}};
    case 2: return {place({4, -1, 4}, blocks::stone()), SpawnItem{at_block(4.5, 0., 4.5), {}, {items::stone, 3}}};
    case 6: return {RemoveTicket{1}};
    case 7: if (!interrupt) return {RemoveEntity{EntityId{1}}}; break;
    case 10: return {ticket(2, {0, 0}, 0)};
    case 11: if (interrupt) return {RemoveTicket{2}}; break;
    case 13: if (interrupt) return {ticket(3, {0, 0}, 0)}; break;
    default: break;
    }
    return {};
}

void check_item_reload(const VersionBundle& bundle, bool interrupt) {
    auto engine = make_engine(bundle, 7);
    Admissions admit;
    const Tick back = interrupt ? 14 : 11;
    std::vector<std::unique_ptr<circuit::runtime::Engine>> restored;
    for (Tick t = 1; t <= back + 1; ++t) {
        const auto commands = admit(item_inputs(t, interrupt));
        engine->advance(commands);
        const auto state = engine->dump();
        for (auto& branch : restored) {
            branch->advance(commands);
            require(branch->dump() == state && branch->trace() == engine->trace() && branch->changes() == engine->changes(),
                    "continuation from a saved item matches every uninterrupted tick");
        }
        const auto removed = of_kind(engine->trace(), TraceKind::entity_removed);
        const auto loaded = of_kind(engine->trace(), TraceKind::entity_loaded);
        if (t == 6)
            require(removed.size() == 1 && removed.front().a == 1 && removed.front().b == static_cast<std::uint64_t>(RemovalReason::unloaded),
                    "one removal on the first unload");
        else require(removed.empty(), "waiting items have not reappeared and cannot leave again");
        if (t == back)
            require(loaded.size() == 1 && loaded.front().a == 2 && loaded.front().b == 1, "one new id on return");
        else require(loaded.empty(), "no early or duplicate return");

        if (t < 5) continue;
        require(state.overworld().entities.size() == 1, "the item stays in the dump even while unloaded");
        const auto& item = state.overworld().entities.front();
        require(item.item().stack == ItemStack{items::stone, 3}, "the saved stack keeps its contents");
        if (t == 5)
            require(engine->entity(overworld, {1}) == item && item.tick_count == 4 && item.item().age == 4, "visible before unload");
        if (!interrupt && (t == 6 || t == 7)) {
            const auto floor = engine->block(overworld, {4, -1, 4});
            require(!floor && floor.error() == ErrorCode::unloaded_chunk && !engine->entity(overworld, {1}),
                    "queries hide both the unloaded column and its item");
            if (t == 7) {
                const auto rejected = of_kind(engine->trace(), TraceKind::command_rejected);
                require(rejected.size() == 1 && rejected.front().b == static_cast<std::uint64_t>(ErrorCode::unknown_entity),
                        "the old id cannot be used by a command either");
            }
        }
        if (t == 10 || (interrupt && t == 13))
            require(item.id.value == 1 && item.returns == t + 1 && !engine->entity(overworld, {1}), "hidden until the tick after loading");
        if (t >= 10 && t <= 12) {
            restored.push_back(restore_engine(bundle, 7, state));
            require(restored.back()->dump() == state, "the engine's own dump can be restored exactly");
        }
        if (interrupt && (t == 11 || t == 12)) {
            require(item.id.value == 1 && !item.returns && state.next_entity_id == 2 && !engine->entity(overworld, {1}),
                    "unloading cancels the pending return without allocating an id");
            auto corrupt = state;
            for (const Tick due : {t, t + 1}) {
                corrupt.level(overworld).entities.front().returns = due;
                bool refused = false;
                try {
                    (void)restore_engine(bundle, 7, corrupt);
                } catch (const std::invalid_argument&) {
                    refused = true;
                }
                require(refused, "an unloaded item cannot have a pending return");
            }
        }
        if (t >= back)
            require(!engine->entity(overworld, {1}) && engine->entity(overworld, {2}) == item && item.id.value == 2 &&
                        !item.returns && item.tick_count == t - back && item.item().age == static_cast<std::int32_t>(4 + t - back),
                    "only the new id is visible and the counter restarts before the next entity tick");
    }
}
} // namespace

CIRCUIT_TEST("item reload hides an unloaded entity until its return in 1.21.4") {
    check_item_reload(**BundleRegistry::select_for_simulation("java-1.21.4"), false);
}

CIRCUIT_TEST("item reload hides an unloaded entity until its return in 1.21.8") {
    check_item_reload(**BundleRegistry::select_for_simulation("java-1.21.8"), false);
}

CIRCUIT_TEST("item reload interrupted by a second unload still restores and replays in 1.21.4") {
    check_item_reload(**BundleRegistry::select_for_simulation("java-1.21.4"), true);
}

CIRCUIT_TEST("item reload interrupted by a second unload still restores and replays in 1.21.8") {
    check_item_reload(**BundleRegistry::select_for_simulation("java-1.21.8"), true);
}

CIRCUIT_TEST("item reload only cancels the return in the column losing its ticket") {
    const auto& bundle = **BundleRegistry::select_for_simulation("java-1.21.8");
    auto engine = make_engine(bundle, 7);
    Admissions admit;
    for (Tick t = 1; t <= 11; ++t) {
        auto inputs = item_inputs(t, true);
        if (t == 1) inputs.push_back(ticket(4, {10, 0}, 0));
        if (t == 2) inputs.push_back(SpawnItem{at_block(164.5, 10., 4.5), {}, {items::stone, 1}});
        if (t == 6) inputs.push_back(RemoveTicket{4});
        if (t == 10) inputs.push_back(ticket(5, {10, 0}, 0));
        engine->advance(admit(std::move(inputs)));
    }
    const auto loaded = of_kind(engine->trace(), TraceKind::entity_loaded);
    require(loaded.size() == 1 && loaded.front().a == 3 && loaded.front().b == 2 && engine->entity(overworld, {3}),
            "the other column still receives its item on schedule");
    const auto state = engine->dump();
    require(state.overworld().entities.size() == 2 && state.overworld().entities.front().returns == 0,
            "the unloaded item stays saved without a pending return");
}
