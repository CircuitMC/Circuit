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
    player_attack = 33,         // a and b = attacker's key, c = admission (including reflected damage)
    player_strike = 34,         // a and b = target key, c = result of the preceding player_attack (strike flags)
    player_impulse = 35,        // immediately after player_strike with impulse, a/b/c = x/y/z double_bits
    player_hurt = 36,           // a and b = target key, c = non-melee hurt source and flags
    animal_love_started = 37,   // pos = block at the animal's feet, a = target entity id, b = c = 0
    animal_bred = 38,           // Immediately before the newborn spawn. pos = birth cell.
                                // a = initiating parent, b = offspring, c = mate (entity ids).
    animal_void_hurt = 39,      // pos = feet before movement, a = entity, b/c = new/previous health
};

// player_strike flags. The high 32 bits carry the damage indicator count.
namespace strike {
inline constexpr std::uint64_t hit = 1, fresh = 2, killed = 4, critical = 8, strong = 16, sprint = 32, sweep = 64,
                               secondary = 128, enchanted = 256, blocked = 512, disabled = 1024, thorns = 2048,
                               impulse = 4096, knockback = 8192; // a primary hit applied extra knockback, ending the sprint
} // namespace strike

// The low byte is gameplay::Harm. Only a fresh impact or a death
// requires presentation, including a lethal second hit in the cooldown.
namespace hurt_event {
inline constexpr std::uint64_t fresh = 1 << 8, killed = 1 << 9, long_fall = 1 << 10, big_fall = 1 << 11;
inline constexpr std::uint64_t sound_only = 1 << 12; // a landing with fallDamage disabled
} // namespace hurt_event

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
