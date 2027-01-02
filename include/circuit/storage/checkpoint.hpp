// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/entity/identity.hpp>
#include <circuit/gameplay/column_blocks.hpp>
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
// identity needed to continue it. Read formats 1 to 186, 188 to 209, 219 and 221.
// A stored RootVehicle (219, v15) follows the optional avatar. A private
// entity list contains the boat with its seat map, then at most one animal.
// Local IDs 1 and 2 are replaced on admission. UUIDs remain reserved.
// Active merchant sessions (221, v15) follow player statistics. VarLong
// zero means closed. A target id is followed by the selected offer byte
// followed by the signed reputation at open and two payment stacks.
// Write base 53, 54
// or 55. A stored biome palette requires 75 and v15. Its sorted
// keys precede the quart indices in each chunk. Zero keys mean use
// the configured source and one key needs no indices.
// Player profiles (164, v15) follow knowledge in the world header.
// A per-player flag byte selects score, warning tracker, creative flight,
// Nether entry, cold motion and the versioned attacker references.
// Knowledge (163, v15) adds a length-prefixed player journal after
// the crafting indices. Zero length selects default settings and no entries.
// Decorated pots (162) store one inventory slot and four item identifiers
// in back, left, right and front order. Earlier opaque records stay opaque.
// Campfires (165, v15) keep the four slot clocks independently of
// their contents, including elapsed times after ejection.
// Structures (171, v15) retain complete column indexes and level-local
// unfinished columns with generation status and unresolved references.
// End crystals (174, v15) retain orientation, optional beam destination,
// base plate visibility and invulnerability.
// Endermen (173, v15) retain the carried block, anger and the two
// independent gaze and pursuit clocks. Other mobile records are unchanged.
// End gateways (181, v15) carry their exit, precision, age and pulse
// cooldown. Earlier opaque block entities retain their original form.
// Gateway visitors (182, v15) carry a pending source or a remaining cooldown.
// Boat hulls (208) carry the fittings, name, damage and cargo. Rides
// (209) retain passenger seats, paddle timing and each rider's vehicle.
// Lingering bottles (204, v15) extend the splash flags with bit 6.
// Lingering clouds (205) add a discriminator to each cloud and retain
// the potion, owner, particle color and up to four contact deadlines.
// Wind charges (200, v15) share owner, bearing and launch fields
// with directional shots. They do not use marker 183 or carry items.
// Breezes (199, v15) retain their jump destination and finite memory
// clocks, including the distinction between TTL zero and no memory.
// Zombie villagers (197, v15) extend the undead payload with saved
// profession, offers, gossip and curing state, with attacker data in 117.
// Villagers (196, v15) add inventory, sites, timers and the trade ledger.
// Ominous item spawners (198, v15) have a fixed release age, a stack,
// rotation, flags and tags. The common entity clock records elapsed time.
// A creature-owned splash potion (195, v15) requires the usual splash
// layout. Bit 5 distinguishes its UUID from a player key.
// Cats (194) retain owner, growth and courtship. Witches (193) retain
// raid eligibility, drink and throw state. Both require v15.
// Login names (192, v15, with 164) bind command selectors to the
// names in effect at the saved tick. They are not login credentials.
// Trial spawners (190) and vaults (191) preserve v15 configuration,
// player sets, outstanding entities or stacks and independent deadlines.
// Conduits (189, v15) keep an optional target UUID, the activation
// edge and the game time threshold for the next short ambient sound.
// Command blocks (188, v15) include an opt-in host flag and sparse
// command memories. Earlier checkpoints have execution disabled.
// Minecart devices (186, v15) require 177. Codes 5 and 6 retain
// furnace fuel, horizontal push and visible fire, or fuse and power.
// Ghasts (185) retain explosion power, signed charge and steering.
// Blazes (184) retain the current volley and vertical aim. Both require v15.
// Directional fireballs and dragon breath (183, v15) select typed
// flight histories and a cloud mode byte. Creeper-only columns retain 148.
// Dragons (180, v15) retain their phase, damage timers, steering and
// sampled tail. The global End fight (179, v15) stores its own portal,
// dragon UUID, ordered gateway draw pool and ritual cursor.
// Catalysts (178, v15) retain the ordered cursor list, including the
// difference between an unknown and an empty set of growth faces.
// Minecarts (177, v15) carry a variant, activation state, damage,
// optional display text and either fixed inventory slots or a cage.
// Wardens (176, v15) preserve action timing, the selected vibration,
// an optional disturbance and UUID-ordered suspicion scores.
// Shriekers (175, v15) preserve the warning and optional in-flight
// tendril signal. The shared warning tracker stays in player profiles.
// Sensors (172, v15) retain the most recent frequency and one selected
// or travelling event. The block state and block tick own the pulse.
// Active player strides also use 172, outside the earlier motion flags.
// Signs (170, v15) preserve both plain text faces, dye and glow state,
// wax and the active editor. Empty or opaque legacy signs use no marker.
// Husks and wither skeletons (169, v15) reuse the health, equipment,
// and activity fields of their undead family. Only husks convert in water.
// Player statistics (167, v15) wrap the world header only when a
// player has entries. Explicit zeroes survive both storage paths.
// Slimes and magma cubes (166, v15) share ground movement and damage
// records. Size, prior landing, jump and turn delays remain independent.
// Iron golems (161) and silverfish (160) are independent v15 records.
// Both keep the target UUID and the common ground movement and hit clocks.
// Golems also retain their origin and anger. Silverfish keep the delay
// before calling other silverfish out of nearby infested blocks.
// Named tables (168, v15) extend deferred loot (159). Discriminator
// two carries a signed seed and an identifier on a chest or barrel.
// Deferred loot (159, v15) appends the table discriminator to each chest.
// A sealed spawn bonus chest also stores its signed loot seed. Zero draws
// from the table's own sequence at the first use.
// Ground roaming (158, v15) retains an active land destination, the local
// start tick and a cached heading. Real entity unloads clear this goal.
// Jukeboxes (157, v15) add a typed one-slot inventory and a signed
// playback cursor. Stopped records stay in their jukebox.
// Item throwers (156, v15) add an optional origin UUID after the
// independent pickup restriction for every item entity.
// Spiders (155, v15) keep distinct kinds and climbing state with the
// current target, path delays, hit protection and contact clocks.
// Markers 112, 117, 120 and 134 hold effects, attacker, name and tags.
// Section order (154, v15) stores a 64-bit arrival rank per player
// presence and undead mob. Zero ranks need no marker on their own.
// Body and saddle slots (153, v15) are separate from inventory menus
// and are available only in protocol 772.
// Mob spawners (152, v15) require marker 87. Their single target
// occupies the existing unsigned cage byte. Codes 5 through 16 never
// enter an unmarked record. Passive-only snapshots retain their bytes.
// Undead traits (151, v15) preserve silence, glow and immunity plus
// names on zombies, drowned and archers. Piglin names stay on 120.
// Undead effects (150, v15) preserve live layers on zombies,
// drowned and skeletons. Zombified piglins still use marker 112.
// Fishing lines (149, v15) retain their owner, attachment, rod bonuses
// and bite timers while replaying an in-progress session.
// Creeper clouds (148, v15) store their own age, exact radius, original
// effects and the expiry of each unexpired application.
// Creepers (147, v15) keep the configured fuse, progress and
// direction, ignition and power independently. Markers 112, 117,
// 120 and 134 also carry their effects, attacker, name and tags.
// Attached rockets (146, v15) extend 128 with the link to their
// owner's avatar. A landed player can still carry a live rocket.
// Gliding (145, v15) extends 132 with a wear clock and server motion.
// Fish activity (144) extends 142 only while navigation, a school
// link or its search timer is active. Each fish has a presence flag.
// Marker 143 (v15) opts the world into water ambient spawning.
// Fish (142, v15) own their pose, health and environmental clocks.
// The species selects the variant or inflation fields. Names and
// active potion levels use independent markers 120 and 112.
// Zombified piglins (141, v15) carry the common undead profile,
// a player's persistent anger target and the alert and sound delays.
// Converted names and timed effects retain their independent markers.
// Lightning (140, v15) preserves the active discharge and remaining
// flashes for native reloads. Launch data (139, v15) stores unowned
// arrows' nondefault damage and independent fire, launch and short
// fuse state for summoned rockets.
// Vertical motion (138, v15) extends the optional motion byte with
// one double for each player with a pending fall or water drift.
// Mob arrows (137, v15) distinguish the shooter's UUID from a player
// UUID and preserve the randomized base damage after the history flags.
// Skeletons (136, v15) keep species-specific flags and bow state
// alongside the shared movement, injury and equipment records.
// Ownerless throws (135, v15) omit the player UUID on a summoned
// snowball, egg, experience bottle, ender pearl or splash potion.
// Projectile tags (134, v15) retain ordered labels on arrows,
// rockets and thrown items. Tridents use their own tag flag.
// Natural monster spawning (133, v15) is a world header flag with
// no body bytes. An omitted flag keeps spawning disabled.
// Player motion (132, v15) records recent displacement and active
// Riptide, including a pending first movement when present.
// Tridents (131, v15) carry the projectile stack and flight state.
// Arrow origins (130, v15) retain the original projectile history.
// These extensions require base 55.
// Drowned (129, v15) carry kind 20 with the zombie layout except
// for the two conversion clocks. They need no additional marker.
// A mixed level uses 126 for zombies and 129 for drowned.
// Rockets (128, v15) carry kind 19 with the complete ammunition,
// launch flags, owner, heading, fuse, rolled lifetime and star count.
// Crossbows (127, v15) extend 90 with the weapon and the piercing
// history of an arrow. Neither marker changes an ordinary bow shot.
// Zombies (126, v15) carry kind 18 with the full hostile clock,
// water, injury, oxygen, frost and motion state. A sparse profile
// selects occupied equipment slots, nonzero drop chances and spawn
// attributes. No earlier creature marker is required or implied.
// Creature contact (125, v15) requires 58 or 107 and appends a
// byte to each farm animal or endermite after any frozen count. Bits
// 0-1 select no drag, sweet berry bush, powder snow or cobweb. Bit 2
// marks an applied frost modifier and requires positive frozen time.
// The marker is absent when all contact bytes would be zero.
// Creature frost (124, v15) requires 58 or 107. When any farm
// animal or endermite has a nonzero freeze count, append one signed
// 32-bit count to each of them after any air field. The default is 0.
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
    // By dimension: the blocks of a level in place of those in `state`, for a
    // world directory with a file per column. Nothing else reads them.
    std::array<std::shared_ptr<const gameplay::ColumnBlocks>, contracts::dimension_count> packed{};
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
