// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/actor_action.hpp>
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/entity_loader.hpp>
#include <circuit/gameplay/operation_fault.hpp>
#include <circuit/gameplay/placement.hpp>
#include <expected>
#include <functional>
#include <span>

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
    bool always{}; // applies even though it reports a failure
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
                           PlacementBudget&);

// Whether a corner of a region is loaded and inside the world.
[[nodiscard]] OperationFault corner(RuleContext&, contracts::BlockPos);
// Puts an entity of the current level at another place of it. It leaves its
// seat, takes its own passengers along and forgets a portal it touched.
void relocate(RuleContext&, contracts::EntityId, contracts::Vec3 to);
// Where `relocate` leaves the body. Its column must be loaded.
[[nodiscard]] contracts::Vec3 rest_point(const Entity&, contracts::Vec3 to);
// Whether the current level can hold the entity as a command would leave it,
// and whether that world could be saved and opened. Asked before any change.
[[nodiscard]] OperationFault admission(RuleContext&, const Entity& future);
// The same for the bodies of a summon and their seats.
[[nodiscard]] OperationFault admission(RuleContext&, std::span<const LoadedEntity> party);
// The same for an entity that arrives from a level with all that rides it.
[[nodiscard]] OperationFault admission(RuleContext&, const Entity& lead, contracts::DimensionId from);
// Exchanges one block and its contents. Nothing spills and no neighbor is
// told; the caller sends the updates. Without contents a new block gets empty
// ones. Returns the previous state of a change.
std::optional<BlockState> exchange(RuleContext&, contracts::BlockPos, BlockState, const BlockEntity* contents);

[[nodiscard]] Planned edit_tags(RuleContext&, const contracts::EditTags&);
[[nodiscard]] Planned random(RuleContext&, const contracts::RandomAction&);
[[nodiscard]] Planned run_command(RuleContext&, const contracts::RunCommand&);
[[nodiscard]] Planned client_loading(RuleContext&, const contracts::ClientLoading&);
[[nodiscard]] Planned lock_difficulty(RuleContext&, const contracts::DifficultyLock&);
[[nodiscard]] Planned schedule(RuleContext&, const contracts::ScheduleFunction&, const Source&);
[[nodiscard]] Planned clear_schedule(RuleContext&, const contracts::ClearSchedule&);
[[nodiscard]] Planned ride(RuleContext&, const contracts::RideAction&);
[[nodiscard]] Planned summon(RuleContext&, const contracts::SummonData&);
[[nodiscard]] Planned edit_entity(RuleContext&, const contracts::EditEntity&);
[[nodiscard]] Planned replace_item(RuleContext&, const contracts::SetActorItem&);
[[nodiscard]] Planned move(RuleContext&, const contracts::MoveActors&);
[[nodiscard]] Planned damage(RuleContext&, const contracts::DamageAction&);
[[nodiscard]] Planned enchant(RuleContext&, const contracts::EnchantAction&);
[[nodiscard]] Planned set_attribute(RuleContext&, const contracts::SetAttribute&);
[[nodiscard]] Planned clone(RuleContext&, const contracts::CloneAction&, const PlacementBudget&);
[[nodiscard]] Planned fill_blocks(RuleContext&, const contracts::FillBlocks&, const PlacementBudget&);
[[nodiscard]] Planned fill_biome(RuleContext&, const contracts::FillBiome&, const PlacementBudget&);
[[nodiscard]] Planned spread_players(RuleContext&, const contracts::SpreadPlayers&, Scoreboard&, std::size_t& allowance);

} // namespace circuit::gameplay::operation
