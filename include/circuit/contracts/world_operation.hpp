// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/bound_actor.hpp>
#include <circuit/contracts/ids.hpp>
#include <circuit/contracts/saved_attributes.hpp>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

// Replay tag 303, and tag 326 for set_attribute: a deferred command leaf whose payload starts with one of
// these ids. This is the only list of them. A new operation takes the next
// free id. Ids are never reused or renumbered, and a reader rejects any id
// that is not listed here. A record holds the request, never its outcome:
// copied blocks and random draws are recomputed when the log is replayed.
namespace circuit::contracts {

enum class WorldOperationId : std::uint8_t {
    edit_tags = 1,
    ride = 2,
    damage = 3,
    enchant = 4,
    clone = 5,
    fill_biome = 6,
    spread_players = 7,
    random = 8,
    schedule = 9,
    clear_schedule = 10,
    move_actors = 11,
    fill_blocks = 12,
    run_command = 13,
    summon_data = 14,
    set_actor_item = 15,
    set_attribute = 16,
    // 17 belongs to an operation that this list does not have yet.
    difficulty_lock = 18,
    edit_entity = 19,
};

// The limits apply when the command is admitted. The log and the checkpoint
// use the same constants, so an admitted request can always be read back.
inline constexpr std::size_t max_operation_actors = 4096;
inline constexpr std::size_t max_operation_name = 256;
inline constexpr std::size_t max_operation_tag = 65535;
inline constexpr std::size_t max_scheduled_functions = 4096;
inline constexpr std::size_t max_operation_command = 65535;
inline constexpr std::size_t max_summon_data = 65535; // also of an edit
inline constexpr std::size_t max_removed_fields = 256;
inline constexpr std::size_t max_running_commands = 256; // in one tick
inline constexpr std::size_t max_biome_filters = 256;
inline constexpr std::size_t max_state_filter_bytes = 4096;

struct EditTags {
    bool remove{};
    std::string name;
    std::vector<BoundActor> targets;
    bool operator==(const EditTags&) const = default;
};

// Without a vehicle the rider dismounts.
struct RideAction {
    BoundActor rider;
    std::optional<BoundActor> vehicle{};
    bool operator==(const RideAction&) const = default;
};

struct DamageAction {
    BoundActor target;
    float amount{};
    std::string type;
    std::optional<Vec3> at{};
    std::optional<BoundActor> direct{}, cause{};
    bool operator==(const DamageAction&) const = default;
};

struct EnchantAction {
    std::string enchantment;
    std::int32_t level{1};
    std::vector<BoundActor> targets;
    bool operator==(const EnchantAction&) const = default;
};

// One bit per registry state. Tags and property tests are resolved before
// admission, so the size does not depend on how the filter was written.
// The last byte is never zero: every set has one representation.
struct StateFilter {
    std::vector<std::byte> bits;
    [[nodiscard]] bool contains(std::uint32_t state) const noexcept {
        const auto at = state / 8;
        return at < bits.size() && (std::to_integer<unsigned>(bits[at]) >> (state % 8) & 1);
    }
    [[nodiscard]] bool valid() const noexcept {
        return bits.size() <= max_state_filter_bytes && (bits.empty() || bits.back() != std::byte{});
    }
    [[nodiscard]] static std::optional<StateFilter> of(std::span<const std::uint32_t> states);
    bool operator==(const StateFilter&) const = default;
};

struct CloneAction {
    enum class Mask : std::uint8_t { replace, masked, filtered };
    enum class Mode : std::uint8_t { normal, force, move };
    DimensionId source{}, target{};
    BlockPos first, last, to;
    Mask mask{};
    Mode mode{};
    bool strict{};
    StateFilter filter{};
    bool operator==(const CloneAction&) const = default;
};

struct FillBiome {
    BlockPos first, last;
    std::string biome;
    bool filtered{};
    std::vector<std::string> filter{}; // empty and filtered: matches nothing
    bool operator==(const FillBiome&) const = default;
};

struct SpreadPlayers {
    float x{}, z{}, distance{}, range{};
    std::optional<std::int32_t> below{};
    bool teams{};
    std::vector<BoundActor> targets;
    bool operator==(const SpreadPlayers&) const = default;
};

struct RandomAction {
    enum class Kind : std::uint8_t { value, roll, reset, reset_all };
    Kind kind{};
    std::int32_t first{}, last{};
    std::string sequence{}; // empty: the level's own stream
    struct Seed {
        std::int32_t salt{};
        bool world_seed{true}, sequence_id{true};
        bool operator==(const Seed&) const = default;
    };
    std::optional<Seed> seed{};
    bool operator==(const RandomAction&) const = default;
};

struct ScheduleFunction {
    std::string id;
    bool tag{};
    std::int32_t delay{};
    bool append{};
    bool operator==(const ScheduleFunction&) const = default;
};

struct ClearSchedule {
    std::string id;
    bool tag{};
    bool operator==(const ClearSchedule&) const = default;
};

// Moves or turns entities that are not players; those have PlayerTransport.
// All of them go to one place. Each has its own angles, because it may face
// a point. Without angles an entity keeps the way it looks.
struct MoveActors {
    std::optional<Vec3> to{};
    struct Look {
        float yaw{}, pitch{};
        bool operator==(const Look&) const = default;
    };
    std::vector<BoundActor> targets;
    std::vector<Look> looks{}; // empty, or one per target
    std::optional<DimensionId> level{}; // of `to`, when the targets leave theirs
    bool operator==(const MoveActors&) const = default;
};

// `fill` with a mode or filter, and `setblock` with one. The plain forms and
// those with block data are the placement itself.
struct FillBlocks {
    enum class Mode : std::uint8_t { replace, keep, destroy, hollow, outline };
    BlockPos first, last;
    std::uint32_t state{}; // BlockState::raw
    Mode mode{};
    bool single{}; // setblock
    bool strict{};
    bool filtered{};
    StateFilter filter{};
    bool operator==(const FillBlocks&) const = default;
};

// A player's command whose later parts depend on what the earlier ones
// change. The command interpreter runs it line by line, after the other
// commands of the tick, with the player as its source.
struct RunCommand {
    std::string text;
    PlayerKey player{};
    bool operator==(const RunCommand&) const = default;
};

// `summon` with data, or of a kind without a rule for its plain form. `data`
// is the tag as it was typed, as a nameless network tag. Bodies are built
// from it when the operation runs.
struct SummonData {
    std::string kind; // with a namespace
    Vec3 at;
    std::string data;
    bool operator==(const SummonData&) const = default;
};

// `item replace` on entities that are not players. The slot has the number
// that the command's reply shows.
struct SetActorItem {
    std::vector<BoundActor> targets;
    std::uint16_t slot{};
    ItemStack stack{};
    bool operator==(const SetActorItem&) const = default;
};

// The writes of `/attribute`. Only `base_set` and `modifier_add` have an
// amount, and only the modifier's two name one, by its whole resource id.
struct SetAttribute {
    enum class Write : std::uint8_t { base_set, base_reset, modifier_add, modifier_remove };
    BoundActor target;
    AttributeKey attribute{};
    Write write{};
    double amount{};
    std::string modifier{};
    AttributeOperation operation{};
    bool operator==(const SetAttribute&) const = default;
};

// The lock that an operator puts on the difficulty of the world. It binds the
// menu of the clients, never the command.
struct DifficultyLock {
    bool locked{};
    bool operator==(const DifficultyLock&) const = default;
};

// `data merge|modify|remove entity` on an entity that is not a player. It holds the fields of the saved form that the edit
// changed, as a nameless network tag, and the names of those that it removed. The body is built from them when the operation runs.
struct EditEntity {
    BoundActor target;
    std::string fields;
    std::vector<std::string> removed{};
    std::int32_t value{1}; // the result of the command: how many places the edit changed
    bool operator==(const EditEntity&) const = default;
};

// In the order of operation_ids below.
using WorldOperation = std::variant<EditTags, RideAction, DamageAction, EnchantAction, CloneAction, FillBiome,
                                    SpreadPlayers, RandomAction, ScheduleFunction, ClearSchedule, MoveActors, FillBlocks, RunCommand, SummonData, SetActorItem, SetAttribute,
                                    DifficultyLock, EditEntity>;

// Ids between these belong to operations of other branches or are free.
inline constexpr WorldOperationId operation_ids[]{
    WorldOperationId::edit_tags, WorldOperationId::ride, WorldOperationId::damage, WorldOperationId::enchant,
    WorldOperationId::clone, WorldOperationId::fill_biome, WorldOperationId::spread_players, WorldOperationId::random,
    WorldOperationId::schedule, WorldOperationId::clear_schedule, WorldOperationId::move_actors, WorldOperationId::fill_blocks,
    WorldOperationId::run_command, WorldOperationId::summon_data, WorldOperationId::set_actor_item, WorldOperationId::set_attribute,
    WorldOperationId::difficulty_lock, WorldOperationId::edit_entity};
static_assert(std::variant_size_v<WorldOperation> == std::size(operation_ids));

[[nodiscard]] constexpr WorldOperationId operation_id(const WorldOperation& op) noexcept { return operation_ids[op.index()]; }

[[nodiscard]] bool valid_operation(const WorldOperation&) noexcept;
// Actors named by the operation, at least one. They share the tick's budget.
[[nodiscard]] std::size_t operation_work(const WorldOperation&) noexcept;

// The id byte and its payload, little endian. The reader accepts only valid
// operations and reports how much of the input it used.
void write_operation(std::vector<std::byte>& out, const WorldOperation&);
[[nodiscard]] std::optional<WorldOperation> read_operation(std::span<const std::byte> in, std::size_t& used);
} // namespace circuit::contracts
