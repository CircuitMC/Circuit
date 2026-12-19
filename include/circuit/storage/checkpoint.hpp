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
// identity needed to continue it. Read formats 1 to 123. Write base 53, 54
// or 55. A stored biome palette requires 75 and v15. Its sorted
// keys precede the quart indices in each chunk. Zero keys mean use
// the configured source and one key needs no indices.
// Fluid targets (123, v15) add a VarInt after the serial of each fluid
// job when any needs its precise source or flowing name. A zero target
// retains the original coarse key. Marker 66 only affects block jobs.
// Creature air (122, v15) requires 58 or 107. When any farm animal
// or endermite has a nondefault value, append a signed 32-bit air supply
// to every such body after the optional name and endermite fields.
// Old records restore 300. Other entities do not carry the extension.
// Endermite traits (121, v15) require 107. A flags byte follows the
// optional name on each endermite. It selects AI and gravity settings,
// persistence, handedness, an optional double follow range bonus, a
// display-only hurt timer and an exceptional signed lifetime.
// Animal names (120, v15) retain a farm animal's or endermite's exact
// custom name component, visibility and forced persistence. Unnamed
// bodies with default flags continue to use the earlier formats.
// Animal traits (119, v15) retain the mobile import profile, persistence,
// handedness, the exact optional follow range modifier, raw angles
// and the two independent AI and gravity profiles.
// Effect records (118, v15) retain frozen farm animal attributes,
// a pending poison expiry or an over-limit hit on livestock or a mite.
// Animal attacker records (117, v15) append flags and the selected
// UUID and timestamp fields to every farm animal and endermite.
// A restored animation (116, v15) appends one byte to each farm
// animal. It cannot overlap a native protected injury.
// Creature fire (115, v15) adds a two-byte counter after player
// credit for a long burn or fire on an uninjured farm animal.
// Markers 92 and 109 retain the old short clocks.
// Player kill credit (114, v15) adds one byte per farm animal and
// endermite only if some live body has 1 to 100 ticks remaining.
// Inhabited time (113, v15) adds a nonnegative VarLong after each
// chunk's reload clocks only when some chunk has a nonzero value.
// Splash effects (112, v15) follow the other entity fields for
// endermites and uninjured livestock. Injured livestock keep their
// original effect slot. A potion in flight is independent.
// Player splash potions (111) require base 55 and v15. After the
// saved stream, keep flags, owner UUID, yaw, pitch and the full
// single-item stack, even for a bottle without custom components.
// Farm animal variants (110) require 58 on 1.21.8 and v15. Born
// chickens keep their original marker 102 representation.
// Endermite activity (109) requires 107. Each such entity in the
// marked level or column adds a target, last impact, pursuit clocks and arrow fire.
// Nonempty command storage (108, v15) follows global boss bars in
// the world header. Each sorted id has one nameless NBT compound.
// Endermites (107, v15) require 55. The lifetime, body and head
// angles and injury history belong to the entity's column.
// Offline player pearls (106, v15) add a list after each avatar
// record in the world header only. UUIDs remain occupied.
// Player pearls in a level (105, v15) require 55. The throw has
// the same layout as a bottle plus one byte for ticket renewal.
// Player experience bottles (104, v15) require 55. Each seeded
// stream precedes flags, owner UUID, yaw and pitch as for eggs.
// The optional stack holds one bottle with custom components.
// Off-world eggs and active chicken offspring (103, v15) require
// 101 or 72. The host is the enclosing level. No extra payload.
// Chicken variants (102, v15) require 72. End each chicken record
// with a variant (low two bits) and hatch flag (bit 2). Hatchlings
// without a walking profile append the launch yaw.
// Player eggs (101, v15) require 55. Each egg RNG precedes flags,
// an owner UUID, yaw and pitch. Bit 0 records leaving the owner.
// Bit 1 adds a stack for custom or colored eggs.
// Snowball contact (100, v15) requires 58. End each animal record
// with 0 for absence or one plus the remaining contact time (0..10).
// A residual zero requires a fixed animal with a nonzero impulse.
// Player snowballs (99, v15) require 55. After each snowball RNG,
// flags select an owner UUID and yaw/pitch (bit 0), separation from
// its owner (bit 1) and a one-item stack with components (bit 2).
// Wool color (98, v15) requires 58. One byte per sheep after the
// optional sheared flag, only for bodies with a nonwhite sheep.
// Fractional animal health (97, v15) requires 58 and 85 or 91. At
// the end of each animal record one byte selects the optional f32
// remaining health (bit 0) and previous hit (bit 1), in that order.
// Item recipients (96, v15) append an optional pickup UUID to
// each item after its portal state. A missing recipient is public.
// Animal effects (95, v15) append a recovery flag and an effect
// list to each animal. Recovery requires a landing (85) or arrow damage (91).
// Fixed animal wounds (94, v15) require markers 58 and 91. After
// activity, store the injury triplet, arrow loss, and optional fire
// clock for stationary and controlled animals without a landing flag.
// Arrow ammunition (93, v15) requires marker 90. Bit 4 of the shot
// flags appends a one-count item stack after the enchantment levels.
// Arrow fire (92, v15) appends a remaining turn count, 0 to 100,
// after any marker 91 byte of each animal injury record.
// Arrow injuries (91, v15) append an unsigned loss byte to each
// active injury record after any marker 85 landing flag.
// The shot itself may already be gone.
// Player arrows (90, v15) add an origin flag byte after the per-entity
// random state. A nonzero flag precedes the shooter, shake, angles and
// enchantment levels. Adventure and default mode use 88 and 89.
// Configured passive spawners and their spawned adults use 87. The
// marker is local to each column and independent of ambient groups.
// Natural adult origins use 86 and the corresponding walking
// layout. The origin field retains its original byte width.
// A landing injury uses 85 and the species injury layout. In a marked
// record append a source boolean to each non-chicken injury triplet.
// Player sleep uses 84 and the avatar travel layout (77).
// A grazing clock requires 83 and 71. Each marked snapshot or column
// stores a remaining-turn byte per sheep after its optional coat byte.
// A sheared adult white sheep requires 82 and 58. Each marked snapshot
// or column stores a boolean after the timer fields of each sheep.
// An avatar with a personal respawn point requires 81 and 77. Bit 32 of
// the travel flags selects dimension, position, angle and forced state
// after the other travel fields. Other avatars carry no extra bytes.
// A walker tracking held food or waiting to resume requires 80 and its own species marker.
// Unsaddled pigs (79, v15) require marker 58 and the Overworld.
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
//   "CIRCKPT\0", [u32 96], [u32 95], [u32 94], [u32 93], [u32 92], [u32 91], [u32 90], [u32 89], [u32 88], [u32 87], [u32 86], [u32 85], [u32 84], [u32 83], [u32 82], [u32 81], [u32 80], [u32 79], [u32 78], [u32 77], [u32 76], [u32 75], [u32 74], [u32 73], [u32 72], [u32 71], [u32 70], [u32 69], [u32 68], [u32 67], [u32 66], [u32 65], [u32 64], [u32 63], [u32 62], [u32 61], [u32 60], [u32 59], [u32 58], [u32 57], [u32 56], u32 base, bundle id, rule-set id, block registry id,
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
