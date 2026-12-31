// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/replay.hpp>
#include <circuit/gameplay/flat.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <circuit/gameplay/structure_program.hpp>
#include <functional>
#include <circuit/storage/checkpoint.hpp>
#include <circuit/storage/filesystem.hpp>
#include <future>
#include <mutex>
#include <optional>
#include <set>

// A world on disk: checkpoints plus a write-ahead log of the inputs admitted
// after them.
//
//   manifest                  current state, replaced atomically
//   ckpt-<tick>-<gen>.bin     single-file checkpoint (manifest version 1)
//   gen-<tick>-<gen>.bin      world header and column index (version 2)
//   col-<sha256>.bin          immutable tagged column payload
//   wal-<tick>-<gen>.log      inputs of the ticks after <tick>
//
// Every checkpoint has a new generation number, so files the durable
// manifest refers to are never rewritten. The manifest names the current
// checkpoint, the previous one (a fallback if the current one cannot be
// read) and the log segments that follow the previous one. A checkpoint
// becomes current only when the manifest that names it is durable, so a
// crash at any point leaves either the old or the new state. Each log record
// carries its length and CRC-32; recovery replays complete records, discards
// a torn tail and fails on a record whose checksum is valid but whose
// content is not. Power loss can also leave unsynced sectors of the log
// reading as zeros, in any order. Recovery ends the history there, unless
// the records behind them show that the damaged data was already synced:
// that is corruption, and recovery fails without changing a file. Files from which recovery discarded data are renamed to
// damaged-<name> instead of being removed once no manifest needs them.
//
//   session.lock              exclusive ownership (see `acquire`)
//
// One WorldDirectory object at a time, in one process, owns a directory: it
// takes the lock before it reads or writes any world file and keeps it until
// it is destroyed. A second owner is refused before it touches the world.
namespace circuit::storage {

enum class WalMode { ordinary, prefixes };

// Optional write policy for a deterministic overworld. A single stone
// floor, bottom-up layers and a start platform are mutually exclusive.
// No selected feature denotes an empty overworld.
// Recovery is independent of the write policy. A saved spatial column
// also requires a terrain loader for the original pack and seed.
// A spatial profile may supply separate Nether and End fields. Exact
// secondary matches can retain residents and fluid updates in the
// checkpoint header, each charged to its own dimension and column.
struct FlatColumns {
    std::optional<std::int32_t> floor_y{};
    gameplay::FlatLayers layers{};
    // Exclusive with a stone floor and nonempty flat layers.
    bool void_start_platform{};
    // Periodic decoration requires a layer stack topped with dirt.
    std::optional<gameplay::FlatTree> tree{};
    // A spatial field is exclusive with every other terrain source.
    gameplay::Terrain::Handle terrain{};
    // Only an explicit flat layer profile can omit structures. Absence
    // retains ordinary column payloads and all attached structure NBT.
    gameplay::StructureProgram::Handle structures{};
    bool operator==(const FlatColumns&) const = default;
};

// Called synchronously only for a generation that needs spatial
// reconstruction. The header precedes the column data. It carries the
// bundle, seed and extras, but is not a complete, usable world yet.
using TerrainLoader = std::function<std::expected<gameplay::Terrain::Handle, std::string>(const Checkpoint&)>;

using StructureLoader =
    std::function<std::expected<gameplay::StructureProgram::Handle, std::string>(const Checkpoint&)>;

struct Recovery {
    Checkpoint checkpoint;
    std::vector<contracts::TickInput> inputs; // ticks after the checkpoint, in order
    // Where the acknowledged prefixes of the last input end: how many of its
    // commands each record of that tick but the last one completes, in
    // order. Empty when one record holds the whole tick.
    std::vector<std::size_t> prefixes;
    std::vector<std::string> notes;           // fallbacks used and data discarded
};

// A checkpoint whose log segment has started but whose data is not written yet.
struct PendingCheckpoint {
    std::uint64_t tick{}, generation{};
    std::string name, segment;
    std::string base_checkpoint, base_sha; // the checkpoint that was current when it began
};

class WorldDirectory {
public:
    // Persistent rules require the namespace obtained independently of
    // this directory. Legacy rules may only open pre-identity histories.
    WorldDirectory(Filesystem& fs, Path root, std::string bundle_id, std::string rules_id,
                   std::optional<entity::Uuid> expected_namespace = {}, WalMode mode = WalMode::ordinary);

    // Takes ownership of the directory, creating it if needed. The other
    // operations take it first themselves; calling this first only reports a
    // refusal earlier. Fails while another object or process owns it.
    Status acquire();
    [[nodiscard]] bool owned() const noexcept { return lock_ != nullptr; }

    // The latest durable state; nullopt for a world that was never saved.
    // An unreadable checkpoint may fall back to the previous one. All log
    // segments from the chosen checkpoint must be readable and consecutive.
    // After recovery, checkpoint the replayed state before appending.
    // Prefix mode permits reading v14 histories with prefixes. Until
    // checkpoint_with_prefix succeeds, ordinary v14 logs remain at 18.
    // After that transition the manifest requires version 19. Each
    // segment binds its world, generation, base tick and prior logged
    // admission. Zero denotes an unknown predecessor at activation.
    // `sync_interval`, when not zero, states that the writer of the log
    // synced every tick divisible by it. Lost sectors before such a tick are
    // then recognized as corruption if a later record exists.
    // `refused`, when not empty, says why the engine did not accept the
    // state of the current checkpoint. It then counts as unreadable.
    std::expected<std::optional<Recovery>, std::string> recover(const TerrainLoader& terrain = {},
                                                                std::uint64_t sync_interval = 0,
                                                                const StructureLoader& structures = {},
                                                                std::string_view refused = {});

    // After recover() and before saving: withdraw the last recovered input
    // because the simulation cannot execute it. `base` is the state before
    // it. The history then ends at tick `end`: base.state.time, or one more
    // if the caller applied one of its Recovery::prefixes.
    // Durably keeps rejected-<tick>-<gen>.bin (a single-file checkpoint of
    // `base`), .log (a segment with the whole input) and .txt (`reason`)
    // before it changes this object, and never touches the live files.
    Status set_aside(const Checkpoint& base, const contracts::TickInput& input, std::uint64_t end, std::string_view reason);

    // A one-way switch on a recovered, exclusively held format 53 working
    // copy. The caller keeps the original backup and independently commits
    // to the replayed tail and the encoded v13 target before switching.
    // After an ambiguous failure, close this owner and inspect the durable
    // manifest. Reopen a published target under v13 with the pinned namespace.
    struct Upgrade {
        entity::LegacySource source;
        entity::CommittedTail tail;
        entity::Uuid world_namespace;
        std::string replayed_sha256, target_sha256;
    };
    Status publish_identity(const Upgrade& proof, std::span<const std::byte> replayed,
                            std::span<const contracts::PlayerKey> reserved_players = {});

    // Optional hint for an active column log. Stage only immutable column
    // files from a snapshot at the last logged tick. At most one hint per
    // save or recovery. An error here never replaces the actual save.
    // The POSIX backend can stage files while the owner appends to its WAL.
    // Other backends run synchronously under the directory mutex.
    Status prepare_columns(Checkpoint checkpoint, std::optional<FlatColumns> flat = {});

    // Save a consistent generation of immutable columns, a world header
    // and its next log segment. After replaying a v1 directory, this
    // switches to v2 in place without changing the rule set or the WAL.
    // The old checkpoint remains available for one generation as fallback.
    // Report any earlier preparation error separately. The return value
    // describes the actual save, which always uses this checkpoint.
    // A flat policy can omit exact terrain matches from the external
    // column set. Omission preserves the original column clocks and
    // saved work queues, including a queue that has already drained.
    Status checkpoint_columns(Checkpoint checkpoint, std::string* preparation_error = nullptr,
                              std::optional<FlatColumns> flat = {});

    // Promote an active v14 column history once. Save the completed
    // state at T and a nonempty input prefix for T+1 atomically. Only
    // acknowledge the input after both publication and execution succeed.
    Status checkpoint_with_prefix(Checkpoint checkpoint, const contracts::TickInput& first,
                                  std::string* preparation_error = nullptr, std::optional<FlatColumns> flat = {});

    // Format of the selected history, including after recover(). As with
    // last_tick(), call recover() after an ambiguous publication error.
    [[nodiscard]] bool uses_prefix_wal() noexcept {
        std::lock_guard lock(mutex_);
        return manifest_ && manifest_->prefix_from.has_value();
    }

    // After each logged tick, supply the complete persistence column set
    // (including deletions) from Engine::persistence(). If tracking is
    // absent or a tick was missed, the next save compares all content.
    void mark_dirty(std::uint64_t tick, std::span<const contracts::ChunkKey> columns);

    // Include changes made only to the next checkpoint's snapshot.
    // Supplements mark_dirty() without consuming a tick or changing the log.
    void mark_projected(std::span<const contracts::ChunkKey> columns);

    // Single-file interface (v1 only).
    // Writes `checkpoint` durably, makes it current and starts a new log
    // segment. The checkpoint must match the directory's bundle and rules and,
    // once the world has history, be taken at the last checkpointed or logged
    // tick. While logging is stopped (after recovery or a failed append), it
    // may also be taken at an earlier tick, not before the current
    // checkpoint: the inputs logged after it are then abandoned. After a
    // failure while replacing the manifest, call recover().
    Status checkpoint(const Checkpoint& checkpoint);

    // The same in two phases, so that the data can be written while logging
    // goes on. begin_checkpoint, on the thread that logs, ends the current
    // segment, starts the one for the ticks after `tick` and makes the
    // manifest list it; appends go to the new segment from then on.
    // finish_checkpoint, on any thread, writes the encoded checkpoint of the
    // state at `tick` and makes it current. One checkpoint at a time; if
    // finishing fails before the manifest switch, the next begin starts over.
    std::expected<PendingCheckpoint, std::string> begin_checkpoint(std::uint64_t tick);
    Status finish_checkpoint(const PendingCheckpoint& pending, std::span<const std::byte> encoded);

    // Requires an explicitly enabled player column log. Durably append a
    // nonempty prefix without advancing last_tick(). A subsequent append
    // supplies just the remaining tail (possibly empty) of the same tick.
    // On interruption, recover() closes the complete prefixes once as a
    // normal tick and reports this in notes. Save before resuming.
    Status append_prefix(const contracts::TickInput& input);

    // Appends one tick's input to the current segment. Ticks must follow the
    // last checkpoint or record without gaps. With `sync` the record is
    // durable when this returns. Rejected inputs leave the tick available
    // for retry. A failed sync ends logging to the segment, here and when a
    // checkpoint syncs it: the next sync of the same file could succeed
    // without the lost data. In prefix mode, append failures with uncertain effects
    // require recovery before any new save. In ordinary mode the next
    // checkpoint can resume logging after an I/O error.
    Status append(const contracts::TickInput& input, bool sync);

    [[nodiscard]] bool logging() noexcept {
        std::lock_guard lock(mutex_);
        return !segment_.empty();
    }
    [[nodiscard]] std::uint64_t last_tick() noexcept {
        std::lock_guard lock(mutex_);
        return last_tick_;
    }

    [[nodiscard]] const Path& root() const noexcept { return root_; }

    // The bundle and rule-set ids a world directory was saved under; nullopt
    // when it holds no world.
    struct Identity {
        std::string bundle_id, rules_id;
    };
    static std::expected<std::optional<Identity>, std::string> identity(const Filesystem& fs, const Path& root);

private:
    struct Manifest {
        std::string checkpoint, checkpoint_sha;
        std::string previous, previous_sha;
        std::vector<std::string> segments;
        std::optional<std::uint64_t> prefix_from{};
        bool has_activation{};
    };
    std::expected<std::optional<Recovery>, std::string> recover_locked(const TerrainLoader& terrain = {},
                                                                   std::uint64_t sync_interval = 0,
                                                                   const StructureLoader& structures = {},
                                                                   std::string_view refused = {});
    Status sync_segment();
    std::string finish_preparation();
    Status write_manifest(const Manifest& m);
    std::expected<std::optional<Manifest>, std::string> read_manifest() const;
    std::expected<Checkpoint, std::string> load(const std::string& name, const std::string& sha, bool& unsupported,
                                                std::map<contracts::ChunkKey, std::string>& columns,
                                                std::set<std::string>& damaged, const TerrainLoader& terrain,
                                                const StructureLoader& structures) const;
    struct Progress {
        // Generation zero means no version 19 segment has been entered.
        std::uint64_t admission{}, ordinal{}, base{}, generation{};
        std::size_t commands{}, bytes{};
        contracts::ReplayLimits remaining() const;
        Status consume(const contracts::TickInput&, std::size_t encoded_size, bool prefix);
    };
    enum class SegmentKind { ordinary, activation, framed };
    Status save_columns(Checkpoint, const contracts::TickInput* first, std::string* preparation_error,
                        std::optional<FlatColumns> flat);
    Status encode_record(const contracts::TickInput&, bool prefix, bool framed, Progress&,
                         std::vector<std::byte>& out) const;
    Status append_record(const contracts::TickInput& input, bool sync, bool prefix);
    // Read complete records after `tick` and advance it. Report torn tails in
    // notes. Only the last segment can show that a torn tail was synced: a
    // later one has to continue from the tick reached.
    Status read_segment(const std::string& name, std::uint64_t& tick, Recovery& out, std::set<std::string>& damaged,
                        SegmentKind kind, Progress& progress, bool last, std::uint64_t sync_interval) const;
    void remove_unreferenced(const Manifest& m, std::set<std::string> keep = {});

    Filesystem& fs_;
    Path root_;
    std::string bundle_id_, rules_id_;
    const std::optional<entity::Uuid> expected_namespace_;
    const WalMode mode_;
    Progress progress_;
    std::optional<Manifest> manifest_;
    bool column_layout_{}; // even after a fallback to the imported v1 snapshot
    std::map<contracts::ChunkKey, std::string> columns_; // external files in the last recovered or written index
    std::optional<FlatColumns> last_flat_;
    std::set<contracts::ChunkKey> dirty_;
    std::optional<std::uint64_t> tracked_through_;
    std::string segment_;          // current log segment; empty while appending is not possible
    std::uint64_t last_tick_{};    // last tick checkpointed or logged
    std::uint64_t generation_{};   // highest generation the manifest refers to
    bool broken_{false};           // failed recovery or manifest switch: history is unknown
    bool pending_{false};          // a checkpoint has begun and not finished
    std::mutex mutex_;             // the state above; file writes of finish_checkpoint run outside it
    std::set<std::string> damaged_; // files recovery found damaged, kept as damaged-<name> once unreferenced
    std::unique_ptr<FileLock> lock_; // ownership, from the first operation until destruction
    // Destroyed before lock_. The last future from launch::async joins
    // the worker, which owns all inputs except the external filesystem.
    std::future<Status> preparation_;
};

inline constexpr std::string_view lock_file_name = "session.lock";
std::string checkpoint_name(std::uint64_t tick, std::uint64_t generation);
std::string segment_name(std::uint64_t tick, std::uint64_t generation);

} // namespace circuit::storage
