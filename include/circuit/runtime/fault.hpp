// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>
#include <cstdint>
#include <string>
#include <variant>

// The unit of work an engine was running when a tick ended with an
// exception. It is what the executor itself had started, never a guess: work
// that belongs to no unit leaves it empty.
namespace circuit::runtime {
namespace unit {
struct Command {
    std::uint64_t admission{};
};
struct ScheduledFunction {
    std::string id;
    bool tag{};
    std::int64_t due{};
};
// A command that a function or an operator queued for this tick.
struct QueuedCommand {
    std::uint64_t index{};
};
struct ScheduledTick {
    contracts::TickList list{};
    gameplay::ScheduledTick tick;
};
struct BlockEvent {
    gameplay::BlockEvent event;
};
struct RandomTicks {
    contracts::ChunkPos column;
};
// Tickets, arrivals, spawning, raids and the End fight, by root.
struct LevelStage {
    std::uint64_t root{};
};
struct Player {
    contracts::PlayerKey key;
};
struct Entity {
    contracts::EntityId id;
    entity::Uuid uuid{};
    gameplay::EntityKind kind{};
    contracts::Vec3 position{}; // at the start of its turn
};
struct BlockEntity {
    contracts::BlockPos pos;
};
} // namespace unit

struct FaultUnit {
    using Work = std::variant<std::monostate, unit::Command, unit::ScheduledFunction, unit::QueuedCommand,
                              unit::ScheduledTick, unit::BlockEvent, unit::RandomTicks, unit::LevelStage, unit::Player,
                              unit::Entity, unit::BlockEntity>;
    contracts::DimensionId level{}; // where the unit started
    Work work;
    std::uint64_t tick{}; // the tick that was being computed
};

} // namespace circuit::runtime

// Called when a unit starts. The function is empty. Only a test program can
// replace it, and only when it is linked (--wrap); a server has no way to
// reach another one.
extern "C" void circuit_unit_started(const circuit::runtime::FaultUnit& unit);
