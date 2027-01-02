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
    contracts::WorldBorder& border;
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
    bool early{}; // see BlockSource
    [[nodiscard]] gameplay::command_cell::Reply run(contracts::BlockPos pos, const contracts::CommandMemory& memory,
                                                    contracts::EntityId vehicle);
    // One entry of the function schedule, due now.
    void run_function(contracts::BlockPos spawn, const gameplay::FunctionSchedule::Entry&, bool early = false);
    // What the server calls before the clock steps to `now`: the functions of
    // #minecraft:load if they wait in the schedule, then those of #minecraft:tick.
    // Each is a call of its own (commands/tick_tags).
    [[nodiscard]] static std::vector<gameplay::FunctionSchedule::Entry> early_functions(
        gameplay::FunctionSchedule&, const BlockInterpreter&, std::int64_t now);
    // A player's command, line by line. Nothing happens without the player.
    void run_command(const contracts::RunCommand&);
    // What enchantments asked for, with what follows from it.
    void run_effects(std::vector<gameplay::RuleContext::EffectCommand>& waiting);
private:
    [[nodiscard]] BlockSource::Result apply(const contracts::Command&);
};
} // namespace circuit::runtime::detail
