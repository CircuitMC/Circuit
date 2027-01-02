// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <circuit/gameplay/command_cell.hpp>
#include <functional>
#include <map>
#include <circuit/runtime/forced_chunks.hpp>

namespace circuit::gameplay {
class RuleContext;
class Scoreboard;
class BossBars;
class TicketSet;
class CommandStore;
struct PlacementResult;
}

namespace circuit::runtime {

// Transient effects generated after the last admission in the tick.
// A frozen command prefix never contains a scheduled command.
struct BlockMessage {
    bool broadcast{};
    bool operators{}; // a broadcast only permission level 1 and above receives
    contracts::PlayerKey except{}; // of a broadcast
    std::vector<contracts::PlayerKey> audience{};
    std::vector<std::byte> packet{}, minimal{};
    bool operator==(const BlockMessage&) const = default;
};

struct TransportEffect {
    contracts::PlayerTransport request;
    contracts::Vec3 from;
    contracts::DimensionId source{}, destination{};
    bool operator==(const TransportEffect&) const = default;
};

// A structure as a player's button saved it. Unlike what redstone saves
// under the same name, it also belongs in a file.
struct SavedStructure {
    std::string name;
    contracts::editor::TemplateHandle value;
    bool operator==(const SavedStructure& o) const { return name == o.name && *value == *o.value; }
};

struct BlockEffects {
    std::vector<BlockMessage> messages;
    std::vector<contracts::SetGameRule> rules;
    std::optional<std::uint8_t> difficulty;
    std::optional<contracts::WorldBorder> border{}; // as the last command of the tick left it
    std::vector<contracts::PlayerMode> modes{};
    std::vector<TransportEffect> transports{};
    std::vector<SavedStructure> structures{};
    std::optional<ForcedChunks> forced{};
    std::vector<std::string> refusals{}; // states that no save takes, one line for each command undone
    std::size_t bytes{};
    bool operator==(const BlockEffects&) const = default;
    void refuse(const std::string& why) {
        if (refusals.size() < 64) refusals.push_back(why);
    }
    bool append_messages(BlockEffects staged) {
        if (staged.bytes > (8u << 20) - bytes || staged.messages.size() > 4096 - messages.size()) return false;
        messages.reserve(messages.size() + staged.messages.size());
        for (auto& message : staged.messages) messages.push_back(std::move(message));
        bytes += staged.bytes;
        return true;
    }
    bool send(BlockMessage message) {
        constexpr std::size_t limit = 8u << 20;
        const auto cost = message.packet.size() + message.minimal.size() + message.audience.size() * sizeof(contracts::PlayerKey);
        if (cost > limit - bytes || messages.size() >= 4096) return false;
        bytes += cost;
        messages.push_back(std::move(message));
        return true;
    }
};

// What the functions of one tick may still do together, whether a command
// block, the schedule or a player started them. The official servers limit
// every start by itself (maxCommandChainLength), which bounds no tick.
struct FunctionBudget {
    static constexpr std::size_t visits_per_step = 64, bytes_per_step = 1024, allowance = 65536;
    std::size_t steps{allowance}; // lines, with a share for selectors and storage reads
    // The call that takes the last step still has the lines of one official
    // call, so that a function which schedules itself again gets there.
    std::size_t rest{allowance};
    // No other call may start.
    [[nodiscard]] bool empty() const noexcept { return !steps; }
    // The running call must stop.
    [[nodiscard]] bool spent() const noexcept { return !left(); }
    [[nodiscard]] std::size_t left() const noexcept { return steps + rest; }
    void take(std::size_t n) noexcept {
        const auto now = n < steps ? n : steps;
        steps -= now;
        n -= now;
        rest -= n < rest ? n : rest;
    }
};

// Synchronous, borrowed for one block command. Reads and effects take
// place at its position in the scheduled root. No connection, console
// or admission queue is exposed to the command source.
struct BlockSource {
    struct Result {
        bool success{};
        std::int32_t value{};
        // Of a deferred leaf, until the next command is applied.
        const gameplay::PlacementResult* placement{};
    };
    gameplay::RuleContext& world;
    contracts::BlockPos pos;
    const std::map<std::string, std::int32_t>& rules;
    const gameplay::Scoreboard& scores;
    const gameplay::BossBars& bars;
    const gameplay::TicketSet& tickets;
    const gameplay::CommandStore& storage;
    const std::int64_t& day_time;
    BlockEffects& effects;
    FunctionBudget& work;
    std::function<Result(const contracts::Command&)> apply;
    contracts::EntityId vehicle{}; // zero for a stationary command block
    // The server itself runs a scheduled function: at the corner of the
    // spawn block, with no block, entity or custom name.
    bool server{};
    // A player who runs the command, or none.
    contracts::PlayerKey player{};
    // It runs before the clock steps and sees the game time of the last tick.
    bool early{};
};

// Runs one command line. It also knows the members of the two function tags
// that the server calls by itself: #minecraft:load when the levels start and
// after a reload, #minecraft:tick in every tick. A tag with a member that did
// not load has none.
struct BlockInterpreter : std::function<gameplay::command_cell::Reply(BlockSource&, const contracts::CommandMemory&)> {
    using function::function;
    std::vector<std::string> on_load{}, on_tick{};
};
} // namespace circuit::runtime
