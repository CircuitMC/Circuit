// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/entity/identity.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <cstddef>
#include <expected>
#include <array>
#include <map>
#include <memory>
#include <span>
#include <unordered_map>
#include <string>
#include <string_view>
#include <vector>

// Checkpoint files: the canonical state of an engine between ticks, with the
// identity needed to continue it. Read formats 1 to 78. Write base 53, 54
// or 55. A stored biome palette requires 75 and v15. Its sorted
// keys precede the quart indices in each chunk. Zero keys mean use
// the configured source and one key needs no indices.
// Walking sheep and chickens (78, v15) require the corresponding 71 or 72.
// Avatar travel (77, v15) adds one flag byte, a nonnegative VarInt charge,
// a cooldown byte and optional portal and death positions after foodTimer
// in each avatar. An empty history leaves all earlier encodings unchanged.
// Walking animal descent and injury (76) requires v15 and mobile steering (69).
// Mark animal injury (74, v15 with species activity),
// Nether item contact (73, v15 with 62), chicken and sheep activity (72 and 71, v15 with 58),
// boss bar order (70, v15), mobile cow steering (69, v15 with 63 and 58),
// global boss bars (68, v15), scoreboard (67, v15),
// precise registry block ticks (66, v15),
// item returns (65, v15 with 62), item NoGravity (64, v15),
// cow activity (63, v15 with 58),
// item portal state (62, base 55), feeding state (61, requires 58),
// pending hoppers (60, base 55), command-summoned items (59, base 55),
// stationary animals (58, base 55), sparse sequences (57) and item
// rotations (56) only when present, in this order.
//   "CIRCKPT\0", [u32 78], [u32 77], [u32 76], [u32 75], [u32 74], [u32 73], [u32 72], [u32 71], [u32 70], [u32 69], [u32 68], [u32 67], [u32 66], [u32 65], [u32 64], [u32 63], [u32 62], [u32 61], [u32 60], [u32 59], [u32 58], [u32 57], [u32 56], u32 base, bundle id, rule-set id, block registry id,
//   u64 seed, u64 tick, u64 raw length, u64 compressed length, zlib(body),
//   SHA-256 of all before.
// When present, the scoreboard follows the start time and optional restart
// bit. It stores nonempty definitions, occupied display slots and sparse
// holder positions with table capacity, including explicitly zero scores.
// A nonempty boss bar image follows the optional scoreboard. Store sorted
// identifiers and UUID memberships, names, values, visibility and effects.
// Optional order metadata follows these entries. It stores the table size
// exponent, the entry count and a permutation of the sorted keys, all u8.
// Retained capacity after the last removal needs 70 even without marker 68.
// All independent columns retain their own original format.
// Block states are stored in the block registry's encoding; decoding refuses
// a checkpoint of another registry.
// The body holds columns with palette-packed sections, block entities,
// entities, scheduled ticks, block events, tickets, counters and named extras
// (for example the server's player data). Decoding checks every length and
// the digest; Engine's restoring constructor checks the semantics.
namespace circuit::storage {

struct Checkpoint {
    std::string bundle_id;
    std::string rules_id;
    std::uint64_t seed{};
    gameplay::WorldDump state;
    std::map<std::string, std::vector<std::byte>> extras;
    bool operator==(const Checkpoint&) const = default;
};

struct CheckpointLimits {
    std::size_t max_bytes{std::size_t{1} << 31};
    std::size_t max_raw_bytes{std::size_t{1} << 33};
    // On reopen, require this independently recorded namespace, including
    // when the file claims to be a legacy checkpoint.
    std::optional<entity::Uuid> expected_entity_namespace{};
};

struct CheckpointOptions {
    int compression_level{1}; // zlib level 0-9 (see docs/STORAGE_EVALUATION.md)
};

std::vector<std::byte> encode_checkpoint(const Checkpoint& checkpoint, const CheckpointOptions& options = {});
// The uncompressed body, for measurements.
std::vector<std::byte> checkpoint_body(const Checkpoint& checkpoint);

// A column's sections, bottom to top; null entries are empty.
using SectionBlocks = std::array<gameplay::BlockState, 4096>;
using ColumnSections = std::vector<std::shared_ptr<const SectionBlocks>>;

// Remembers the encoding of sections across checkpoints. A section is
// identified by the shared, immutable object itself, which the cache keeps
// alive; sections that a checkpoint no longer contains are dropped.
class SectionCache {
public:
    SectionCache();
    ~SectionCache();
    SectionCache(const SectionCache&) = delete;
    SectionCache& operator=(const SectionCache&) = delete;
    [[nodiscard]] std::size_t size() const noexcept;
    // Sections dropped by the last encoding. A caller whose sections are
    // shared copy-on-write with a running engine releases them on the engine's
    // thread, between ticks, as with snapshots.
    std::vector<std::shared_ptr<const SectionBlocks>> take_dropped();

private:
    struct Entry;
    std::unordered_map<const SectionBlocks*, Entry> entries_;
    std::vector<std::shared_ptr<const SectionBlocks>> dropped_;
    std::uint64_t round_{};
    friend std::vector<std::byte> encode_checkpoint(const Checkpoint&, std::span<const std::vector<ColumnSections>>,
                                                    const contracts::VersionBundle&, SectionCache*, const CheckpointOptions&);
};

// Encodes a checkpoint whose blocks come from column sections (per level of
// `checkpoint.state.levels`, one entry per column of its `chunks`, whose block
// lists must be empty), as an engine snapshot provides them; each level's
// sections start at its lowest section in `bundle`. The result is
// byte-identical to encoding the equivalent dump. With a cache, unchanged
// sections are not encoded again.
std::vector<std::byte> encode_checkpoint(const Checkpoint& checkpoint, std::span<const std::vector<ColumnSections>> levels,
                                         const contracts::VersionBundle& bundle, SectionCache* cache,
                                         const CheckpointOptions& options = {});
std::expected<Checkpoint, std::string> decode_checkpoint(std::span<const std::byte> bytes, const CheckpointLimits& limits = {});

// Explicitly upgrade one verified format 53 tail snapshot. The caller
// verifies the original manifest and replay base in source, replays the WAL
// under the original rules, and independently commits the tail tick and the
// SHA-256 of the entire resulting file (distinct from the base file hash).
// Supply any players held outside WorldDump. No directory or WAL is changed.
[[nodiscard]] std::expected<Checkpoint, std::string> upgrade_format_53(
    std::span<const std::byte> tail_file, std::string_view expected_tail_sha256, const entity::LegacySource& source,
    const std::optional<entity::CommittedTail>& tail, entity::Uuid world_namespace,
    std::span<const contracts::PlayerKey> reserved_players = {}, const CheckpointLimits& limits = {});

// Lowercase hexadecimal SHA-256.
std::string sha256_hex(std::span<const std::byte> bytes);

} // namespace circuit::storage
