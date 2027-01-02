// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "command_reader.hpp"
#include "calendar.hpp"
#include "action_reply.hpp"
#include "entity_target.hpp"
#include "function_reply.hpp"
#include "score_command.hpp"
#include <circuit/contracts/command_storage.hpp>
#include <circuit/contracts/commands.hpp>
#include <circuit/contracts/version.hpp>
#include <circuit/protocol/nbt.hpp>
#include <circuit/runtime/block_program.hpp>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace circuit::data { class DataPacks; }
namespace circuit::gameplay { struct BlockEntity; struct Entity; struct GameData; struct PlayerInventory; }
namespace circuit::protocol { struct ComponentContext; }
namespace circuit::runtime { class Engine; }

namespace circuit::server {

namespace storage_syntax { struct Instruction; }
namespace text { struct Source; }
struct ItemMatcher;
struct OperationLine;
class Wire;
struct ItemSlots;

std::vector<std::string_view> command_words(std::string_view text);
bool enqueue_placement(std::span<const std::string_view> args, contracts::BlockPos origin,
                       const contracts::VersionBundle& bundle, contracts::CommandQueue& queue,
                       contracts::DimensionId level = contracts::DimensionId::overworld);

struct StructureAnswer {
    std::string label;
    contracts::BlockPos coordinates;
    std::int32_t distance{};
    bool place{}; // a point of interest, no structure
};

// A direct data get resolves its target and value before assigning the
// result. Hand only this selected value to the synchronous reply formatter.
struct DataAnswer {
    std::variant<std::string, contracts::BlockPos, contracts::PlayerKey, EntityTarget> subject;
    protocol::nbt::Tag value;
    std::string path, field;
    std::optional<std::string> scale;
    std::int32_t result{};
    bool forked{}; // one of several answers of an execute branch
};

// The union of the tags of the selected entities, in alphabetical order.
struct TagAnswer {
    std::vector<EntityTarget> targets;
    std::vector<std::string> names;
};

// Where a command starts when that is not its block, vehicle or sender.
// An executor without an entity id is a player.
struct CallFrame {
    contracts::Vec3 at;
    contracts::DimensionId level{};
    std::optional<std::pair<float, float>> rotation{};
    bool eyes{};
    std::optional<EntityTarget> executor{};
};

struct CommandSource {
    contracts::BlockPos origin;
    const contracts::VersionBundle& bundle;
    std::string_view fingerprint;
    const std::map<std::string, std::int32_t>& rules;
    const runtime::Engine& engine;
    std::int64_t day_time;
    // Next admission at publication of the supplied tick. Absent while
    // publishing a prefix or before the initial snapshot is available.
    std::optional<std::uint64_t> settled;
    bool moving{};
    contracts::DimensionId level{contracts::DimensionId::overworld};
    // Borrow the board and names from this authorized session only for
    // the duration of a call. A staged group can outlive its queue entry.
    const Scoreboard* scores{};
    ScoreSource sender{};
    bool pending_scores{};
    bool score_reply_available{true};
    // Synchronous reads only. Functions never retain a session or inventory.
    const data::DataPacks* packs{};
    std::function<std::optional<int>(contracts::PlayerKey, const ItemSlots&, const ItemMatcher&)> inspect{};
    // Optional diagnostic for one authorized, direct invocation.
    struct ItemError {
        std::string_view key{};
        std::optional<std::size_t> cursor{};
        std::string name{};
        bool silent{};
        std::optional<contracts::BlockPos> position{};
        std::string_view registry{};
        std::optional<std::pair<int, int>> limit{};
        // Set instead of the fields above except the cursor.
        std::optional<CommandFailure> failure{};
        // Only commands of this very tick stand in the way: the same text
        // can be answered after them.
        bool pending{};
        // The text is a command, but nothing of it could be planned.
        bool planning{};
        // Only the running world can do it: see CommandSource::live.
        bool live{};
    };
    ItemError* item_error{};
    // Does a placement of the world's generator or a block with contents at
    // once and answers. A session has none and leaves its line to the world.
    struct LiveAnswer {
        bool success{};
        protocol::nbt::Tag reply{};
    };
    std::function<LiveAnswer(const OperationLine&, contracts::DimensionId, contracts::BlockPos)> live{};
    // Replaces what a block holds, from its form in the save. False when this
    // server cannot keep it.
    std::function<bool(contracts::DimensionId, contracts::BlockPos, const protocol::nbt::Tag&)> write_contents{};
    const protocol::ComponentContext* components{};
    // A synchronous projection of command storage, including admitted
    // writes from this session. Missing keys yield an empty compound.
    std::function<std::optional<protocol::nbt::Tag>(std::string_view)> read_storage{};
    // A projection supplies a complete top-level field or a proven
    // absence. An unavailable field rejects both forms of the guard.
    [[nodiscard]] bool entity_reads_ready(const contracts::CommandQueue&) const;
    using DataField = std::optional<protocol::nbt::Tag>;
    std::function<DataField(contracts::PlayerKey, std::string_view)> read_player{};
    std::function<DataField(const gameplay::Entity&, std::string_view)> read_entity{};
    std::function<DataField(const gameplay::BlockEntity&, gameplay::BlockState, contracts::BlockPos, std::string_view)> read_block{};
    // A direct score command followed by stored results needs a separate
    // reply boundary before the silent marker for the final assignment.
    std::size_t score_reply_slots{2};
    // Build a private projection for one call. The returned command is
    // immutable and has the proposed admission only if the whole plan
    // succeeds. A no-op consumes no admission. Discard the projection
    // on failure and never let it outlive the session's source.
    using StorageWrite = std::expected<std::optional<contracts::CommandStorage>, std::string>;
    std::function<StorageWrite(std::string_view id, std::string_view path,
                               protocol::nbt::Tag value, std::uint64_t admission)> store_numeric{};
    // Reserve a single private response against the caller's draft. No
    // callback publishes anything before the whole group is accepted.
    std::function<bool(const DataAnswer&)> answer_data{};
    std::size_t placement_reply_slots{4096};
    bool pending_placement_scores{}, pending_placement_storage{};
    // The command result and the retained value are independent. A
    // failed write can leave an intermediate collection behind.
    struct StorageOutcome {
        std::int32_t count{};
        std::optional<contracts::CommandStorage> write{};
    };
    using StorageAttempt = std::expected<StorageOutcome, std::string>;
    std::function<StorageAttempt(const storage_syntax::Instruction&, DataField input,
                                 std::uint64_t admission, bool reply)> modify_storage{};
    // Borrowed during planning. A sealed inventory cannot be inspected
    // unless its active table is available to both the plan and executor.
    const gameplay::GameData* inventory_data{};
    // Like data reads, a successful locate reserves its response before
    // the surrounding group (including any stores) can be submitted.
    std::function<bool(const StructureAnswer&)> answer_structure{};
    // A command block has a settled center, a rotation and no executor.
    // It cannot acquire the first online player as its source.
    bool block_source{};
    const Wire* summon_wire{};
    // Copy a settled inventory into the private command plan. No
    // player mutation is published before the whole plan succeeds.
    struct InventoryAccess {
        bool give{}, clear{}, replace{}, read_container{}, write_container{}, loot{};
    } inventory_access{};
    std::function<bool(contracts::PlayerKey, gameplay::PlayerInventory&)> open_inventory{};
    std::optional<EntityTarget> vehicle{};
    float vehicle_yaw{};
    // In the world only: the start of a line, and whether the interpreter
    // runs the called functions itself, one line after the other.
    const CallFrame* start{};
    bool split_calls{};
    // What is left of the rule maxCommandChainLength for a chain of commands.
    // Every modifier of execute takes one, and the command another one for
    // each source; `free` tells that a line took nothing, like a return.
    struct Chain {
        std::size_t left{};
        bool free{};
    };
    Chain* chain{}; // none: this command is a chain of its own
    bool scripted{}; // the line of a function, whose calls may name no function
    // Available only on an authorized v15 command path.
    bool settings{};
    std::optional<std::uint8_t> difficulty{};
    std::function<bool(std::int32_t)> spawn_radius_fits{};
    std::optional<contracts::ChunkPos> world_spawn_column{};
    bool allow_default_mode{};
    bool force_game_mode{};
    bool allow_spawnpoint{}, allow_experience{};
    bool allow_modes{}, allow_effects{}, allow_kill{};
    bool allow_operations{};
    // The caller reads the official sentence for every settled action.
    bool spoken{};
    // The caller's own level where a branch asks for more than its root.
    std::uint8_t permission{4};
    // Reserves the reply of a read, as answer_data does.
    std::function<bool(const TagAnswer&)> answer_tags{};
    // Answers `seed` or `list` and returns its result, or nothing when the
    // query is disabled. Only a visible one prints.
    using Replies = std::vector<protocol::nbt::Tag>;
    // The text source is what a component in the command reads.
    std::function<std::optional<std::int32_t>(std::string_view query, Replies*, const text::Source&)> read_session{};
    bool allow_transport{};
    // Messages borrow the active codec during planning. Only a command
    // block or command cart supplies a custom fallback name.
    std::function<const Wire&()> message_wire{};
    std::optional<contracts::WorldBorder> border{}; // in this moment, if the source may change it
    const contracts::CommandMemory* message_author{};
    bool allow_attributes{};
    const gameplay::BossBars* bars{};
    std::function<runtime::ForcedChunks()> forced{};
    std::uint64_t sound_seed{};
    runtime::FunctionBudget* work{}; // of the functions of this tick; null for a single command
};

namespace text { struct Source; }

// A command that stopped behind "execute summon". The entities exist only
// after their births, so the rest of the command runs in a second step.
struct Suspension;

struct CommandReport {
    enum class Reply { function, placement, stored_placement, passed, failed, skipped, calendar, score, score_read, group, data } reply{};
    std::string function;
    std::size_t writes{}, admissions{}, steps{}, skipped{};
    struct Setting {
        std::variant<contracts::SetGameRule, contracts::SetDifficulty, contracts::SetDefaultGameMode> value;
        bool query{}, success{}, visible{};
        std::uint64_t admission{};
    };
    std::vector<Setting> settings{};
    std::optional<contracts::SetWorldSpawn> world_spawn{};
    bool show_world_spawn{};
    // The border after each change and the packet that tells the clients.
    struct Border {
        std::uint64_t admission{};
        contracts::WorldBorder state;
        std::optional<protocol::Bytes> packet{};
    };
    std::vector<Border> borders{};
    // Project accepted changes for later input in this publication.
    std::vector<contracts::PlayerMode> modes{};
    std::vector<contracts::PlayerEffect> effects{};
    struct Clock {
        std::uint64_t admission{}; // zero for a query
        CalendarResult result;
    };
    std::vector<Clock> clocks;
    // Last score admission in an expanded chain, or zero for none. It
    // orders later reads without requesting one reply per nested command.
    std::uint64_t last_score{};
    // Single-context execute reads use the direct query boundary.
    // Functions and multi-context commands summarize nested reads.
    std::optional<ScoreQuery> query{};
    std::optional<ScoreResult> last_read{};
    std::size_t reads{};
    // Direct execute only. Nested writes share one silent marker.
    std::size_t score_receipts{1}, score_sources{1};
    // Terminal inventory, entity and data tests produce separate replies for
    // successful branches, in execution order.
    struct ItemTest {
        bool unless{};
        std::vector<int> counts;
    };
    std::optional<ItemTest> items{};
    // Area comparisons can succeed with a zero count. A plain
    // predicate has no count. A fork with no surviving source is silent.
    struct ConditionalReply {
        bool passed{};
        std::optional<int> count{};
    };
    std::optional<std::vector<ConditionalReply>> conditions{};
    bool reads_storage{};
    // The last mutation of the direct score command, when its feedback
    // precedes a separate batch of assignments from execute store.
    std::uint64_t direct_score{};
    struct Placement {
        enum class Mode { direct, fork, silent };
        std::uint64_t admission{};
        contracts::StoredPlacement command;
        Mode mode{};
        FunctionReply function{};
        contracts::DimensionId dimension{};
        std::string typed{}; // an operation's identifier as it was written
        bool modified{}; // an item modifier: each target has its own result
        std::optional<EntityTarget> speaker{}; // who `random roll` names; else the source
    };
    std::vector<Placement> placements;
    // Spoken sources only: finished actions, and entities whose names are
    // known once they exist.
    std::vector<Statement> statements{};
    bool travels{}; // a player changes the dimension
    std::vector<std::uint64_t> births{};
    // With one admission in `summons` for each source of the second step.
    std::shared_ptr<const Suspension> suspended{};
    std::vector<std::uint64_t> summons{};
    // A call that the interpreter runs after the writes of this line.
    struct Call {
        struct Member {
            std::string name;
            const std::vector<std::string>* lines{};
            // The expanded macro lines, in order, by their place in `lines`.
            std::shared_ptr<const std::vector<std::pair<std::size_t, std::string>>> expanded{};
        };
        std::vector<Member> members; // several for a tag
        std::optional<CallFrame> start{}; // absent: the source's own place
        // Receives the result ("execute store ... run function").
        std::shared_ptr<const Suspension> receipt{};
        bool forwards{};  // the calling function returns what this returns
        bool incomplete{}; // the member after these could not start
    };
    std::vector<Call> calls{};
    std::optional<std::pair<bool, std::int32_t>> answer{}; // the line returned from its function
    std::size_t answering{}; // or returns what this placement gives, counted from one
    bool stopped{}; // or ended it without a result
    bool cut{};     // the chain ended within the line
    struct FunctionResult {
        std::string name;
        bool success;
        std::int32_t value;
    };
    // A function that reaches its end without returning emits no value.
    // Entries are per called member, before any tag aggregation.
    std::vector<FunctionResult> returns{};
    std::vector<std::string> scheduled{};
    // A source failure precedes scheduling. A named failure belongs
    // to one member of an already scheduled call or tag.
    struct FunctionFailure {
        std::string member, key;
        std::vector<std::string> arguments{};
    };
    std::optional<FunctionFailure> function_failure{};
    bool expanded_function{};
    bool silent_return{};
    bool quiet{}; // a modifier could fork the source, so failures stay silent
    // In-world calls are staged with ordinary writes. Each terminal
    // execution frame contributes at most one success even when a fill
    // writes hundreds of cells or a callback also stores the result.
    struct BlockBranch {
        std::size_t admissions{};
        std::optional<bool> success;
    };
    std::size_t sounds{};
    std::shared_ptr<runtime::ForcedChunks> forced{};
    runtime::BlockEffects notifications;
    std::vector<protocol::nbt::Tag> feedback{}; // direct replies, never a function's inner lines
    std::vector<BlockBranch> block_branches;
    std::size_t block_tests{};

};

// Zero recipients is an ordinary command failure. A missing result
// rejects the whole plan before any queue admission or delivery.
[[nodiscard]] std::optional<std::int32_t> prepare_message(
    const CommandSource&, const ScoreSource&, const std::optional<EntityTarget>&,
    std::string_view, runtime::BlockEffects&, const text::Source* = nullptr, CommandFailure* = nullptr);

class Functions {
public:
    static Functions compile(const contracts::VersionBundle& bundle, const data::DataPacks& packs,
                             const protocol::ComponentContext* components = nullptr);
    [[nodiscard]] std::size_t size() const noexcept;
    [[nodiscard]] std::size_t tag_count() const noexcept;
    [[nodiscard]] std::span<const std::string> notes() const noexcept;
    // The commands of a function, or of a tag as calls of its members. Null
    // for one that is unknown or rejected.
    [[nodiscard]] const std::vector<std::string>* lines(std::string_view name) const;
    // The members whose lines a call without arguments runs. Empty for a
    // call that only the planner can answer.
    [[nodiscard]] std::vector<CommandReport::Call::Member> members(std::string_view name) const;
    [[nodiscard]] bool known(std::string_view name) const;

    // Only for an authorized local command. Validate and enqueue the entire
    // call in source order. Actual effects are decided in the tick.
    [[nodiscard]] std::expected<CommandReport, std::string> execute(
        std::string_view command, const CommandSource& source, contracts::CommandQueue& queue) const;
    // The second step, with the entity of each birth. A source without one
    // is dropped.
    [[nodiscard]] std::expected<CommandReport, std::string> resume(
        const Suspension&, std::span<const std::optional<EntityTarget>> born, const CommandSource& source,
        contracts::CommandQueue& queue) const;
    // Stores the result of a call that the interpreter ran.
    [[nodiscard]] std::expected<CommandReport, std::string> deliver(
        const Suspension& receipt, bool success, std::int32_t value, const CommandSource& source,
        contracts::CommandQueue& queue) const;

private:
    struct Index;
    struct Start;
    [[nodiscard]] std::expected<CommandReport, std::string> run(const Start&, const CommandSource&, contracts::CommandQueue&) const;
    std::shared_ptr<const Index> index_;
};

} // namespace circuit::server
