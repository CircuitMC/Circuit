// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/runtime/engine.hpp>
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/actor_action.hpp>
#include <circuit/gameplay/avatars.hpp>

namespace circuit::runtime::detail {

// Both executors supply their live global state and update streams. The
// interpreter receives only the read side plus a restricted write entry.
struct BlockProgramState {
    gameplay::RuleContext& ctx;
    const BlockInterpreter& interpreter;
    std::map<std::string, std::int32_t>& rules;
    std::int64_t& day;
    gameplay::Weather& weather;
    gameplay::Rng& random;
    std::uint8_t& difficulty;
    std::optional<std::uint8_t>& default_mode;
    std::optional<contracts::SetWorldSpawn>& world_spawn;
    gameplay::Scoreboard& board;
    gameplay::CommandStore& store;
    gameplay::PlacementBudget& budget;
    gameplay::StorageWriter write;
    std::vector<ScoreUpdate>& scores;
    std::vector<StorageUpdate>& storage;
    std::vector<PlacementUpdate>& placements;
    gameplay::TicketSet& tickets;
    std::function<void(contracts::DimensionId)> tickets_changed;
    gameplay::BossBars& bars;
    std::vector<BossUpdate>& boss_updates;
    BlockEffects& effects;
    FunctionBudget& work;
    gameplay::AvatarPoses& poses;
    gameplay::AttackHands& hands;
    [[nodiscard]] gameplay::command_cell::Reply run(contracts::BlockPos pos, const contracts::CommandMemory& memory,
                                                    contracts::EntityId vehicle);
    // One entry of the function schedule, due now.
    void run_function(contracts::BlockPos spawn, const gameplay::FunctionSchedule::Entry&);
    // The next function of this tick, or none. The load functions go first,
    // then those of every tick, then what /schedule made due. `ticked` says
    // whether those of every tick had their turn.
    [[nodiscard]] static std::optional<gameplay::FunctionSchedule::Entry> next_function(
        gameplay::FunctionSchedule&, const BlockInterpreter&, std::int64_t now, bool& ticked);
    // A player's command, line by line. Nothing happens without the player.
    void run_command(const contracts::RunCommand&);
private:
    [[nodiscard]] BlockSource::Result apply(const contracts::Command&);
};
} // namespace circuit::runtime::detail
