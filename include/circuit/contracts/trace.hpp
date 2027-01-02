// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/fish.hpp>
#include <circuit/contracts/ids.hpp>
#include <circuit/contracts/mob_types.hpp>
#include <circuit/contracts/skeleton.hpp>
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

// This is an in-memory event identifier. Keep its numeric assignments
// independent of replay input tags and checkpoint marker widths.
enum class TraceKind : std::uint16_t {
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
                                // c = 0 for local, 1 for global, 2 only for the nine assembly cues (2001),
                                // 4 for a block that a player mined, whose client has shown it itself (2001).
    recipe_used = 28,           // a player took what a recipe made: a = player key high half, b = low half, c = kind << 32 | index
                                // (kind 0 crafting, 1 cooking, 2 stonecutting, 3 smithing: the index in that list of the game data)
    recipe_ghost = 29,          // a recipe a player asked to place is missing items: its ghost is shown; a, b, c as recipe_used's
    sound_played = 30,          // pos, a = the SoundEvent | a block << 8 (SoundEvent) | its pitch's float bits << 32 (0: a pitch of 1), b = high half and c = low half
                                // of the key of the player who does not hear it (their client plays it itself; 0, 0: none)
    beacon_effects = 31,        // a beacon gives its powers to the players in range: pos, a = its levels, b = its primary power,
                                // c = its secondary (each an effect id plus one, 0: none)
    player_level_reached = 32,  // a gain of experience reached a multiple of 5 levels (the level-up sound's occasion):
                                // a = player key high half, b = low half, c = the level
    // A player shot. a/b identify its owner, c is the projectile ID.
    // The next record identifies the target. For a player this is
    // player_hurt, followed by player_impulse if indicated.
    player_arrow_source = 49,
    // Same fields and target sequence. This hit leaves no embedded arrow.
    piercing_arrow_source = 103,
    // The first two use the position and pitch encoding of arrow_hit_sound.
    // A burst identifies the rocket before its removal.
    firework_launch = 104,
    firework_burst = 105,
    // Same fields as player_arrow_source. Zero owner for a dispenser.
    firework_damage_source = 106,
    // Both sounds retain the projectile ID and the same sub-block
    // position and pitch fields as arrow_hit_sound.
    trident_throw_sound = 108,
    trident_hit_sound = 109,
    // The next record identifies the victim. A player's persistent
    // key occupies a/b. A drowned uses the current entity ID in a, or
    // zero after removal, and b is zero. Both retain the trident ID in c.
    trident_damage_source = 110,
    drowned_trident_source = 111,
    // The shot uses the sub-block location and pitch of arrow_shot_sound.
    // An impact names the current shooter ID in a (zero after removal),
    // zero in b and the projectile ID in c.
    skeleton_shoot = 118,
    skeleton_arrow_source = 119,
    // Return and ground impacts use the same layout as arrow_hit_sound.
    trident_return_sound = 112,
    trident_ground_sound = 113,
    // The player's key occupies a and b. Field c is the Riptide level.
    trident_spin_sound = 114,
    // Same sequence for indirect magic. The cell is the splash center.
    // An owner key of zero denotes a projectile without a thrower.
    player_splash_source = 81,
    // a/b identify the player, c is the current splash_effect::level.
    player_splash_effect = 83,
    // A visible level changed on livestock or an endermite. a = entity
    // ID, b = whether it has already ticked, c = splash_effect::pack.
    animal_splash_effect = 84,
    // A cloud is the root of each effect, not a projectile owner.
    // The cell is its center. The payloads mirror 83 and 84.
    player_cloud_effect = 143,
    animal_cloud_effect = 144,
    // Arrow sounds retain their sub-block location. a = projectile ID,
    // b = x:z, c = y:pitch, each word high:low. Coordinates are signed
    // eighths of a block, pitch is the bit pattern of a float.
    arrow_shot_sound = 50,
    // Fishing sounds use the line ID with the same sub-block encoding.
    // Cast and reel originate at the owner. A bite originates on the water.
    fishing_cast = 140,
    fishing_reel = 141,
    fishing_bite = 142,
    // a = line ID, b/c = hooked player key or zero for a non-player.
    // Status 31 is sent before retiring the line.
    fishing_pull = 145,
    // Immediately after a bite, a/b/c retain the exact position of
    // the float before movement, as three double_bits.
    fishing_particles = 146,
    // a = line ID, b = volume:pitch as floats, c = contact_position
    // with code 1. This separate cue only accompanies a water entry.
    fishing_splash = 147,
    // After fishing_reel, an affected non-player has a pair of
    // records. The first identifies the line and target (a/b), the
    // second keeps final Motion in a/b/c as three double_bits.
    fishing_impulse = 148,
    fishing_pull_entity = 149,
    // A result was taken or an enchantment applied. pos = station,
    // a/b = player key, c = WorkstationEvent::payload().
    workstation_use = 150,
    // The charged projectiles are already on the weapon. pos = feet,
    // a/b = player key, c = inventory slot with float pitch in the high word.
    crossbow_loaded = 100,
    crossbow_shot_sound = 101, // same encoding as arrow_shot_sound
    crossbow_hit_sound = 102, // same encoding as arrow_hit_sound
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
    // A player strike on a zombie. The paired sound and optional
    // motion use the animal strike layout with species zero. The
    // young bit distinguishes the smaller target at contact.
    hostile_hurt = 97,
    // A hostile swing. pos = feet, a = attacker ID, b/c = player
    // key, or zero for a swing without a following player_hurt.
    hostile_attack = 98,
    // Same fields as animal_arrow_hurt, after the typed projectile
    // source and a sound position with species zero.
    hostile_projectile_hurt = 99,
    // Husk and wither skeleton hits use the same numeric payload
    // with an independent guard. A plain hostile hit cannot name either.
    undead_variant_hurt = 187,
    undead_variant_projectile_hurt = 188,
    husk_conversion = 189, // a = old husk, b = new zombie, c = old burning flag
    undead_affliction = 190, // a/b = player key, c = visible Hunger or Wither (splash_effect::pack)
    // Species zero. The adjacent strike sound or projectile origin
    // preserves the spider form and silent flag after removal.
    spider_hurt = 152,
    spider_attack = 153, // same player-key and swing-only layout as hostile_attack
    spider_projectile_hurt = 154,
    spider_poison = 155, // a/b = player key, c = splash_effect::pack on an active change
    // Each group uses a guarded melee pair, a player-directed attack
    // and a species-bounded projectile health pair, in that order.
    // Size-aware ground strikes and damage. Slime contacts are checked
    // on a player turn, including a frozen player command.
    slime_hurt = 178,
    slime_attack = 179, // a = attacker, b = magma cube, c = 0
    slime_projectile_hurt = 180,
    slime_sound = 181, // a = size, variant and action, b/c = position and pitch
    silverfish_hurt = 158,
    silverfish_attack = 159,
    silverfish_projectile_hurt = 160,
    iron_golem_hurt = 161,
    iron_golem_attack = 162,
    iron_golem_projectile_hurt = 163,
    // After an animal_arrow_sound, before the matching life change.
    // Both the actor and the victim are live ids in this dimension.
    mob_melee_source = 169, // a = attacker, b = victim, c = mob_contact
    iron_golem_repair = 170, // positioned cue, a = golem, b/c = position and pitch
    silverfish_smoke = 171, // a = silverfish, b = 0 after release or 1 before hiding, c = 0
    iron_golem_built = 172, // a = assembled golem, b/c = placing player or zero
    // Immediately after the replacement spawn triple and removal at the same cell.
    drowned_conversion = 107, // a = zombie ID, b = new drowned ID, c = prior fire flag (0 or 1)
    skeleton_conversion = 120, // a = skeleton ID, b = new stray ID, c = prior fire flag (0 or 1)
    piglin_angry_sound = 124, // same source, coordinates and pitch as arrow_shot_sound
    piglin_conversion = 125, // root = bolt ID, a = pig ID, b = new zombified piglin ID, c = prior fire flag
    // A capture uses arrow_shot_sound coordinates with pitch zero
    // for a silent actor. A release immediately follows the birth
    // triple and names the placement cell, player a/b and fish ID c.
    // A dispenser uses a zero player key only during a block tick.
    fish_captured = 126,
    fish_released = 127,
    fish_hurt = 128, // animal_strike layout, with strike::fish_flags
    pufferfish_puff = 129, // a = fish ID, b = prior stage, c = pufferfish_sound::pack
    pufferfish_sting = 130, // a = fish ID, b/c = player key for the following mob attack
    pufferfish_poison = 131, // a/b = player key, c = splash_effect::pack plus pufferfish_poison flags
    fish_projectile_hurt = 132, // animal_arrow_hurt layout, with animal_arrow_event::fish_flags on the sound
    pufferfish_mob_source = 133, // a = fish ID, b and c zero, between the sound and victim damage
    fish_flop = 134, // a = fish ID, coordinates and pitch as arrow_shot_sound
    player_glide = 135, // a/b = player, c = authoritative gliding flag after the request
    // a = creeper ID, b = float pitch bits with optional hand and break flags,
    // c = action and fixed-point feet in creeper_event::payload.
    creeper_fuse = 136,
    // Immediately before a manual creeper_fuse. a = body, b/c = player.
    creeper_igniter = 137,
    // Before blast damage or explosion. a = body, b = effective power,
    // c = mobGriefing. The explosion itself retains its exact center.
    creeper_blast_source = 138,
    // Last event of one stored command. a = admission, b = number of
    // direct placements, c = PlacementStatus. pos is the lower corner.
    placement_result = 139,
    lightning_sparks = 122,   // pos = affected cell, a = axis X/Y/Z or 3 for a copper spark
    trident_thunder_sound = 123, // same motion and pitch fields as trident_ground_sound
    bogged_sheared = 121,      // pos = feet, a = bogged ID, b/c = player key (zero for a dispenser)
    // Successful item transformation. pos = clicked block, a/b =
    // player key, c = ToolUseEvent payload.
    tool_use = 78,
    // Cake or candle interaction. pos = affected block, a/b = player
    // key, c = CakeUseEvent payload.
    cake_use = 93,
    // Bundle feedback at the player's feet. a/b = player key,
    // c = BundleUse. A hand drop precedes the item spawn.
    bundle_use = 95,
    // One lethal hit spent a death protection component. pos = feet,
    // a/b = protected player key, c = main hand (0) or off hand (1).
    death_protection = 96,
    // Completed cauldron or mud interaction. pos = clicked block,
    // a/b = player key, c = VesselUseEvent payload.
    vessel_use = 85,
    // A source, hive or bucket interaction. pos = source or destination,
    // a/b = player key, c = ContainerUseEvent payload.
    container_use = 86,
    // A dispenser interaction with its own sound or particles.
    // pos = effect origin, a = DispenserAction, b/c = zero.
    dispenser_action = 117,
    // pos = dispenser. Player assignment follows player_slot_changed,
    // a/b = player key, c = inventory or extra equipment slot. A mob
    // assignment stands alone with a/b = entity id/0, c = bit 32 plus
    // equipment index (0..5). OrderKey identifies the item and feet.
    dispensed_equipment = 151,
    // pos = jukebox. Start uses 1010 and a registry id, stop 1011 and zero.
    jukebox_playback = 156, // a = level event, b = song index on start, c = 0
    jukebox_note = 157,     // a = note color numerator 0..3 (denominator 24), b/c = 0
    // pos = hook, a = tripwire::Action, b = detachment pitch bits or zero, c = 0
    tripwire_sound = 164,
    // pos = decorated pot. Success: a = 1, b = new count, c = stack limit.
    // Rejected insertion with feedback: a = 2, b/c = 0.
    decorated_pot_use = 166,
    // Deferred block action 1. a = 0 (success) or 1 (failure), b/c = 0.
    decorated_pot_wobble = 167,
    // pos = sponge. a = 0 absorbed water, b/c = 0. a = 1 dried in
    // the Nether, b = pitch bits, c = 0. a = 2/3 dry/wet placement,
    // b/c = the player whose client already predicted the sound.
    sponge_sound = 174,
    // pos = bell. a = 0 ringing with b/c = 0, or 1 placement with
    // b/c = the player key whose client already predicted the sound.
    bell_sound = 175,
    // Coalesced block action. a = horizontal direction, b/c = 0.
    bell_swing = 176,
    // a = 0 for dousing with water (b/c = 0), 1 for placement
    // (b/c = the player key that predicted the sound).
    campfire_sound = 182,
    // a = slot, b = packed ingredient (commands) or result
    // (block entities), c = the campfire block state at that time.
    campfire_slot = 183,
    // pos = actual extended position. a = new block state, b/c = player key.
    scaffold_place = 184,
    // Signs carry the cell, raw state in a[0..31] and the actor in b/c.
    // The high word of a is the front flag for the editor or update,
    // or a sign_event::Action for an audible interaction.
    sign_open = 191,
    sign_action = 192,
    sign_text = 193,
    // Both records name the receiving sensor or shrieker position.
    // The first carries the three doubles of the source. Its immediate
    // successor carries the state, travel ticks and frequency. Zero
    // frequency identifies the tendril signal heard by a shrieker.
    vibration_source = 194,
    vibration_travel = 195,
    // a = sensor state after the change, b = pitch bits, c = 1 on / 0 off.
    sensor_click = 196,
    // a = frequency, b = pitch bits, c = 0, pos = resonating amethyst.
    vibration_resonance = 197,
    // pos = warning sound position. a = severity 1..4, b = c = 0.
    shrieker_warning = 207,
    // pos = shrieker or warden. a/b = player, c = splash_effect payload.
    player_darkness = 208,
    warden_hurt = 209,
    warden_projectile_hurt = 210,
    // a = warden, b/c = player key. Immediately before a creature
    // contact group b = victim entity id, c = 0. Both zero indicate a miss.
    warden_attack = 211,
    warden_sonic = 212,
    warden_status = 213, // a = warden, b = 61 (listen) or 62 (charge), c = 0
    warden_sound = 214,  // a = WardenSound, b/c = position and pitch
    // Two consecutive raw double triples give the mouth and destination.
    // The entity turn root identifies the warden.
    warden_beam = 215,
    // Moving inventory, with no block address. a = cart, b = slot
    // in bits 48..63 and old stack in bits 0..47, c = new stack.
    cart_slot_changed = 216,
    // Follows player_attack. a = cart, b = damage float bits or 0
    // after destruction, c = attack sound (0 weak, 1 strong, 2 sweep).
    cart_struck = 217,
    // The cage resets its delay. a = spawner cart, b and c are zero.
    cart_spawner_reset = 218,
    // A nearby death causes a bloom, including a death with no XP.
    // a = the raw float bits of the bloom pitch, b and c are zero.
    catalyst_bloom = 219,
    // pos is a newly coated surface or a converted block, no payload.
    sculk_spread = 220,
    // a = total charge at pos (zero to clear), b = six face bits,
    // c = 0. Observers convert the charge to event 3006 intensity.
    sculk_charge = 221,
    // Dragon events use the real actor id. Client part numbers are local to an observer.
    dragon_phase = 222,  // b = previous phase, c = next phase
    dragon_struck = 223, // b = part (1..8), c = attack sound
    dragon_hurt = 224,   // b = impact type and health bits, c = source id or zero
    dragon_attack = 225, // b/c = player key
    dragon_charge = 226, // b = part, c = push only
    dragon_death = 227,  // b = elapsed, c = silent
    dragon_heal = 228,   // b = crystal id, c = health bits
    dragon_sound = 229,  // a = sound subtype, b/c = position and pitch
    dragon_shooter = 230, // a/b = shooter key, c = projectile id of the next dragon injury
    gateway_pulse = 231,   // delayed block action at the gateway
    gateway_arrival = 232, // pos = destination cell, a/b = player key, c = 0
    gateway_link = 233,    // pos = source, a/b/c = signed destination x/y/z


    // Direct fireball contact, its subsequent blast, or an application
    // of dragon breath. Each precedes one injury. c = projectile or
    // cloud, a/b = player key for player_* or living owner id and zero
    // otherwise. Zero owner id means the direct source acts alone.
    fireball_source = 238,
    player_fireball_source = 239,
    fireball_blast_source = 240,
    player_fireball_blast_source = 241,
    dragon_cloud_source = 242,
    player_dragon_cloud_source = 243,
    // The center follows in an explosion record. a = projectile,
    // b = power, c = whether terrain damage was enabled.
    fireball_detonation = 244,
    // Follows a player_attack. a = projectile, b = yaw/pitch float
    // bits, c = strong swing. A return does not damage the projectile.
    fireball_deflected = 245,
    // A melee result precedes animal_strike_sound. A ranged or
    // environmental result follows its own sound and source pair.
    // In both positions the target bits must match the event.
    blaze_hurt = 246,
    ghast_hurt = 247,
    // a = 0 for switching off, 1 for switching on, 2 for hand placement.
    // Only placement carries a player key in b/c. A switch immediately
    // precedes the rising edge in block_changed at the same position.
    copper_bulb_sound = 248,
    // a = blaze, b/c = contacted player. Both key words are zero for
    // an isolated swing. Fireball releases use level_event 1018.
    blaze_attack = 249,
    // Species-specific damage uses the same source ordering as blaze_hurt.
    witch_hurt = 282,
    // Positioned creature sounds use the projectile sound coordinates.
    witch_drink = 283,
    witch_throw = 284,
    // Like 81, but a = currently resolved witch ID or zero, b = 0,
    // c = potion ID. A missing thrower does not erase the direct source.
    witch_splash_source = 285,
    cat_hurt = 286,
    // a = cat ID, b = entity event (6, 7 or 18), c = 0.
    cat_status = 287,
    // Like blaze_attack, the cat is the first living source.
    cat_attack = 288,
    cat_eat = 289,
    // Melee, projectile and environment contacts use the ground layout.
    villager_hurt = 300,
    zombie_villager_hurt = 301,
    // Contact events use the explicit ground species code in the strike flags.
    horse_hurt = 370,
    // Board, leave and open carry the mount ID and player key. Gear
    // changes carry the ID, slot and packed stack. Status carries the
    // ID and entity event. The remaining cues use packed position and pitch.
    mount_board = 450,
    mount_leave = 451,
    mount_open = 452,
    mount_equipment = 453,
    mount_status = 454,
    horse_eat = 455,
    horse_angry = 456,
    camel_eat = 457,
    horse_saddle = 458,
    horse_dress = 459,
    camel_saddle = 460,
    horse_jump = 461,
    camel_dash = 462,
    camel_dash_ready = 463,
    camel_sit = 464,
    camel_stand = 465,
    saddle_shear = 466,
    pig_saddle = 467,
    pig_boost = 468,
    camel_pose = 469,
    strider_hurt = 470,
    strider_saddle = 471,
    strider_boost = 472,
    strider_eat = 473,
    strider_retreat = 474,
    strider_happy = 475,
    donkey_hurt = 476,
    mule_hurt = 477,
    skeleton_horse_hurt = 478,
    zombie_horse_hurt = 479,
    llama_hurt = 480,
    trader_llama_hurt = 481,
    donkey_chest = 482,
    mule_chest = 483,
    llama_chest = 484,
    llama_dress = 485,
    donkey_eat = 486,
    mule_eat = 487,
    llama_eat = 488,
    donkey_angry = 489,
    mule_angry = 490,
    llama_angry = 491,
    pack_chest = 492,
    pack_slot = 493,
    llama_spit = 494,
    llama_spit_hit = 495,
    horse_trap = 496,
    player_spit_hit = 497,
    happy_ghast_hurt = 498,
    ghast_harness = 499,
    ghast_shear = 500,
    goggles_down = 501,
    goggles_up = 502,
    ghast_grow = 503,
    ghastling_feed = 504,
    ghastling_spawn = 505,
    ghast_hydration = 506,
    ghast_riding = 507,
    lead_tie = 508,
    lead_untie = 509,
    lead_snap = 510,
    lead_cut = 511,
    knot_place = 512,
    knot_break = 513,
    lead_change = 514,
    // State, entering face and actor key for each brush stroke. Only
    // dust changes publish an updated cell to block observers.
    brush_stroke = 515,
    brush_update = 516,
    brush_complete = 517,
    brush_shatter = 518,
    pillager_hurt = 519,
    vindicator_hurt = 520,
    evoker_hurt = 521,
    ravager_hurt = 522,
    vex_hurt = 523,
    illusioner_hurt = 524,
    vindicator_attack = 525,
    ravager_attack = 526,
    vex_attack = 527,
    pillager_shot = 528,
    pillager_draw = 529,
    pillager_draw_middle = 530,
    pillager_loaded = 531,
    illusioner_shoot = 532,
    ravager_stunned = 533,
    ravager_roar = 534,
    vex_charge = 535,
    ravager_wave = 536,
    // Animation status 4. A subsequent contact uses fang_strike
    // (caster id or zero, zero, fang id) or fang_hurt (player, fang id).
    fang_open = 537,
    fang_strike = 538,
    fang_hurt = 539,
    spell_start = 540,
    spell_cast = 541,
    wololo = 542,
    spell_effect = 543,
    raid_conversion = 544,
    raid_open = 545,
    raid_horn = 546,
    raid_victory = 547,
    raid_loss = 548,
    raid_stop = 549,
    raid_hero = 550,
    wither_hurt = 551,
    snow_golem_hurt = 552,
    shulker_hurt = 553,
    guardian_hurt = 554,
    elder_guardian_hurt = 555,
    phantom_hurt = 556,
    snow_golem_built = 557,
    wither_built = 558,
    wither_blast_source = 559,
    wither_spawn = 560,
    skull_source = 561,
    player_skull_source = 562,
    bullet_source = 563,
    player_bullet_source = 564,
    skull_blast_source = 565,
    player_skull_blast_source = 566,
    shulker_open = 567,
    shulker_close = 568,
    shulker_shoot = 569,
    shulker_teleport = 570,
    bullet_broken = 571,
    bullet_impact = 572,
    snow_golem_shoot = 573,
    snow_golem_sheared = 574,
    snowball_mob_source = 575,
    guardian_charge = 576,
    guardian_ray = 577,
    guardian_attack = 578,
    guardian_thorns = 579,
    elder_curse = 580,
    guardian_flop = 581,
    phantom_swoop = 582,
    phantom_attack = 583,
    phantom_bite = 584,
    cat_hiss = 585,
    bat_hurt = 586,
    parrot_hurt = 587,
    wolf_hurt = 588,
    ocelot_hurt = 589,
    turtle_hurt = 590,
    squid_hurt = 591,
    glow_squid_hurt = 592,
    dolphin_hurt = 593,
    axolotl_hurt = 594,
    frog_hurt = 595,
    tadpole_hurt = 596,
    bee_hurt = 597,
    armadillo_hurt = 598,
    goat_hurt = 599,
    panda_hurt = 600,
    fox_hurt = 601,
    rabbit_hurt = 602,
    polar_bear_hurt = 603,
    mooshroom_hurt = 604,
    sniffer_hurt = 605,
    wandering_trader_hurt = 606,
    wild_eat = 607,
    wild_milk = 608,
    wild_bowl = 609,
    armadillo_brush = 610,
    mooshroom_shear = 611,
    wolf_dress = 612,
    wolf_shear = 613,
    wolf_repair = 614,
    frog_lay = 615,
    frog_hatch = 616,
    turtle_lay = 617,
    turtle_crack = 618,
    turtle_hatch = 619,
    sniffer_lay = 620,
    sniffer_crack = 621,
    sniffer_hatch = 622,
    tadpole_grow = 623,
    armadillo_shed = 624,
    turtle_shed = 625,
    axolotl_captured = 626,
    tadpole_captured = 627,
    axolotl_attack = 628,
    frog_tongue = 629,
    frog_swallow = 630,
    tadpole_flop = 631,
    dolphin_jump = 632,
    squid_squirt = 633,
    glow_squid_squirt = 634,
    wolf_attack = 635,
    wolf_shake = 636,
    wolf_stop_shaking = 637,
    bat_takeoff = 638,
    parrot_imitate = 639,
    parrot_call = 640,
    bee_attack = 641,
    bee_sting = 642,
    bee_pollinate = 643,
    bee_grow = 644,
    hive_enter = 645,
    hive_exit = 646,
    hive_shear = 647,
    hive_bottle = 648,
    hive_edit = 649,
    armadillo_roll = 650,
    armadillo_land = 651,
    armadillo_peek = 652,
    armadillo_open = 653,
    armadillo_idle = 654,
    goat_lower = 655,
    goat_lift = 656,
    goat_prepare = 657,
    goat_impact = 658,
    goat_horn = 659,
    goat_jump = 660,
    goat_attack = 661,
    panda_attack = 662,
    panda_sneeze = 663,
    panda_prepare = 664,
    panda_chew = 665,
    panda_unhappy = 666,
    fox_attack = 667,
    fox_chew = 668,
    fox_spit = 669,
    fox_pick = 670,
    fox_dive = 671,
    rabbit_attack = 672,
    rabbit_hop = 673,
    rabbit_nibble = 674,
    bear_attack = 675,
    bear_warn = 676,
    sniffer_scent = 677,
    sniffer_sniff = 678,
    sniffer_search = 679,
    sniffer_dig = 680,
    sniffer_drop = 681,
    sniffer_rise = 682,
    sniffer_happy = 683,
    trader_drink = 684,
    trader_milk = 685,
    trader_hide = 686,
    trader_reveal = 687,
    frame_place = 688,
    frame_add = 689,
    frame_rotate = 690,
    frame_empty = 691,
    frame_break = 692,
    painting_place = 693,
    painting_break = 694,
    interact_use = 695,
    interact_hit = 696,
    giant_hurt = 697,
    creaking_hurt = 698,
    creaking_active = 699,
    creaking_rest = 700,
    creaking_watch = 701,
    creaking_release = 702,
    creaking_swing = 703,
    // c = 0 for a projectile. After a player_attack: 1 refused, 2 weak,
    // 3 strong, 4 sweep, 5 critical, 6 strong from a sprint.
    creaking_recoil = 704,
    creaking_crumble = 705,
    creaking_fell = 706,
    heart_call = 707,
    heart_hit = 708,
    heart_idle = 709,
    resin_grow = 710,
    eye_launch = 711,
    eye_burst = 712,
    eye_return = 713,
    soul_step = 714,
    mace_slam = 715,
    mace_bystander = 716,
    weapon_burst = 717,
    weapon_wind_block = 718,
    armor_thorns = 719,
    player_thorns = 720,
    armor_stand_hurt = 380,
    // ID, outcome (0 ignored, 1 wobble, 2 break, 3 break with
    // particles), direct strike / small / silent bits.
    stand_struck = 381,
    stand_position = 382,
    camel_hurt = 390,
    allay_hurt = 400,
    // Item projection uses packed coordinates and pitch, like cat_eat.
    allay_throw = 401,
    // Parent, new allay, silent flag.
    allay_copy = 402,
    // Item ID, collector ID, transferred count.
    mob_collect = 403,
    hoglin_hurt = 410,
    // Previous identity, replacement identity, original GroundSpecies in
    // the low byte and the audible pitch in the upper word (zero if silent).
    nether_conversion = 411,
    piglin_hurt = 420,
    piglin_jealous = 421,
    piglin_admire = 422,
    piglin_angry = 423,
    piglin_retreat = 424,
    piglin_brute_hurt = 430,
    zoglin_hurt = 440,
    // Same melee attribution and optional victim key as hostile_attack.
    hoglin_attack = 412,
    piglin_attack = 425,
    brute_attack = 431,
    zoglin_attack = 441,
    // Packed source position and float pitch as in skeleton_shoot.
    piglin_shot = 426,
    piglin_draw = 427,
    piglin_loaded = 428,
    piglin_idle = 429,
    piglin_draw_middle = 432,
    // a = resident ID, b = entity status, c = 0.
    resident_status = 302,
    // a = previous ID, b = replacement, low c = 1 cure or 2 infection.
    // Bit 8 suppresses the world event for a silent source.
    resident_conversion = 303,
    // a/b = participant key, c = merchant ID, pos = merchant feet.
    merchant_open = 304,
    merchant_closed = 305,
    merchant_trade = 306,
    // a = merchant, b = packed X/Z, c = packed Y and pitch. A
    // negative pitch requests a refusal and its magnitude is played.
    villager_talk = 307,
    // Same actor fields as merchant_trade. A selection or manual slot
    // move updates the window without granting an item or trade credit.
    merchant_slots = 308,
    // Item entity, resident, number collected. The stack change or
    // removal follows even when no observing player can see the pickup.
    resident_collect = 309,
    // Workstation position, resident and profession. Silent mobs skip it.
    resident_work = 310,
    // Breeze hits share ground combat fields. The next eight cues
    // use the positional projectile sound layout.
    breeze_hurt = 326,
    breeze_inhale = 327,
    breeze_jump = 328,
    breeze_land = 329,
    breeze_slide = 330,
    breeze_charge = 331,
    breeze_shoot = 332,
    breeze_deflect = 333,
    wind_throw = 334,
    // The current actor ID (zero if absent) or a player key in a/b.
    // c is the live projectile id, also the root of the impact.
    wind_source = 335,
    player_wind_source = 336,
    // Immediately before explosion. a is the charge, b selects the
    // breeze radius, c is zero. The explosion carries the exact center.
    wind_burst = 337,
    // Like fireball_deflected, with a distinct projectile family.
    wind_deflected = 338,
    // a is the charge, b the affected block before activation, c zero.
    // A wind action can ring, press, toggle or snuff but cannot mine.
    wind_block = 339,
    // a = TNT cart. b/c use the same eighth-block coordinates and
    // unit pitch as a projectile sound. Clients receive status 10.
    cart_primed = 250,
    // a = TNT cart. Before a victim b = the initiating entity (or
    // zero for a timer or impact), c = 0. Immediately before the
    // explosion b = nonnegative power as float bits, c = 1.
    cart_blast_source = 251,
    // Damage without a player swing. a = cart, b = nonnegative float
    // damage bits, c = 0. Destruction uses entity_removed instead.
    cart_damaged = 252,
    // a = TNT cart, b/c = owner of a burning projectile.
    player_cart_blast_source = 253,
    // Completed command block. a is the success count, b distinguishes
    // a starting block from a chain, c records the host setting.
    block_executed = 256,
    // Command block editor. a is the state and b/c identify the player.
    command_edited = 257,
    // Fields of a structure block or a jigsaw block that watchers must see.
    // a is the block state.
    editor_update = 740,
    // Answer of a structure block to the player who pressed a button. a is
    // the editor::Answer and b/c identify the player.
    editor_answer = 741,
    // (entity id, successes, execution enabled) at the command cart.
    cart_executed = 340,
    // (entity id, editor UUID high, low) after a permitted edit.
    cart_edited = 341,
    // Player seats. a = boat, b/c = player key. Removing the first
    // occupant shifts the remaining seat to the front.
    boat_board = 350,
    boat_leave = 351,
    // Non-player seats. a = boat, b = passenger, c = 0.
    boat_pickup = 352,
    boat_release = 353,
    // a = boat, b = previous and c = current paddle mask (left, right).
    boat_paddles = 354,
    // a = boat, b/c use the projectile sound coordinate and pitch layout.
    boat_paddle_land = 355,
    boat_paddle_water = 356,
    // Same damage and attack sound fields as cart_struck and cart_damaged.
    boat_struck = 357,
    boat_damaged = 358,
    // a = chest boat, b/c encode a slot change as for cart_slot_changed.
    boat_slot_changed = 359,
    // a = actor, b = kind, c = silent, baby, submerged, slime size at bit 8 and ground health at bit 32.
    command_kill = 364,
    // Full-precision feet before movement or a change of chunk.
    command_kill_origin = 365,
    // a = entity key, b = pending update delay, c = 0.
    command_effect = 366,
    // a = target for an attack, otherwise zero. b = zero.
    // c = contact_position with the conduit action and the sound origin.
    conduit_sound = 264,
    // a/b = player key. c = splash_effect::pack of the current level.
    conduit_power = 265,
    // a = placed state, b/c = placing player, who predicts the sound.
    conduit_place = 266,
    // a/b = new target UUID, c = 1 if present, zero when cleared.
    conduit_target = 267,
    // A change to the visible data of a trial spawner or vault.
    // a is the block state, b and c are zero.
    trial_update = 270,
    // a is a trial world event, b is the data, c is zero.
    trial_event = 271,
    // a is trial_event::Sound, b is the pitch in float bits, c is zero.
    trial_sound = 272,
    // A bad omen converted to a trial omen. a/b identify the player.
    // c is the number of 18000-tick periods.
    trial_omen = 273,
    // The fixed neutral cue 36 ticks before release, a = spawner id.
    ominous_item_ready = 320,
    // After the birth triple. a = spawner id and b = pitch in float bits.
    ominous_item_appears = 321,
    // a = spawner id, b = world event and c = data. A special projectile
    // sound precedes its birth. The final cue 3021 follows every birth.
    ominous_item_launch = 322,
    lingering_throw_sound = 323, // same encoding as arrow_shot_sound

    enderman_hurt = 198,
    enderman_projectile_hurt = 199,
    enderman_attack = 200, // a = attacker, b/c = player or both zero on an isolated swing
    // Two adjacent positions. a = subject, b = silent, c = contact_position
    // with code 1 at departure, 2 at arrival.
    enderman_teleport = 201,
    // pos = changed block, a = subject, b/c = carried state before/after.
    enderman_carry = 202,
    // A detonating crystal retires before its damage reaches observers.
    // Both records use a = crystal, b/c = causing player's key or zero.
    // The source repeats before a victim and the final explosion.
    crystal_detonation = 203,
    crystal_blast_source = 204,
    // Follows player_attack. a = crystal, b = accepted, c = strong hit.
    crystal_struck = 205,
    // a: accepted stacks, b: generated stacks, c: total accepted items.
    loot_granted = 186,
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
    // Precedes the hurt records of a `damage` command that names an attacker
    // or a type without records of its own. pos = victim's feet, a = damage
    // type (gameplay::Harm) and from bit 8 the attacking entity's ID, b/c =
    // the UUID of the attacker or zero. The blast of a bed or a respawn anchor
    // records bad_respawn_point, whose source is the block at pos.
    command_wound = 721,
    // A creature makes the sound of its kind at the start of its turn. pos =
    // its feet, a = creature, b/c = mob_voice::place and mob_voice::tone.
    mob_voice = 722,
    // Shears took the armor off a horse; the fields of saddle_shear.
    armor_shear = 725,
    // The cracks of a door that a creature beats at. pos = the cell of its
    // upper half, a = creature, b = 1 + stage 0 to 10, or 0 when they go.
    door_crack = 728,
};

// How the attacker of a mob_melee_source reached its victim. The root of
// the records is the attacker, but for the spikes of a guardian: they hurt
// whoever bites it, in the turn of the biter.
namespace mob_contact {
inline constexpr std::uint64_t blow = 0;
inline constexpr std::uint64_t sonic = 1; // paired with a warden_sonic
inline constexpr std::uint64_t beam = 2;  // the magic of a guardian, an animal_magic_hurt
} // namespace mob_contact

// In the low word of animal_arrow_sound.c only a magic or environment
// event can carry a cause. Magic with both source bits clear means poison.
namespace animal_arrow_event {
inline constexpr std::uint32_t fish_mask = 7U << 25;
inline constexpr std::uint32_t fish_silent = 1U << 28; // fish contacts only
[[nodiscard]] constexpr FishSpecies fish_species(std::uint64_t flags) noexcept {
    return static_cast<FishSpecies>((flags & fish_mask) >> 25);
}
[[nodiscard]] constexpr std::uint32_t fish_flags(FishSpecies species) noexcept {
    return static_cast<std::uint32_t>(species) << 25;
}
inline constexpr std::uint32_t wither = 1U << 11, instant_damage = 1U << 12;
inline constexpr std::uint32_t resisted = 1U << 13; // a positive hit fully reduced by Resistance
// Zombie and endermite both have species zero. Keep the zombie
// identity and its young bit in the sound even after removal.
inline constexpr std::uint32_t zombie = 1U << 19;
inline constexpr std::uint32_t drowned = 1U << 20; // always accompanied by zombie
inline constexpr std::uint32_t submerged = 1U << 21; // water contact at the hit, drowned only
// The original zombie bit routes all undead damage. The pair below
// identifies an adult skeleton in that branch.
inline constexpr std::uint32_t skeleton_mask = 3U << 22;
inline constexpr std::uint32_t zombified_piglin = 1U << 24; // always accompanied by zombie
inline constexpr std::uint32_t creeper = 1U << 29; // also uses the hostile marker (zombie)
inline constexpr std::uint32_t creeper_silent = 1U << 30;
inline constexpr std::uint32_t undead_silent = 1U << 31; // undead only, below packed Y coordinate
// Two unused values of the aquatic field are legal only with the
// hostile bit. The cave and ordinary forms cannot name a fish.
inline constexpr std::uint32_t spider_silent = 1U << 28;
// Aquatic code 7 with the hostile bit set reserves the two skeleton
// bits for GroundSpecies. Only wardens use all three incompatible
// drowned, submerged and piglin bits with a zero skeleton code.
// With bit 18 they identify endermen and slimes respectively.
inline constexpr std::uint32_t ground_marker = zombie | fish_mask;
inline constexpr std::uint32_t ground_silent = spider_silent;
inline constexpr std::uint32_t enderman_guard = ground_marker | (1U << 18);
inline constexpr std::uint32_t warden_guard = ground_marker | drowned | submerged | zombified_piglin;
// The two airborne forms use just one skeleton bit, plus independent
// markers that cannot select slimes, endermen or undead variants.
inline constexpr std::uint32_t airborne_guard = enderman_guard | submerged | zombified_piglin;
inline constexpr std::uint32_t blaze_guard = airborne_guard | (1U << 22);
inline constexpr std::uint32_t ghast_guard = airborne_guard | (2U << 22);
// Unlike the undead marker, these two combinations must not use bit 18.
inline constexpr std::uint32_t resident_guard = ground_marker | drowned | zombified_piglin;
inline constexpr std::uint32_t witch_guard = resident_guard | (1U << 22);
inline constexpr std::uint32_t cat_guard = resident_guard | (2U << 22);
// All skeleton bits without bit 18 separate this from the slime guard.
inline constexpr std::uint32_t breeze_guard = resident_guard | skeleton_mask;
// A slime uses the otherwise forbidden all-ones skeleton code together
// with bit 18, outside the four environment bits. A single change to
// either discriminator cannot masquerade as a fixed-size species.
inline constexpr std::uint32_t slime_guard = ground_marker | skeleton_mask | (1U << 18);
inline constexpr std::uint32_t magma_cube = drowned, small_slime = submerged;
[[nodiscard]] constexpr bool is_slime(std::uint64_t bits) noexcept {
    return (bits & slime_guard) == slime_guard &&
           (bits & (creeper_silent | undead_silent)) != (creeper_silent | undead_silent);
}
[[nodiscard]] constexpr std::uint32_t slime_flags(bool magma, bool small, bool silent) noexcept {
    return slime_guard | (magma ? magma_cube : 0) | (small ? small_slime : 0) | (silent ? ground_silent : 0);
}
// Neither legacy silent bit can occur on a ground contact. Requiring
// both leaves a five-bit code. The first twelve species already
// have dedicated encodings, so slots 0 through 11 encode 32 through 43.
// Bit 18 is free within this branch. It selects a second bank of 32
// species without changing any previously emitted sound or cause.
inline constexpr auto coded_bank = 1U << 18;
inline constexpr auto coded_guard = ground_marker | creeper_silent | undead_silent;
inline constexpr auto coded_mask = 31U << 20;
[[nodiscard]] constexpr GroundSpecies ground_species(std::uint64_t bits) noexcept {
    if ((bits & coded_guard) == coded_guard) {
        const auto slot = (bits & coded_mask) >> 20;
        const auto type = static_cast<GroundSpecies>(bits & coded_bank ? slot + 44 : slot < 12 ? slot + 32 : slot);
        return coded_species(type) ? type : GroundSpecies{};
    }
    if (is_slime(bits)) return bits & magma_cube ? GroundSpecies::magma_cube : GroundSpecies::slime;
    if ((bits & ground_marker) != ground_marker) return {};
    const auto tag = bits & (warden_guard | skeleton_mask | (1U << 18));
    if (tag == witch_guard) return GroundSpecies::witch;
    if (tag == breeze_guard) return GroundSpecies::breeze;
    if (tag == cat_guard) return GroundSpecies::cat;
    if (tag == blaze_guard) return GroundSpecies::blaze;
    if (tag == ghast_guard) return GroundSpecies::ghast;
    if (tag == warden_guard) return GroundSpecies::warden;
    if (bits & (1U << 18)) return (bits & skeleton_mask) ? GroundSpecies{} : GroundSpecies::enderman;
    const auto species = static_cast<GroundSpecies>((bits & skeleton_mask) >> 22);
    return ground_max_health(species) ? species : GroundSpecies{};
}
[[nodiscard]] constexpr std::uint32_t ground_flags(GroundSpecies species, bool silent) noexcept {
    if (!ground_max_health(species)) return UINT32_MAX;
    if (coded_species(species)) {
        const auto id = static_cast<std::uint32_t>(species);
        if (id >= 76) return UINT32_MAX;
        const auto code = id >= 44 ? coded_bank | ((id - 44) << 20) : (id << 20) & coded_mask;
        return coded_guard | code | (silent ? ground_silent : 0U);
    }
    if (species == GroundSpecies::witch) return witch_guard | (silent ? ground_silent : 0U);
    if (species == GroundSpecies::breeze) return breeze_guard | (silent ? ground_silent : 0U);
    if (species == GroundSpecies::cat) return cat_guard | (silent ? ground_silent : 0U);
    if (species == GroundSpecies::blaze) return blaze_guard | (silent ? ground_silent : 0U);
    if (species == GroundSpecies::ghast) return ghast_guard | (silent ? ground_silent : 0U);
    if (species == GroundSpecies::warden) return warden_guard | (silent ? ground_silent : 0U);
    if (species == GroundSpecies::enderman) return enderman_guard | (silent ? ground_silent : 0U);
    return ground_marker | (static_cast<std::uint32_t>(species) << 22) | (silent ? ground_silent : 0U);
}
[[nodiscard]] constexpr std::uint32_t spider_flags(bool cave, bool silent) noexcept {
    return zombie | ((cave ? 6U : 5U) << 25) | (silent ? spider_silent : 0U);
}
[[nodiscard]] constexpr bool is_spider(std::uint64_t flags) noexcept {
    const auto bits = flags & (zombie | fish_mask);
    return bits == spider_flags(false, false) || bits == spider_flags(true, false);
}
[[nodiscard]] constexpr bool is_cave_spider(std::uint64_t flags) noexcept {
    return (flags & (zombie | fish_mask)) == spider_flags(true, false);
}
[[nodiscard]] constexpr SkeletonSpecies skeleton_species(std::uint64_t flags) noexcept {
    return static_cast<SkeletonSpecies>((flags & skeleton_mask) >> 22);
}
[[nodiscard]] constexpr std::uint32_t skeleton_flags(SkeletonSpecies species) noexcept {
    if (species != SkeletonSpecies::none && !skeleton_species_valid(species)) return UINT32_MAX;
    return static_cast<std::uint32_t>(species) << 22;
}
enum class Environment : std::uint8_t {
    drown = 1, in_wall = 2, cactus = 3, hot_floor = 4,
    in_fire = 5, campfire = 6, freeze = 7, sweet_berry_bush = 8, lightning_bolt = 9, starve = 10, dry_out = 11,
    generic = 12,
    named = 13, // the preceding command_wound gives the type
};
[[nodiscard]] constexpr std::uint32_t environment_flags(Environment source) noexcept {
    return static_cast<std::uint32_t>(source) << 14;
}
[[nodiscard]] constexpr Environment environment(std::uint64_t c) noexcept {
    return static_cast<Environment>((c >> 14) & 15);
}
// An unused combination of the drowned and piglin bits plus bit 18
// identifies the two new undead species. The ordinary archer field
// is either clear (husk) or all ones (wither skeleton).
inline constexpr std::uint32_t variant_guard = zombie | drowned | zombified_piglin | (1U << 18);
[[nodiscard]] constexpr bool is_variant(std::uint64_t flags) noexcept {
    return (flags & variant_guard) == variant_guard && (flags & coded_guard) != coded_guard;
}
[[nodiscard]] constexpr std::uint32_t variant_flags(bool wither_skeleton) noexcept {
    return variant_guard | (wither_skeleton ? skeleton_mask : 0U);
}
[[nodiscard]] constexpr bool valid_source(TraceKind next, std::uint64_t c) noexcept {
    const auto victim = ground_species(c);
    if ((c & coded_guard) == coded_guard) {
        if (!coded_species(ground_species(c)) || (c & creeper)) return false;
        c &= ~std::uint64_t{coded_guard | coded_mask | coded_bank | 512U};
        c |= ground_flags(GroundSpecies::silverfish, false);
    }
    if (is_variant(c)) {
        if ((c & (fish_mask | fish_silent | creeper | creeper_silent | submerged)) ||
            ((c & skeleton_mask) && ((c & skeleton_mask) != skeleton_mask || (c & 512U)))) return false;
        c &= ~(std::uint64_t{variant_guard} | skeleton_mask);
        c |= zombie;
    }
    if (is_slime(c)) {
        // The two species bits have a different meaning on undead.
        // Normalize just the discriminator before the common checks.
        c &= ~(std::uint64_t{slime_guard} | magma_cube | small_slime);
        c |= ground_flags(GroundSpecies::silverfish, false);
    }
    if (resident_species(ground_species(c)) || ground_species(c) == GroundSpecies::breeze) {
        c &= ~std::uint64_t{resident_guard | skeleton_mask};
        c |= ground_flags(GroundSpecies::silverfish, false);
    }
    if (airborne_species(ground_species(c))) {
        c &= ~std::uint64_t{airborne_guard | skeleton_mask};
        c |= ground_flags(GroundSpecies::silverfish, false);
    }
    if (ground_species(c) == GroundSpecies::warden) {
        c &= ~std::uint64_t{warden_guard};
        c |= ground_flags(GroundSpecies::silverfish, false);
    }
    if (ground_species(c) == GroundSpecies::enderman) {
        c &= ~std::uint64_t{enderman_guard};
        c |= ground_flags(GroundSpecies::silverfish, false);
    }
    if ((c & resisted) && (c & 256)) return false;
    if ((c & ground_marker) == ground_marker) {
        if (ground_species(c) == GroundSpecies{} ||
            (c & (512U | drowned | submerged | zombified_piglin | creeper | creeper_silent | undead_silent))) return false;
    } else if (is_spider(c)) {
        if (c & (512U | drowned | submerged | skeleton_mask | zombified_piglin |
                 creeper | creeper_silent | undead_silent)) return false;
    } else if ((c & (fish_mask | fish_silent)) &&
               (!valid_fish_species(fish_species(c)) || (c & (zombie | 512U | 255U)))) return false;
    if ((c & zombie) && (c & 255)) return false;
    if ((c & drowned) && !(c & zombie)) return false;
    if ((c & submerged) && !(c & drowned)) return false;
    if ((c & zombified_piglin) && (!(c & zombie) || (c & (drowned | skeleton_mask)))) return false;
    if ((c & skeleton_mask) && (!(c & zombie) || (c & (512U | drowned | submerged)))) return false;
    if ((c & undead_silent) && (!(c & zombie) || (c & creeper))) return false;
    if ((c & creeper_silent) && !(c & creeper)) return false;
    if ((c & creeper) && (!(c & zombie) || (c & (512U | drowned | skeleton_mask | zombified_piglin)))) return false;
    constexpr auto actors = zombie | drowned | submerged | skeleton_mask | zombified_piglin | fish_mask | fish_silent |
                            creeper | creeper_silent | undead_silent;
    const auto cause = (static_cast<std::uint32_t>(c) & ~actors) >> 14;
    const auto source = c & (wither | instant_damage);
    if (next == TraceKind::animal_environment_hurt) {
        using enum Environment;
        const auto reason = static_cast<Environment>(cause);
        if (source || reason < drown || reason > named) return false;
        // Two causes belong to a turn of their own: a vex outlives its
        // time, and an axolotl or a dolphin leaves the water.
        if (reason == starve) return victim == GroundSpecies::vex;
        if (reason == dry_out) return victim == GroundSpecies::axolotl || victim == GroundSpecies::dolphin;
        return true;
    }
    if (cause) return false;
    if (next == TraceKind::animal_magic_hurt) return source != (wither | instant_damage);
    return !source && (next == TraceKind::animal_arrow_burn || next == TraceKind::animal_lava_hurt ||
                       next == TraceKind::player_arrow_source || next == TraceKind::piercing_arrow_source ||
                       next == TraceKind::wind_source || next == TraceKind::player_wind_source ||
                       next == TraceKind::llama_spit_hit || next == TraceKind::player_spit_hit ||
                       next == TraceKind::skull_source || next == TraceKind::player_skull_source ||
                       next == TraceKind::bullet_source || next == TraceKind::player_bullet_source ||
                       next == TraceKind::skull_blast_source || next == TraceKind::player_skull_blast_source ||
                       next == TraceKind::fireball_source || next == TraceKind::player_fireball_source ||
                       next == TraceKind::fireball_blast_source || next == TraceKind::player_fireball_blast_source ||
                       next == TraceKind::dragon_cloud_source || next == TraceKind::player_dragon_cloud_source ||
                       next == TraceKind::player_splash_source || next == TraceKind::witch_splash_source ||
                       next == TraceKind::fang_strike || next == TraceKind::fang_hurt ||
                       next == TraceKind::firework_damage_source ||
                       next == TraceKind::skeleton_arrow_source || next == TraceKind::snowball_mob_source ||
                       next == TraceKind::pufferfish_mob_source ||
                       next == TraceKind::trident_damage_source || next == TraceKind::drowned_trident_source ||
                       next == TraceKind::creeper_blast_source || next == TraceKind::wither_blast_source ||
                       next == TraceKind::crystal_blast_source ||
                       next == TraceKind::cart_blast_source || next == TraceKind::player_cart_blast_source ||
                       next == TraceKind::mob_melee_source);
}
}

// Bits 0-30 count sleepers. Bits 32-62 give the threshold, or zero
// when no progress message is due. The top bit marks entry.
namespace sleep_event {
inline constexpr std::uint64_t entered = 1ULL << 63, count_mask = 0x7fffffff;
} // namespace sleep_event

namespace spawn_feedback {
inline constexpr std::uint64_t changed = 1, daylight = 2, occupied = 4, too_far = 8, obstructed = 16,
                                unsafe = 32;
} // namespace spawn_feedback

// player_strike flags. The high 32 bits carry the damage indicator count.
enum class WardenSound : std::uint8_t {
    emerge = 1, dig, listen, listen_angry, sniff, roar, attack, charge, boom, notice, agitated
};

namespace slime_sound {
enum class Action : std::uint8_t { jump, land, attack };
[[nodiscard]] constexpr std::uint64_t pack(std::uint8_t size, bool magma, Action action) noexcept {
    return size | (std::uint64_t{magma} << 7) | (static_cast<std::uint64_t>(action) << 8);
}
[[nodiscard]] constexpr bool valid(std::uint64_t flags) noexcept {
    return (flags & 127) && (flags >> 8) <= static_cast<unsigned>(Action::attack);
}
} // namespace slime_sound

namespace strike {
inline constexpr std::uint64_t fish_mask = 7ULL << 29;
inline constexpr std::uint64_t fish_silent = 1ULL << 25; // fish contacts only
[[nodiscard]] constexpr FishSpecies fish_species(std::uint64_t flags) noexcept {
    return static_cast<FishSpecies>((flags & fish_mask) >> 29);
}
[[nodiscard]] constexpr std::uint64_t fish_flags(FishSpecies species) noexcept {
    return static_cast<std::uint64_t>(species) << 29;
}
inline constexpr std::uint64_t hit = 1, fresh = 2, killed = 4, critical = 8, strong = 16, sprint = 32, sweep = 64,
                               secondary = 128, enchanted = 256, blocked = 512, disabled = 1024, thorns = 2048,
                               impulse = 4096, knockback = 8192; // a primary hit applied extra knockback, ending the sprint
inline constexpr std::uint64_t resisted = 1ULL << 14; // animal strikes only, with unchanged health
// Neither record has space in common. Animal strikes have no shield
// response and player strikes do not encode the resisted flag.
inline constexpr std::uint64_t mob_smash = blocked;
inline constexpr std::uint64_t player_smash = resisted;
inline constexpr std::uint64_t unnoticed = 1ULL << 15; // player strikes only: blocked soon after another hit
inline constexpr std::uint64_t drowned = 1ULL << 15; // hostile_hurt only
inline constexpr std::uint64_t submerged = 1ULL << 25; // water contact at the hit, drowned only
inline constexpr std::uint64_t skeleton_mask = 3ULL << 26;
inline constexpr std::uint64_t zombified_piglin = 1ULL << 28; // hostile_hurt only
// In hostile_hurt, bits 29 and 31 always travel together. Neither
// value of the silent flag yields a fish species in fish_hurt.
inline constexpr std::uint64_t creeper = 1ULL << 29;
inline constexpr std::uint64_t creeper_silent = 1ULL << 30;
inline constexpr std::uint64_t creeper_guard = 1ULL << 31;
// Bit 11 is scoped to hostile_hurt here. Player records retain the thorns flag.
inline constexpr std::uint64_t undead_silent = 1ULL << 11;
// Only event 187 can pair these otherwise incompatible bits. Keep
// both archer bits for wither skeletons and neither for husks.
inline constexpr std::uint64_t variant_guard = drowned | zombified_piglin | creeper_guard;
[[nodiscard]] constexpr std::uint64_t variant_flags(bool wither_skeleton) noexcept {
    return variant_guard | (wither_skeleton ? skeleton_mask : 0ULL);
}
// Bits 15 and 28 together are invalid on every undead strike.
// Require both on spider_hurt to prevent relabelling older hits.
inline constexpr std::uint64_t spider = (1ULL << 15) | (1ULL << 28);
inline constexpr std::uint64_t spider_silent = 1ULL << 25;
inline constexpr std::uint64_t cave_spider = 1ULL << 26;
// Bit 27 is forbidden on spider hits and the guard requires their
// otherwise invalid pair of undead flags as well. The event and bit 26
// must independently name the same species.
inline constexpr std::uint64_t ground_guard = spider | (1ULL << 27);
inline constexpr std::uint64_t ground_silent = spider_silent;
inline constexpr std::uint64_t iron_golem = 1ULL << 26;
// Endermen require both high bits as well as the ground marker and
// a distinct event. Neither high bit alone extends the health range.
inline constexpr std::uint64_t enderman = 3ULL << 30;
inline constexpr std::uint64_t blaze = 3ULL << 29;
inline constexpr std::uint64_t ghast = 5ULL << 29;
inline constexpr std::uint64_t witch = (2ULL << 29) | iron_golem;
inline constexpr std::uint64_t cat = (4ULL << 29) | iron_golem;
inline constexpr std::uint64_t breeze = (1ULL << 29) | iron_golem;
// A coded species occupies the low seven bits of the otherwise empty
// livestock byte, never the top bit which distinguishes a slime.
inline constexpr std::uint64_t coded_guard = ground_guard | (7ULL << 29);
inline constexpr std::uint64_t coded_mask = 127ULL << 16;
// Only warden_hurt admits all three high bits and the golem bit.
inline constexpr std::uint64_t warden = (7ULL << 29) | iron_golem;
// Dedicated slime_hurt records carry the multiplier in the old
// livestock byte. The top bit of this byte is always set.
inline constexpr std::uint64_t slime_guard = ground_guard | (1ULL << 29) | (1ULL << 23);
inline constexpr std::uint64_t slime_size_mask = 127ULL << 16;
inline constexpr std::uint64_t magma_cube = iron_golem;
[[nodiscard]] constexpr std::uint64_t slime_flags(std::uint8_t size, bool magma, bool silent) noexcept {
    if (!size || size > 127) return UINT64_MAX;
    return slime_guard | (std::uint64_t{size} << 16) | (magma ? magma_cube : 0) | (silent ? ground_silent : 0);
}
[[nodiscard]] constexpr std::uint8_t slime_size(std::uint64_t flags) noexcept {
    return static_cast<std::uint8_t>((flags & slime_size_mask) >> 16);
}
[[nodiscard]] constexpr TraceKind equipment_hit(GroundSpecies species) noexcept {
    if (species == GroundSpecies::horse) return TraceKind::horse_hurt;
    if (species == GroundSpecies::armor_stand) return TraceKind::armor_stand_hurt;
    if (species == GroundSpecies::camel) return TraceKind::camel_hurt;
    if (species == GroundSpecies::allay) return TraceKind::allay_hurt;
    if (species == GroundSpecies::hoglin) return TraceKind::hoglin_hurt;
    if (species == GroundSpecies::piglin) return TraceKind::piglin_hurt;
    if (species == GroundSpecies::piglin_brute) return TraceKind::piglin_brute_hurt;
    if (species == GroundSpecies::zoglin) return TraceKind::zoglin_hurt;
    if (species == GroundSpecies::strider) return TraceKind::strider_hurt;
    if (species == GroundSpecies::donkey) return TraceKind::donkey_hurt;
    if (species == GroundSpecies::mule) return TraceKind::mule_hurt;
    if (species == GroundSpecies::skeleton_horse) return TraceKind::skeleton_horse_hurt;
    if (species == GroundSpecies::zombie_horse) return TraceKind::zombie_horse_hurt;
    if (species == GroundSpecies::llama) return TraceKind::llama_hurt;
    if (species == GroundSpecies::trader_llama) return TraceKind::trader_llama_hurt;
    if (species == GroundSpecies::happy_ghast) return TraceKind::happy_ghast_hurt;
    if (species == GroundSpecies::giant) return TraceKind::giant_hurt;
    if (species == GroundSpecies::creaking) return TraceKind::creaking_hurt;
    if (species == GroundSpecies::bat) return TraceKind::bat_hurt;
    if (species == GroundSpecies::parrot) return TraceKind::parrot_hurt;
    if (species == GroundSpecies::wolf) return TraceKind::wolf_hurt;
    if (species == GroundSpecies::ocelot) return TraceKind::ocelot_hurt;
    if (species == GroundSpecies::turtle) return TraceKind::turtle_hurt;
    if (species == GroundSpecies::squid) return TraceKind::squid_hurt;
    if (species == GroundSpecies::glow_squid) return TraceKind::glow_squid_hurt;
    if (species == GroundSpecies::dolphin) return TraceKind::dolphin_hurt;
    if (species == GroundSpecies::axolotl) return TraceKind::axolotl_hurt;
    if (species == GroundSpecies::frog) return TraceKind::frog_hurt;
    if (species == GroundSpecies::tadpole) return TraceKind::tadpole_hurt;
    if (species == GroundSpecies::bee) return TraceKind::bee_hurt;
    if (species == GroundSpecies::armadillo) return TraceKind::armadillo_hurt;
    if (species == GroundSpecies::goat) return TraceKind::goat_hurt;
    if (species == GroundSpecies::panda) return TraceKind::panda_hurt;
    if (species == GroundSpecies::fox) return TraceKind::fox_hurt;
    if (species == GroundSpecies::rabbit) return TraceKind::rabbit_hurt;
    if (species == GroundSpecies::polar_bear) return TraceKind::polar_bear_hurt;
    if (species == GroundSpecies::mooshroom) return TraceKind::mooshroom_hurt;
    if (species == GroundSpecies::sniffer) return TraceKind::sniffer_hurt;
    if (species == GroundSpecies::wandering_trader) return TraceKind::wandering_trader_hurt;
    if (species == GroundSpecies::wither) return TraceKind::wither_hurt;
    if (species == GroundSpecies::snow_golem) return TraceKind::snow_golem_hurt;
    if (species == GroundSpecies::shulker) return TraceKind::shulker_hurt;
    if (species == GroundSpecies::guardian) return TraceKind::guardian_hurt;
    if (species == GroundSpecies::elder_guardian) return TraceKind::elder_guardian_hurt;
    if (species == GroundSpecies::phantom) return TraceKind::phantom_hurt;
    if (species == GroundSpecies::pillager) return TraceKind::pillager_hurt;
    if (species == GroundSpecies::vindicator) return TraceKind::vindicator_hurt;
    if (species == GroundSpecies::evoker) return TraceKind::evoker_hurt;
    if (species == GroundSpecies::ravager) return TraceKind::ravager_hurt;
    if (species == GroundSpecies::vex) return TraceKind::vex_hurt;
    if (species == GroundSpecies::illusioner) return TraceKind::illusioner_hurt;
    return {};
}
[[nodiscard]] constexpr GroundSpecies ground_species(TraceKind kind) noexcept {
    if (kind == TraceKind::silverfish_hurt) return GroundSpecies::silverfish;
    if (kind == TraceKind::iron_golem_hurt) return GroundSpecies::iron_golem;
    if (kind == TraceKind::enderman_hurt) return GroundSpecies::enderman;
    if (kind == TraceKind::witch_hurt) return GroundSpecies::witch;
    if (kind == TraceKind::horse_hurt) return GroundSpecies::horse;
    if (kind == TraceKind::armor_stand_hurt) return GroundSpecies::armor_stand;
    if (kind == TraceKind::camel_hurt) return GroundSpecies::camel;
    if (kind == TraceKind::allay_hurt) return GroundSpecies::allay;
    if (kind == TraceKind::hoglin_hurt) return GroundSpecies::hoglin;
    if (kind == TraceKind::piglin_hurt) return GroundSpecies::piglin;
    if (kind == TraceKind::piglin_brute_hurt) return GroundSpecies::piglin_brute;
    if (kind == TraceKind::zoglin_hurt) return GroundSpecies::zoglin;
    if (kind == TraceKind::strider_hurt) return GroundSpecies::strider;
    if (kind == TraceKind::donkey_hurt) return GroundSpecies::donkey;
    if (kind == TraceKind::mule_hurt) return GroundSpecies::mule;
    if (kind == TraceKind::skeleton_horse_hurt) return GroundSpecies::skeleton_horse;
    if (kind == TraceKind::zombie_horse_hurt) return GroundSpecies::zombie_horse;
    if (kind == TraceKind::llama_hurt) return GroundSpecies::llama;
    if (kind == TraceKind::trader_llama_hurt) return GroundSpecies::trader_llama;
    if (kind == TraceKind::happy_ghast_hurt) return GroundSpecies::happy_ghast;
    if (kind == TraceKind::giant_hurt) return GroundSpecies::giant;
    if (kind == TraceKind::creaking_hurt) return GroundSpecies::creaking;
    if (kind == TraceKind::bat_hurt) return GroundSpecies::bat;
    if (kind == TraceKind::parrot_hurt) return GroundSpecies::parrot;
    if (kind == TraceKind::wolf_hurt) return GroundSpecies::wolf;
    if (kind == TraceKind::ocelot_hurt) return GroundSpecies::ocelot;
    if (kind == TraceKind::turtle_hurt) return GroundSpecies::turtle;
    if (kind == TraceKind::squid_hurt) return GroundSpecies::squid;
    if (kind == TraceKind::glow_squid_hurt) return GroundSpecies::glow_squid;
    if (kind == TraceKind::dolphin_hurt) return GroundSpecies::dolphin;
    if (kind == TraceKind::axolotl_hurt) return GroundSpecies::axolotl;
    if (kind == TraceKind::frog_hurt) return GroundSpecies::frog;
    if (kind == TraceKind::tadpole_hurt) return GroundSpecies::tadpole;
    if (kind == TraceKind::bee_hurt) return GroundSpecies::bee;
    if (kind == TraceKind::armadillo_hurt) return GroundSpecies::armadillo;
    if (kind == TraceKind::goat_hurt) return GroundSpecies::goat;
    if (kind == TraceKind::panda_hurt) return GroundSpecies::panda;
    if (kind == TraceKind::fox_hurt) return GroundSpecies::fox;
    if (kind == TraceKind::rabbit_hurt) return GroundSpecies::rabbit;
    if (kind == TraceKind::polar_bear_hurt) return GroundSpecies::polar_bear;
    if (kind == TraceKind::mooshroom_hurt) return GroundSpecies::mooshroom;
    if (kind == TraceKind::sniffer_hurt) return GroundSpecies::sniffer;
    if (kind == TraceKind::wandering_trader_hurt) return GroundSpecies::wandering_trader;
    if (kind == TraceKind::wither_hurt) return GroundSpecies::wither;
    if (kind == TraceKind::snow_golem_hurt) return GroundSpecies::snow_golem;
    if (kind == TraceKind::shulker_hurt) return GroundSpecies::shulker;
    if (kind == TraceKind::guardian_hurt) return GroundSpecies::guardian;
    if (kind == TraceKind::elder_guardian_hurt) return GroundSpecies::elder_guardian;
    if (kind == TraceKind::phantom_hurt) return GroundSpecies::phantom;
    if (kind == TraceKind::pillager_hurt) return GroundSpecies::pillager;
    if (kind == TraceKind::vindicator_hurt) return GroundSpecies::vindicator;
    if (kind == TraceKind::evoker_hurt) return GroundSpecies::evoker;
    if (kind == TraceKind::ravager_hurt) return GroundSpecies::ravager;
    if (kind == TraceKind::vex_hurt) return GroundSpecies::vex;
    if (kind == TraceKind::illusioner_hurt) return GroundSpecies::illusioner;
    if (kind == TraceKind::villager_hurt) return GroundSpecies::villager;
    if (kind == TraceKind::zombie_villager_hurt) return GroundSpecies::zombie_villager;
    if (kind == TraceKind::breeze_hurt) return GroundSpecies::breeze;
    if (kind == TraceKind::cat_hurt) return GroundSpecies::cat;
    if (kind == TraceKind::blaze_hurt) return GroundSpecies::blaze;
    if (kind == TraceKind::ghast_hurt) return GroundSpecies::ghast;
    if (kind == TraceKind::warden_hurt) return GroundSpecies::warden;
    return {};
}
[[nodiscard]] constexpr std::uint64_t ground_flags(GroundSpecies species, bool silent) noexcept {
    if (!ground_max_health(species)) return UINT64_MAX;
    if (coded_species(species))
        return coded_guard | (static_cast<std::uint64_t>(species) << 16) | (silent ? ground_silent : 0);
    if (species == GroundSpecies::witch) return ground_guard | witch | (silent ? ground_silent : 0);
    if (species == GroundSpecies::breeze) return ground_guard | breeze | (silent ? ground_silent : 0);
    if (species == GroundSpecies::cat) return ground_guard | cat | (silent ? ground_silent : 0);
    if (species == GroundSpecies::blaze) return ground_guard | blaze | (silent ? ground_silent : 0);
    if (species == GroundSpecies::ghast) return ground_guard | ghast | (silent ? ground_silent : 0);
    if (species == GroundSpecies::warden) return ground_guard | warden | (silent ? ground_silent : 0);
    return ground_guard | (species == GroundSpecies::iron_golem ? iron_golem : 0) |
           (species == GroundSpecies::enderman ? enderman : 0) | (silent ? ground_silent : 0);
}
[[nodiscard]] constexpr SkeletonSpecies skeleton_species(std::uint64_t flags) noexcept {
    return static_cast<SkeletonSpecies>((flags & skeleton_mask) >> 26);
}
[[nodiscard]] constexpr std::uint64_t skeleton_flags(SkeletonSpecies species) noexcept {
    if (species != SkeletonSpecies::none && !skeleton_species_valid(species)) return UINT64_MAX;
    return static_cast<std::uint64_t>(species) << 26;
}
} // namespace strike

// Keep both encodings injective and make the sound decoder check
// every fixed-size species, including the legacy hostile forms.
static_assert([] {
    using enum GroundSpecies;
    constexpr GroundSpecies types[]{silverfish, iron_golem, enderman, warden, blaze, ghast, witch, cat,
                                    breeze, villager, zombie_villager, horse, armor_stand, camel, allay,
                                    hoglin, piglin, piglin_brute, zoglin, strider,
                                    donkey, mule, skeleton_horse, zombie_horse, llama, trader_llama, happy_ghast,
                                    pillager, vindicator, evoker, ravager, vex, illusioner,
                                    wither, snow_golem, shulker, guardian, elder_guardian, phantom,
                                    bat, parrot, wolf, ocelot, turtle, squid,
                                    glow_squid, dolphin, axolotl, frog, tadpole, bee,
                                    armadillo, goat, panda, fox, rabbit, polar_bear,
                                    mooshroom, sniffer, wandering_trader, giant, creaking};
    for (auto type : types) {
        for (bool silent : {false, true}) {
            const auto sound = animal_arrow_event::ground_flags(type, silent);
            const auto strike_flags = strike::ground_flags(type, silent);
            if (equipped_species(type) && strike::ground_species(strike::equipment_hit(type)) != type) return false;
            if (animal_arrow_event::ground_species(sound) != type ||
                !animal_arrow_event::valid_source(TraceKind::player_arrow_source, sound) ||
                animal_arrow_event::is_spider(sound) || animal_arrow_event::is_variant(sound) ||
                (strike_flags & strike::slime_guard) == strike::slime_guard) return false;
            for (auto other : types)
                for (bool quiet : {false, true}) {
                    if (type == other && silent == quiet) continue;
                    if (sound == animal_arrow_event::ground_flags(other, quiet) ||
                        strike_flags == strike::ground_flags(other, quiet)) return false;
                }
        }
    }
    return true;
}());

// The low byte is gameplay::Harm. Only a fresh impact or a death
// requires presentation, including a lethal second hit in the cooldown.
// Arrow impacts also carry the hurt animation angle as a float in
// the high word. A blocked shot is reported without losing health.
namespace hurt_event {
inline constexpr std::uint64_t fresh = 1 << 8, killed = 1 << 9, long_fall = 1 << 10, big_fall = 1 << 11;
inline constexpr std::uint64_t sound_only = 1 << 12; // a landing with fallDamage disabled
inline constexpr std::uint64_t impulse = 1 << 13; // an arrow hit followed by player_impulse
inline constexpr std::uint64_t blocked = 1 << 14; // shield reflected the incoming arrow
inline constexpr std::uint64_t unnoticed = 1 << 15; // blocked so soon after another hit that nobody hears of it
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

namespace pufferfish_sound {
[[nodiscard]] constexpr std::uint64_t pack(std::uint8_t stage, float pitch) noexcept {
    return stage | (std::uint64_t{std::bit_cast<std::uint32_t>(pitch)} << 32);
}
[[nodiscard]] constexpr float pitch(std::uint64_t c) noexcept {
    return std::bit_cast<float>(static_cast<std::uint32_t>(c >> 32));
}
[[nodiscard]] constexpr bool valid(std::uint64_t prior, std::uint64_t c) noexcept {
    const auto stage = static_cast<std::uint32_t>(c);
    return prior <= 2 && stage <= 2 && (prior == stage + 1 || stage == prior + 1) &&
           pitch(c) >= .8f && pitch(c) <= 1.2f;
}
}

namespace pufferfish_poison {
inline constexpr std::uint64_t silent = 1ULL << 20;
// A sting can trigger the game event without updating a stronger
// visible effect. The packed level still describes the current top.
inline constexpr std::uint64_t unchanged = 1ULL << 21;
}

// Sounds the rules play (sound_played), whatever the protocol's sound ids.
enum class SoundEvent : std::uint8_t {
    beacon_activate = 1,
    beacon_ambient = 2,
    beacon_deactivate = 3,
    beacon_power_select = 4,
    flint_and_steel_use = 5,
    pumpkin_carve = 6,
    fire_charge_use = 7,
    // The block bits 8-31 name (its registry index) gives the sound of these.
    block_placed = 8,
    block_opened = 9, // doors, trapdoors, fence gates and containers
    block_closed = 10,
    block_pressed = 11, // buttons and pressure plates
    block_released = 12,
    lever_click = 13,
    comparator_click = 14,
    composter_empty = 15,
    composter_ready = 16,
    bookshelf_insert = 17,
    bookshelf_insert_enchanted = 18,
    bookshelf_pickup = 19,
    bookshelf_pickup_enchanted = 20,
    book_put = 21,
    berries_pick = 22, // from the block that bits 8-31 name
    tnt_primed = 23,
    anchor_charge = 24,
    compass_lock = 25,
    plant_crop = 26,
    turtle_egg_break = 27,
    piston_extend = 28,
    piston_contract = 29,
    zombie_destroy_egg = 30,
};

struct TraceRecord {
    OrderKey key;
    TraceKind kind{};
    BlockPos pos;
    std::uint64_t a{}, b{}, c{};
    DimensionId dimension{}; // the level of `pos` (and of the entity or chunk the record names)
    bool operator==(const TraceRecord&) const = default;
};

namespace fireball_event {
[[nodiscard]] constexpr bool bullet(TraceKind kind) noexcept {
    return kind == TraceKind::bullet_source || kind == TraceKind::player_bullet_source;
}
[[nodiscard]] constexpr bool skull(TraceKind kind) noexcept {
    return kind == TraceKind::skull_source || kind == TraceKind::player_skull_source;
}
[[nodiscard]] constexpr bool skull_blast(TraceKind kind) noexcept {
    return kind == TraceKind::skull_blast_source || kind == TraceKind::player_skull_blast_source;
}
[[nodiscard]] constexpr bool spit(TraceKind kind) noexcept {
    return kind == TraceKind::llama_spit_hit || kind == TraceKind::player_spit_hit;
}
[[nodiscard]] constexpr bool player(TraceKind kind) noexcept {
    return kind == TraceKind::player_fireball_source || kind == TraceKind::player_fireball_blast_source ||
           kind == TraceKind::player_dragon_cloud_source || kind == TraceKind::player_spit_hit ||
           kind == TraceKind::player_skull_source || kind == TraceKind::player_skull_blast_source ||
           kind == TraceKind::player_bullet_source;
}
[[nodiscard]] constexpr bool blast(TraceKind kind) noexcept {
    return skull_blast(kind) || kind == TraceKind::fireball_blast_source || kind == TraceKind::player_fireball_blast_source;
}
[[nodiscard]] constexpr bool cloud(TraceKind kind) noexcept {
    return kind == TraceKind::dragon_cloud_source || kind == TraceKind::player_dragon_cloud_source;
}
[[nodiscard]] constexpr bool source(TraceKind kind) noexcept {
    return kind == TraceKind::fireball_source || kind == TraceKind::player_fireball_source ||
           blast(kind) || cloud(kind) || spit(kind) || bullet(kind) || skull(kind);
}
[[nodiscard]] constexpr bool valid(const TraceRecord& e) noexcept {
    if ((bullet(e.kind) || skull(e.kind) || skull_blast(e.kind)) &&
        (e.c == UINT64_MAX || (!player(e.kind) && e.a == UINT64_MAX))) return false;
    if (spit(e.kind) && (e.c == UINT64_MAX || (!player(e.kind) && (!e.a || e.a == UINT64_MAX)))) return false;
    return source(e.kind) && e.key.phase == Phase::entities && e.c && e.key.root == e.c &&
           (player(e.kind) ? (e.a || e.b) : (!e.b && e.a != e.c));
}
[[nodiscard]] constexpr float yaw(const TraceRecord& e) noexcept {
    return std::bit_cast<float>(static_cast<std::uint32_t>(e.b >> 32));
}
[[nodiscard]] constexpr float pitch(const TraceRecord& e) noexcept {
    return std::bit_cast<float>(static_cast<std::uint32_t>(e.b));
}
[[nodiscard]] constexpr bool deflected(const TraceRecord& attack, const TraceRecord& e) noexcept {
    auto next = attack.key;
    ++next.seq;
    return attack.kind == TraceKind::player_attack && (attack.a || attack.b) &&
           attack.key.phase == Phase::commands && e.dimension == attack.dimension &&
           e.key == next && e.kind == TraceKind::fireball_deflected && e.a && e.a != UINT64_MAX &&
           (e.b & 0x7f80000000000000ULL) != 0x7f80000000000000ULL &&
           pitch(e) >= -90.f && pitch(e) <= 90.f && e.c <= 1;
}
[[nodiscard]] constexpr bool detonation(const TraceRecord& e, const TraceRecord& blast) noexcept {
    auto next = e.key;
    ++next.seq;
    return e.kind == TraceKind::fireball_detonation && e.key.phase == Phase::entities && e.a &&
           e.key.root == e.a && e.b <= 8 && e.c <= 1 && blast.kind == TraceKind::explosion &&
           next == blast.key && e.pos == blast.pos && e.dimension == blast.dimension;
}
} // namespace fireball_event

namespace wind_event {
[[nodiscard]] constexpr bool source(TraceKind kind) noexcept {
    return kind == TraceKind::wind_source || kind == TraceKind::player_wind_source;
}
[[nodiscard]] constexpr bool valid(const TraceRecord& e) noexcept {
    return source(e.kind) && e.key.phase == Phase::entities && e.c && e.c != UINT64_MAX && e.key.root == e.c &&
           (e.kind == TraceKind::player_wind_source ? (e.a || e.b) : (!e.b && e.a != e.c && e.a != UINT64_MAX));
}
[[nodiscard]] constexpr bool burst(const TraceRecord& e, const TraceRecord& blast) noexcept {
    auto next = e.key;
    ++next.seq;
    return e.kind == TraceKind::wind_burst && e.key.phase == Phase::entities && e.a && e.a != UINT64_MAX &&
           e.key.root == e.a && e.b <= 1 && !e.c && blast.kind == TraceKind::explosion &&
           next == blast.key && e.pos == blast.pos && e.dimension == blast.dimension;
}
[[nodiscard]] constexpr bool deflected(const TraceRecord& attack, TraceRecord e) noexcept {
    if (e.kind != TraceKind::wind_deflected) return false;
    e.kind = TraceKind::fireball_deflected;
    return fireball_event::deflected(attack, e);
}
} // namespace wind_event

// The record with which a blow, a projectile or a blast wounds a victim
// belongs to the kind of the victim alone. Any creature can be struck by
// any other, so no pair of kinds is refused here.
[[nodiscard]] constexpr bool contact_wound(std::uint64_t victim, TraceKind hurt) noexcept {
    using enum TraceKind;
    namespace cue = animal_arrow_event;
    const auto species = cue::ground_species(victim);
    if (slime_species(species)) return hurt == slime_projectile_hurt;
    if (coded_species(species) || airborne_species(species) || resident_species(species) || species == GroundSpecies::breeze)
        return strike::ground_species(hurt) == species;
    if (species == GroundSpecies::warden) return hurt == warden_projectile_hurt;
    if (species == GroundSpecies::enderman) return hurt == enderman_projectile_hurt;
    if (species != GroundSpecies{})
        return hurt == (species == GroundSpecies::iron_golem ? iron_golem_projectile_hurt : silverfish_projectile_hurt);
    if (cue::is_spider(victim)) return hurt == spider_projectile_hurt;
    if (cue::is_variant(victim)) return hurt == undead_variant_projectile_hurt;
    if (victim & cue::zombie) return hurt == hostile_projectile_hurt;
    if (victim & cue::fish_mask) return hurt == fish_projectile_hurt;
    return hurt == (victim & 255 ? animal_arrow_hurt : endermite_projectile_hurt);
}

namespace mob_contact {
[[nodiscard]] constexpr bool spikes(const TraceRecord& source) noexcept {
    return source.c == blow && source.key.root == source.b;
}
} // namespace mob_contact

// A non-player melee hit uses the same damage payload as a projectile.
// Confirm both adjacent records before selecting a living attacker as the
// direct source. The source carries neither a player key nor a projectile.
[[nodiscard]] constexpr bool mob_melee_group(const TraceRecord& sound, const TraceRecord& source,
                                              const TraceRecord& hurt,
                                              const TraceRecord* warden = nullptr) noexcept {
    using enum TraceKind;
    if (source.c > mob_contact::beam || (source.c == mob_contact::sonic && !warden) ||
        (source.c == mob_contact::beam && warden)) return false;
    if (warden) {
        if (warden->kind != (source.c == mob_contact::sonic ? warden_sonic : warden_attack) ||
            warden->dimension != source.dimension || warden->a != source.a ||
            warden->b != source.b || warden->c || !sound.key.seq) return false;
        auto first = sound.key;
        --first.seq;
        if (first != warden->key) return false;
    }
    if (sound.kind != animal_arrow_sound || source.kind != mob_melee_source ||
        source.key.phase != Phase::entities || !source.a || !source.b ||
        (source.a != source.key.root && (warden || !mob_contact::spikes(source))) || source.a == source.b || sound.a != source.b || hurt.a != source.b ||
        sound.pos != source.pos || hurt.pos != source.pos || sound.dimension != source.dimension ||
        hurt.dimension != source.dimension || source.key.seq == UINT32_MAX || !source.key.seq ||
        !animal_arrow_event::valid_source(source.kind, sound.c)) return false;
    auto previous = source.key;
    auto next = source.key;
    --previous.seq;
    ++next.seq;
    if (sound.key != previous || hurt.key != next) return false;
    // One warden does not strike another.
    if (warden && hurt.kind == warden_projectile_hurt) return false;
    return source.c == mob_contact::beam ? hurt.kind == animal_magic_hurt : contact_wound(sound.c, hurt.kind);
}

// Feedback must belong to the same successful appearance. In particular,
// an entity load, an earlier command or an ID reused in another level cannot
// supply the body or position for this cue.
[[nodiscard]] constexpr bool appearance_with_feedback(std::span<const TraceRecord> group) noexcept {
    using enum TraceKind;
    if (group.size() != 4 || group[0].kind != entity_spawned || group[1].kind != entity_spawn_position ||
        group[2].kind != entity_spawn_velocity || !group[0].a || group[0].a == UINT64_MAX)
        return false;
    auto key = group[0].key;
    for (const auto& record : group.subspan(1)) {
        if (++key.seq == 0 || key != record.key || record.dimension != group[0].dimension ||
            record.pos != group[0].pos)
            return false;
    }
    return true;
}

// Local entity kinds in the appearance, not release-specific wire ids.
// Construction feedback is separate from an egg or a summon command.
// A direct placement supplies the placing player. Neighbour updates and
// automated placement do not inherit an input's player key.
[[nodiscard]] constexpr bool structure_appearance(std::span<const TraceRecord> group) noexcept {
    if (!appearance_with_feedback(group)) return false;
    const auto& event = group[3];
    if (event.a != group[0].a) return false;
    if (event.kind == TraceKind::silverfish_smoke)
        return group[0].c == 36 && !event.b && !event.c;
    return ((event.kind == TraceKind::iron_golem_built && group[0].c == 37) ||
            (event.kind == TraceKind::snow_golem_built && group[0].c == 84) ||
            (event.kind == TraceKind::wither_built && group[0].c == 83)) &&
           ((!event.b && !event.c) || event.key.phase == Phase::commands);
}

// A narrow snow column has three cues. The other two patterns
// include their lower air corners, traversed in the same direction.
[[nodiscard]] constexpr bool golem_assembly(std::span<const TraceRecord> group) noexcept {
    if (group.size() != 7 && group.size() != 13) return false;
    const auto count = group.size() - 4;
    const auto& event = group.back();
    if (count == 3 ? event.kind != TraceKind::snow_golem_built :
        event.kind != TraceKind::iron_golem_built && event.kind != TraceKind::wither_built) return false;
    if (!structure_appearance(group.subspan(count))) return false;
    const auto base = event.pos;
    if (!within_border(base) || base.y > INT32_MAX - 2 || base.y < INT32_MIN + 2) return false;
    const auto row = group[count == 3 ? 1 : 4].pos;
    auto up = Direction::up;
    for (auto d : all_directions)
        if (base.relative(d) == row) up = d;
    auto axis = Direction::east;
    if (count == 9) {
        // In all orientations the first column is on the positive
        // side of the axis. Reject parallel axes and reversed cues.
        for (auto d : {Direction::east, Direction::south, Direction::up})
            if (group[2].pos == base.relative(d)) axis = d;
        if (axis == up || opposite(up) == axis) return false;
    }
    auto next = group[count].key;
    if (next.seq < count) return false;
    next.seq -= static_cast<decltype(next.seq)>(count);
    for (std::size_t i = 0; i < count; ++i, ++next.seq) {
        const auto& cue = group[i];
        const auto column = count == 3 ? 0 : 1 - int(i / 3);
        if (cue.key != next || cue.kind != TraceKind::level_event || cue.dimension != event.dimension ||
            !within_border(cue.pos) || cue.pos != base.relative(axis, column).relative(up, 2 - int(i % 3)) ||
            cue.a != 2001 || cue.b > UINT32_MAX || cue.c != (count == 3 ? 3u : 2u)) return false;
    }
    return true;
}

[[nodiscard]] constexpr bool silverfish_retired(const TraceRecord& smoke, const TraceRecord& removed) noexcept {
    auto next = smoke.key;
    return smoke.kind == TraceKind::silverfish_smoke && smoke.b == 1 && !smoke.c &&
           smoke.a && smoke.a != UINT64_MAX && next.phase == Phase::entities && next.root == smoke.a &&
           ++next.seq && next == removed.key && smoke.dimension == removed.dimension &&
           smoke.pos == removed.pos && removed.kind == TraceKind::entity_removed &&
           removed.a == smoke.a && removed.b == 1 && !removed.c;
}

[[nodiscard]] constexpr bool fish_release_appearance(std::span<const TraceRecord> group) noexcept {
    if (!appearance_with_feedback(group) || group[3].kind != TraceKind::fish_released ||
        group[3].c != group[0].a) return false;
    return group[3].a || group[3].b ? group[3].key.phase == Phase::commands
                                    : group[3].key.phase == Phase::block_ticks;
}

[[nodiscard]] constexpr bool spawn_egg_appearance(std::span<const TraceRecord> group) noexcept {
    using enum TraceKind;
    if (!appearance_with_feedback(group)) return false;
    // Dispensers place a single body during their scheduled block tick.
    // Neither a player key nor a direct interaction with a parent applies.
    const bool player = group[3].b || group[3].c;
    if (group[0].key.phase == Phase::block_ticks) {
        if (player || group[3].kind != spawn_egg_sound) return false;
    } else if (group[0].key.phase != Phase::commands || !player) return false;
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

[[nodiscard]] std::string_view kind_name(TraceKind kind);
std::string describe(const TraceRecord& record);

// Index of the first record that differs, or nullopt if both are identical.
// A length difference reports the first index past the shorter sequence.
std::optional<std::size_t> first_divergence(std::span<const TraceRecord> a, std::span<const TraceRecord> b);

} // namespace circuit::contracts
