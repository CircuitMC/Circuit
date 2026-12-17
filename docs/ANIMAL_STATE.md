# Stationary animal records

Checkpoints with the v14 player rules and persistent identities can restore stationary chickens, cows and sheep. On both Java targets the strict and reference engines advance their age, love timer and chicken egg timer on active entity ticks. This subset requires NoAI, NoGravity, zero velocity and a generated host column. It has no pathfinding, breeding, natural spawning or general response to forces. The legacy summon input and Anvil export still reject these records.

## Engine input

The typed `SpawnAnimal` command is available with the v14 player rules. It requires a loaded column, a position inside the target dimension and explicit stationary timers. The engine assigns an ID and UUID and seeds the entity's stream before publishing the first appearance. An unloaded position or a height outside the dimension consumes no ID. This input does not enable ordinary animal movement or spawning.

## State and time

The stable kind tags are 9 for chicken, 10 for cow and 11 for sheep. Age and love time are signed 32-bit integers. Chickens also require an explicit signed 32-bit egg timer, including when the value is zero or negative. The entity owns its UUID, logical ID and seeded 48-bit random stream. Returning after an unload can change the logical ID while preserving the UUID, timers and stream. The saved counters stay frozen during unloaded time and pending return.

Age moves one step toward zero. At zero the love timer counts down if positive. At other ages it clears. A chick starts its egg countdown on the tick it matures. An adult on breeding cooldown can lay eggs too. The signed countdown wraps from its minimum to its maximum. When a decrement reaches zero or below, the chicken drops one ordinary egg and resets the timer to a value from 6,000 through 11,999.

At maturity the adult box initially keeps the young box's center height. A supporting floor or overhead block limits this vertical adjustment. The stationary model keeps the original horizontal position and stays inside the dimension's vertical bounds. If a lateral obstruction or insufficient headroom prevents a vertical fit, the position stays unchanged. The model excludes stationary records from force responses. Horizontal displacement, suffocation, moving obstacles and other interactions outside this subset have not been verified.

## Eggs

Observations on both versions in a flat plains world found ordinary eggs under all four combinations of doMobLoot and doEntityDrops. Each drop started at the chicken's adjusted feet with age zero, pickup delay 10, health 5 and upward velocity 0.2 blocks per tick. Its initial fire field was -1 on 1.21.4 and 0 on 1.21.8. The dropped item takes its first movement step on the next active tick. Other chicken variants and their products are outside this scope.

Circuit derives a separate launch stream from the chicken's random state immediately after renewal. It chooses a yaw in [0, 360) degrees and horizontal velocity components in [-0.1, 0.1) blocks per tick, then saves the resulting stream on the drop. This deterministic policy preserves the renewal sequence. The observed ranges do not establish the original random generator or its draw order.

## Feeding

A visible stationary animal can receive one ordinary interaction per request. A pointed interaction does not use an item. An ordinary interaction reads the requested hand when the command runs, including any earlier slot selection or inventory change in the same tick. Each accepted action consumes or replaces items according to its own rule. Unrecognized stacks do not switch hands.

The player rules accept wheat for a stationary cow or sheep and wheat seeds for a stationary chicken. The command rechecks the current hand, target, effective eye position and nearest point of the animal's box. The eye must be strictly within six blocks in survival or eight in creative. The stack must be ordinary and unmodified. Survival consumes one item per accepted action. Creative keeps the stack.

At age zero, a positive love timer blocks feeding. Otherwise feeding sets that timer to 600 ticks and records the acting player's UUID. Expiry leaves the cause intact. A positive age blocks feeding. A negative age permits feeding even with a positive love timer. Growth converts the remaining whole seconds to single precision, multiplies by 0.1, truncates and converts back to ticks. The applied increase also goes into forced growth. Even a zero increase costs one item in survival.

Signed age and forced growth updates wrap at 32 bits. When an update passes through zero, the accumulated counter becomes the age. This can happen with the minimum signed age. In the observed open-air cases the transition uses the same vertical adjustment as natural maturity once the animal has ticked. The normal timer still runs on the active step. The observations do not establish general AI mating, other foods, or escape from lateral obstructions.

## Encoding

Format 58 is present exactly when at least one animal is stored. The full checkpoint and generation header use `[61] [60] [59] 58 [57] [56] 55`, including when every animal belongs to an unchanged column. An animal column uses `[61] [60] [59] 58 [56] 55`. Removing the final animal restores the previous format. Worlds without animals retain their original bytes.

After each animal's common random state come its age and love time, NoAI, NoGravity, a flag for the egg timer and the timer when present. Both flags for the stationary model must be true. Readers reject foreign payloads, incompatible rules, missing or inconsistent identities, missing host terrain, out-of-bounds positions and inconsistent format markers. The existing v14 log can replay ticks after such a checkpoint.

Animal payload version 2 preserves forced growth and an optional player UUID independently of the age and love timers. Marker 61 adds these fields only to records that need them. An omitted UUID and an explicit all-zero UUID remain distinct, even after the love timer expires. See [checkpoint formats](PERSISTENCE.md#checkpoint-format) for the encoding. Anvil conversion still treats stationary animals as unsupported.
