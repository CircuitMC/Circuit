// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/contracts/time.hpp>
#include <bit>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

// Observable trace records. A record's OrderKey is its position in the serial
// reference order; two executions are equivalent only if their records are
// identical, including order. Payload fields a/b/c are defined per kind.
namespace circuit::contracts {

enum class TraceKind : std::uint8_t {
    command_applied = 1,     // a = admission
    command_rejected = 2,    // a = admission, b = ErrorCode
    block_changed = 3,       // pos, a = old state, b = new state
    tick_scheduled = 4,      // pos, a = list << 8 | block, b = due tick, c = priority + 128
    tick_executed = 5,       // pos, a = list << 8 | block, b = 1 if the block still matched
    block_event_queued = 6,  // pos, a = block, b = event, c = param
    block_event_executed = 7,// pos, a = block, b = event, c = 1 if the block still matched
    chain_truncated = 8,     // pos = source of the first dropped update, a = updates counted in the chain
    inventory_changed = 9,   // pos, a = slot, b = old stack, c = new stack (item << 8 | count)
    entity_spawned = 10,     // pos = block position, a = entity id, b = an item's stack (packed) or a falling block's state (raw), c = kind
    entity_changed_chunk = 11,// a = entity id, b = old chunk, c = new chunk (packed)
    entity_removed = 12,     // pos = block position, a = entity id, b = reason
                             // c = EntityKind for a fatal v15 landing (hurt), zero for legacy hurt
    chunk_loaded = 13,       // pos = chunk origin, a = generation, b = level
    chunk_unloaded = 14,     // pos = chunk origin, a = generation
    chunk_level_changed = 15,// pos = chunk origin, a = old level, b = new level
    piston_blocked = 16,     // pos = piston
    entity_stack_changed = 17,// a = entity id, b = old stack, c = new stack
    signal_changed = 18,     // pos, a = old output signal, b = new output signal (block-entity state)
    player_slot_changed = 19,// a = player key high half, b = low half, c = slot << 48 | new stack (slot 46: the cursor; 47-56: an open crafting table; 57-58: an open stonecutter; 59-62: an open smithing table; 63-65: an open grindstone; 66-69: an open loom; 70-72: an open anvil)
    container_opened = 20,   // pos = the container, a = player key high half, b = low half
    entity_spawn_position = 21, // right after entity_spawned: pos = block of the position, a, b, c = the
                                // bits of x, y and z (double_bits)
    entity_spawn_velocity = 22, // right after entity_spawn_position: a, b, c = the bits of the velocity
    level_random_draw = 23,     // a = the raw draws (next(bits) calls) one use of the level random made
    entity_loaded = 24,         // an entity its chunk saved is back: a = its new id, b = its id before, c = as entity_spawned's b;
                                // entity_spawn_position and entity_spawn_velocity follow
    explosion = 25,             // an explosion at pos's cell: a, b, c = the bits of its center (double_bits)
    player_experience_changed = 26, // a = player key high half, b = low half, c = the player's total experience points
    level_event = 27,           // pos, a = the event (1500: a composter took an item), b = its data (1: it added a layer)
                                // For a = 2001, b is BlockState::raw() of the block just before it broke.
                                // c = 0 for a local event, 1 for a global event.
    recipe_used = 28,           // a player took what a recipe made: a = player key high half, b = low half, c = kind << 32 | index
                                // (kind 0 crafting, 1 cooking, 2 stonecutting, 3 smithing: the index in that list of the game data)
    recipe_ghost = 29,          // a recipe a player asked to place is missing items: its ghost is shown; a, b, c as recipe_used's
    sound_played = 30,          // pos, a = the SoundEvent | its pitch's float bits << 32 (0: a pitch of 1), b = high half and c = low half
                                // of the key of the player who does not hear it (their client plays it itself; 0, 0: none)
    beacon_effects = 31,        // a beacon gives its powers to the players in range: pos, a = its levels, b = its primary power,
                                // c = its secondary (each an effect id plus one, 0: none)
    player_level_reached = 32,  // a gain of experience reached a multiple of 5 levels (the level-up sound's occasion):
                                // a = player key high half, b = low half, c = the level
    // A player shot. a/b identify its owner, c is the projectile ID.
    // The next record identifies the target. For a player this is
    // player_hurt, followed by player_impulse if indicated.
    player_arrow_source = 49,
    // Same sequence for indirect magic. The cell is the splash center.
    // An owner key of zero denotes a projectile without a thrower.
    player_splash_source = 81,
    // a/b identify the player, c is the current splash_effect::level.
    player_splash_effect = 83,
    // A visible level changed on livestock or an endermite. a = entity
    // ID, b = whether it has already ticked, c = splash_effect::pack.
    animal_splash_effect = 84,
    // Arrow sounds retain their sub-block location. a = projectile ID,
    // b = x:z, c = y:pitch, each word high:low. Coordinates are signed
    // eighths of a block, pitch is the bit pattern of a float.
    arrow_shot_sound = 50,
    arrow_hit_sound = 51,
    pearl_throw_sound = 72,    // same encoding as arrow_shot_sound
    // After a pearl hit with an eligible owner. a/b/c are the exact
    // destination coordinates as double bits, before damage is applied.
    pearl_arrival = 74,
    bottle_throw_sound = 70,   // same encoding as arrow_shot_sound
    egg_throw_sound = 67,      // same encoding as arrow_shot_sound
    snowball_throw_sound = 64, // same encoding as arrow_shot_sound
    // a = snowball ID, b = x:z, c = y:target (0 block, 1 entity, 2 player).
    // Coordinates use signed eighths of a block as for projectile sounds.
    snowball_hit = 65,
    egg_hit = 68,             // same encoding as snowball_hit
    // a = egg ID, b = count (1 or 4), c = variant (0 temperate, 1 warm, 2 cold).
    // One spawn sequence per chick follows, before the egg breaks.
    egg_hatched = 69,
    // pos = impact cell, a = bottle ID, b = total points, c = target
    // (0 block, 1 animal, 2 player). Precedes orb creation and removal.
    bottle_hit = 71,
    // pos = impact cell, a = potion ID, b = world event, c = ARGB (low 32 bits).
    splash_hit = 80,
    // Follows animal_arrow_sound and player_splash_source. The
    // victim can be livestock or an endermite. a = entity ID,
    // b/c = encoded remaining and previous health.
    animal_splash_hurt = 82,
    // pos = contact cell, a = pearl ID, b/c = thrower's UUID.
    // Owner travel and pearl removal follow this event.
    pearl_hit = 73,
    arrow_faded = 54,          // a = embedded arrow ID, before the color update
    player_bow_broken = 52,     // a/b = player key, c = actual hand slot
    player_attack = 33,         // a and b = attacker's key, c = admission (including reflected damage)
    player_strike = 34,         // a and b = target key, c = result of the preceding player_attack (strike flags)
    player_impulse = 35,        // after a blast, strike or arrow hit with impulse, a/b/c = x/y/z double_bits
    player_hurt = 36,           // a and b = target key, c = non-melee hurt source and flags
                                // pos = source block for bad respawn point, victim cell otherwise
    animal_love_started = 37,   // pos = block at the animal's feet, a = target entity id, b = c = 0
    animal_bred = 38,           // Immediately before the newborn spawn. pos = birth cell.
                                // a = initiating parent, b = offspring, c = mate (entity ids).
    // Use read_animal_health for b/c of 39, 44, 48, 53, 55, 66 and 77.
    animal_void_hurt = 39,      // pos = feet before movement, a = entity, b/c = new/previous health
    player_spawn_block = 40,    // pos = bed head or anchor, a/b = player key, c = spawn_feedback bits
    sheep_sheared = 41,         // pos = feet, a = sheep ID, b/c = player key (zero for a dispenser)
    sheep_grazing = 42,         // pos = feet, a = sheep ID starting to graze
    player_sleep = 43,          // pos = pillow, a/b = player, c = packed status and player counts
    // pos = landing, a = animal ID, b/c = health after/before impact.
    // A fully resisted fall marks b with bit 63 and amplifier bits 48..55.
    animal_fall_hurt = 44,
    player_blast = 45,          // after explosion: a/b = player key, then player_impulse (also when zero)
    spawner_reset = 46,        // pos = cage, a = 1, b = 0 reset, 1 delivery, 2 reconfigure, c = 0
    // A dry, full block landing. pos is the integral foot cell,
    // a/b the double bits of x/z, c the raw support state above the
    // 32-bit particle count. Independent of any loss of health.
    animal_landing_particles = 47,
    animal_arrow_hurt = 48,    // pos = victim feet, a = animal ID, b/c = health after/before impact
    animal_arrow_burn = 53,    // same victim fields for a later burn, without a projectile event
    // Lava contact follows animal_arrow_sound with no projectile.
    // pos = feet, a = victim, b/c = health after/before the hit.
    animal_lava_hurt = 87,
    // Ground and breathing damage share the same victim fields.
    // The preceding animal_arrow_sound supplies the cause in bits 14 to 17.
    animal_environment_hurt = 92,
    // Air reached -20 and reset to zero, independently of protection.
    // pos = feet, a = animal or endermite ID, b and c = 0.
    creature_drown = 94,
    animal_magic_hurt = 55,    // same fields for a later potion effect
    animal_snowball_hit = 66, // same victim fields with unchanged health, after 49 and before 65
    // Immediately before a successful 49/48 or 49/66 pair or a delayed 53 or 55.
    // a = animal ID, b = x:z, c = y:flags in the same eighths as 50.
    // Flags: low byte AnimalSpecies, bits 8/9/10 lethal, young, protected.
    animal_arrow_sound = 56,
    // One pair for each split stack. The first contains the item entity
    // and both halves of the recipient UUID. The second carries a pitch
    // (raw float bits, zero for overflow), sound seed and inserted count.
    player_give = 57,
    give_feedback = 58,
    animal_strike = 59,
    animal_strike_sound = 60,
    // Raw x, y and z velocity immediately after a successful hit,
    // before the target's own turn applies gravity or friction.
    animal_strike_motion = 61,
    // A player_attack against an endermite. Same health and flags as
    // animal_strike with the species and baby bits clear. The position
    // and any impulse use animal_strike_sound and animal_strike_motion.
    endermite_hurt = 75,
    // A hostile bite. pos = attacker feet, a = endermite ID, b/c =
    // player key. The following player_hurt contains the defense result.
    // A zero key marks a swing with no damage and no player_hurt.
    endermite_attack = 76,
    // After animal_arrow_sound (species and young bits clear) and
    // player_arrow_source. Same victim fields as animal_arrow_hurt.
    // Equal health values mark either a zero-damage thrown contact
    // or a projectile explicitly marked as fully resisted.
    endermite_projectile_hurt = 77,
    // Successful item transformation. pos = clicked block, a/b =
    // player key, c = ToolUseEvent payload.
    tool_use = 78,
    // Cake or candle interaction. pos = affected block, a/b = player
    // key, c = CakeUseEvent payload.
    cake_use = 93,
    // Completed cauldron or mud interaction. pos = clicked block,
    // a/b = player key, c = VesselUseEvent payload.
    vessel_use = 85,
    // A source, hive or bucket interaction. pos = source or destination,
    // a/b = player key, c = ContainerUseEvent payload.
    container_use = 86,
    // The contact follows a player injury, a successful extinguish or
    // a lost item. pos = feet cell, a/b = player key or entity id/0,
    // c = cauldron_event::payload.
    cauldron_contact = 88,
    // Water quenched this body before the splash broke. pos = feet,
    // a/b = player key or entity id/0, c = splash_extinguish::payload.
    splash_extinguished = 89,
    // An adult placed by a spawn egg calls immediately after its three
    // appearance records. pos = feet cell, a = actor entity ID, b/c = user key.
    spawn_egg_sound = 90,
    // The three immediately preceding records name the child. The user
    // swings after the birth. pos = feet, a = hand (0/1), b/c = user key.
    spawn_egg_child = 91,
    splash_throw_sound = 79,   // same encoding as arrow_shot_sound
    // One successful dye. The receiver excludes the initiating player.
    sheep_dyed = 62,            // pos = feet, a = sheep ID, b/c = player key
    // The same sheep and root immediately after sheep_dyed. This
    // captures the actual transition even before a frozen tick closes.
    sheep_wool_changed = 63,    // a = sheep ID, b = new color, c = previous color
};

// In the low word of animal_arrow_sound.c only a magic or environment
// event can carry a cause. Magic with both source bits clear means poison.
namespace animal_arrow_event {
inline constexpr std::uint32_t wither = 1U << 11, instant_damage = 1U << 12;
inline constexpr std::uint32_t resisted = 1U << 13; // a positive hit fully reduced by Resistance
enum class Environment : std::uint8_t {
    drown = 1, in_wall = 2, cactus = 3, hot_floor = 4,
    in_fire = 5, campfire = 6, freeze = 7, sweet_berry_bush = 8,
};
[[nodiscard]] constexpr std::uint32_t environment_flags(Environment source) noexcept {
    return static_cast<std::uint32_t>(source) << 14;
}
[[nodiscard]] constexpr Environment environment(std::uint64_t c) noexcept {
    return static_cast<Environment>((c >> 14) & 15);
}
[[nodiscard]] constexpr bool valid_source(TraceKind next, std::uint64_t c) noexcept {
    if ((c & resisted) && (c & 256)) return false;
    const auto cause = static_cast<std::uint32_t>(c) >> 14;
    const auto source = c & (wither | instant_damage);
    if (next == TraceKind::animal_environment_hurt) return !source && cause >= 1 && cause <= 8;
    if (cause) return false;
    if (next == TraceKind::animal_magic_hurt) return source != (wither | instant_damage);
    return !source && (next == TraceKind::animal_arrow_burn || next == TraceKind::animal_lava_hurt ||
                       next == TraceKind::player_arrow_source || next == TraceKind::player_splash_source);
}
}

// Bits 0-30 count sleepers. Bits 32-62 give the threshold, or zero
// when no progress message is due. The top bit marks entry.
namespace sleep_event {
inline constexpr std::uint64_t entered = 1ULL << 63, count_mask = 0x7fffffff;
} // namespace sleep_event

namespace spawn_feedback {
inline constexpr std::uint64_t changed = 1, daylight = 2, occupied = 4, too_far = 8, obstructed = 16;
} // namespace spawn_feedback

// player_strike flags. The high 32 bits carry the damage indicator count.
namespace strike {
inline constexpr std::uint64_t hit = 1, fresh = 2, killed = 4, critical = 8, strong = 16, sprint = 32, sweep = 64,
                               secondary = 128, enchanted = 256, blocked = 512, disabled = 1024, thorns = 2048,
                               impulse = 4096, knockback = 8192; // a primary hit applied extra knockback, ending the sprint
inline constexpr std::uint64_t resisted = 1ULL << 14; // animal strikes only, with unchanged health
} // namespace strike

// The low byte is gameplay::Harm. Only a fresh impact or a death
// requires presentation, including a lethal second hit in the cooldown.
// Arrow impacts also carry the hurt animation angle as a float in
// the high word. A blocked shot is reported without losing health.
namespace hurt_event {
inline constexpr std::uint64_t fresh = 1 << 8, killed = 1 << 9, long_fall = 1 << 10, big_fall = 1 << 11;
inline constexpr std::uint64_t sound_only = 1 << 12; // a landing with fallDamage disabled
inline constexpr std::uint64_t impulse = 1 << 13; // an arrow hit followed by player_impulse
inline constexpr std::uint64_t blocked = 1 << 14; // shield reflected the incoming arrow
} // namespace hurt_event

// The visible effect at projectile impact, before any later updates.
// A signed duration of -1 denotes an unlimited effect.
namespace splash_effect {
constexpr std::uint64_t pack(std::uint8_t id, std::int32_t amplifier, std::int32_t duration,
                             bool ambient, bool particles, bool icon, bool added) noexcept {
    return id | (static_cast<std::uint64_t>(amplifier) << 8) |
           (std::uint64_t{ambient} << 16) | (std::uint64_t{particles} << 17) |
           (std::uint64_t{icon} << 18) | (std::uint64_t{added} << 19) |
           (static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(duration)) << 32);
}
struct level {
    std::uint64_t bits;
    constexpr std::uint8_t id() const noexcept { return static_cast<std::uint8_t>(bits); }
    constexpr std::int32_t amplifier() const noexcept { return (bits >> 8) & 255; }
    constexpr std::int32_t duration() const noexcept {
        return std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(bits >> 32));
    }
    constexpr bool ambient() const noexcept { return bits & (1 << 16); }
    constexpr bool particles() const noexcept { return bits & (1 << 17); }
    constexpr bool icon() const noexcept { return bits & (1 << 18); }
    constexpr bool added() const noexcept { return bits & (1 << 19); }
};
} // namespace splash_effect

// Sounds the rules play (sound_played), whatever the protocol's sound ids.
enum class SoundEvent : std::uint8_t {
    beacon_activate = 1,
    beacon_ambient = 2,
    beacon_deactivate = 3,
    beacon_power_select = 4,
    flint_and_steel_use = 5,
    pumpkin_carve = 6,
    fire_charge_use = 7,
};

struct TraceRecord {
    OrderKey key;
    TraceKind kind{};
    BlockPos pos;
    std::uint64_t a{}, b{}, c{};
    DimensionId dimension{}; // the level of `pos` (and of the entity or chunk the record names)
    bool operator==(const TraceRecord&) const = default;
};

// Feedback must belong to the same successful appearance. In particular,
// an entity load, an earlier command or an ID reused in another level cannot
// supply the body or position for this cue.
[[nodiscard]] constexpr bool spawn_egg_appearance(std::span<const TraceRecord> group) noexcept {
    using enum TraceKind;
    if (group.size() != 4 || group[0].kind != entity_spawned || group[1].kind != entity_spawn_position ||
        group[2].kind != entity_spawn_velocity || group[0].key.phase != Phase::commands || !group[0].a ||
        group[0].a == UINT64_MAX || (!group[3].b && !group[3].c))
        return false;
    auto key = group[0].key;
    for (const auto& record : group.subspan(1)) {
        if (++key.seq == 0 || key != record.key || record.dimension != group[0].dimension ||
            record.pos != group[0].pos)
            return false;
    }
    if (group[3].kind == spawn_egg_sound) return group[0].a == group[3].a;
    return group[3].kind == spawn_egg_child && group[3].a <= 1;
}

[[nodiscard]] constexpr bool spawn_egg_call(std::span<const TraceRecord> group) noexcept {
    return spawn_egg_appearance(group) && group[3].kind == TraceKind::spawn_egg_sound;
}

constexpr std::uint64_t pack_chunk(ChunkPos c) noexcept {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(c.x)) << 32) | static_cast<std::uint32_t>(c.z);
}
// A double's bits, for trace payloads.
inline std::uint64_t double_bits(double v) noexcept { return std::bit_cast<std::uint64_t>(v); }
inline double bits_double(std::uint64_t v) noexcept { return std::bit_cast<double>(v); }
// Count, item and damage of a stack, and bits 40-47 of its components' hash
// as a fingerprint (the full patch is state, not trace).
inline std::uint64_t pack_stack(const ItemStack& s) noexcept {
    return ((s.components.hash() & 0xFF) << 40) | (static_cast<std::uint64_t>(s.damage) << 24)
         | (static_cast<std::uint64_t>(s.item) << 8) | s.count;
}

std::string describe(const TraceRecord& record);

// Index of the first record that differs, or nullopt if both are identical.
// A length difference reports the first index past the shorter sequence.
std::optional<std::size_t> first_divergence(std::span<const TraceRecord> a, std::span<const TraceRecord> b);

} // namespace circuit::contracts
