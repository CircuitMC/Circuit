// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/actor_action.hpp>
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/operation_fault.hpp>
#include <circuit/gameplay/placement.hpp>
#include <expected>
#include <functional>

// The rules behind replay tag 303 (contracts/world_operation.hpp). A plan
// inspects the world without changing it, or refuses. Its result is known
// before anything is written, because stores are checked against it first.
namespace circuit::gameplay::operation {

struct Plan {
    bool success{};
    std::int32_t value{};
    OperationReply reply{};
    std::size_t work{1};
    std::function<void()> apply{};
};
// The error is unavailable or capacity: nothing ran and no store is written.
using Planned = std::expected<Plan, PlacementStatus>;

[[nodiscard]] inline Plan refused(OperationFault fault, std::vector<double> numbers = {}) {
    Plan plan;
    plan.reply = {static_cast<std::uint8_t>(fault), std::move(numbers)};
    return plan;
}

// The target as admitted, or null once it is gone. The caller has entered
// the target's level.
[[nodiscard]] const Entity* find_body(RuleContext&, const contracts::BoundActor&);
[[nodiscard]] const PlayerInventory* find_user(RuleContext&, const contracts::BoundActor&);

struct Source {
    contracts::BlockPos pos;
    std::int64_t time{}; // the game time this command sees
};

[[nodiscard]] Planned plan(RuleContext&, const contracts::WorldOperation&, Scoreboard&, const Source&,
                           const PlacementBudget&);

[[nodiscard]] Planned edit_tags(RuleContext&, const contracts::EditTags&);
[[nodiscard]] Planned random(RuleContext&, const contracts::RandomAction&);
[[nodiscard]] Planned schedule(RuleContext&, const contracts::ScheduleFunction&, const Source&);
[[nodiscard]] Planned clear_schedule(RuleContext&, const contracts::ClearSchedule&);
[[nodiscard]] Planned ride(RuleContext&, const contracts::RideAction&);
[[nodiscard]] Planned damage(RuleContext&, const contracts::DamageAction&);
[[nodiscard]] Planned enchant(RuleContext&, const contracts::EnchantAction&);
[[nodiscard]] Planned clone(RuleContext&, const contracts::CloneAction&, const PlacementBudget&);
[[nodiscard]] Planned fill_biome(RuleContext&, const contracts::FillBiome&);
[[nodiscard]] Planned spread_players(RuleContext&, const contracts::SpreadPlayers&, Scoreboard&);

} // namespace circuit::gameplay::operation
