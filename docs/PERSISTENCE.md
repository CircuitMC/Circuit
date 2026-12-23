# Persistence

## Status

The current [offline server](SERVER.md) writes [column generations](#column-generations) and a write-ahead log (WAL) of subsequent inputs. Each rule set has its own format requirements. Choose the rules when you create the world and use the same options every time you open it.

| Rules | Selection | Checkpoint | WAL | Replay |
| --- | --- | --- | --- | --- |
| v12 | Default | 53 | 17 | 24 |
| v13 | `--entity-namespace <uuid>` | 54 | 17 | 24 |
| v14 | `--entity-namespace <uuid> --player-rules` | 55 | 18 | 25 |
| v15 | `--entity-namespace <uuid> --player-rules=v15` | 55 | 18 | 25 |

The checkpoint numbers above are the base layouts. A save with explicit dropped-item angles uses [format 56](#checkpoint-format) over the corresponding base. The writer also preserves sparse random sequences with marker 57, [stationary animals](ANIMAL_STATE.md) with marker 58, command item origins with marker 59, and pending hopper timers with marker 60. Keep the namespace and startup options with your backup. A namespace must be nonzero and specific to the world. The server refuses a mismatched namespace or rule set. Changing the flags does not upgrade an existing world.

Player histories under v14 and v15 can use the following additional commands. The WAL and replay format numbers in the table are unchanged. A reader without these extensions rejects a complete record with an unknown tag. Back up the world before moving between builds.

| Tag | Recorded input | Interpretation |
| --- | --- | --- |
| 59 | Stationary animal | Species, position, signed age and love timer, plus a signed egg timer for a chicken |
| 60 | Block use with a wear stream | The use and an initial 64-bit random state |
| 61 | Block break with a wear stream | The break and an initial 64-bit random state |
| 62 | Operator placement | The block, coordinates and optional generation guard as in a direct write |
| 63 | Operator item summon | Position, three launch velocities, an ordinary stack, pickup delay and age, including zero counters |
| 64 | Use an animal | Player UUID, current 64-bit simulation entity ID and hand byte (0 main, 1 offhand) |
| 65 | Feed an animal | Same fields as 64. The action rechecks the food in the selected hand and uses the animal’s current age. |

The simulation checks the item actually equipped after earlier inputs. A zero state is a real stream. It cannot be combined with an explicit exemption. Existing tags for a use or break retain the recorded outcome. A command placement can schedule an observer pulse on a repeated write. The direct input used by fixtures retains its prior semantics. These records describe the engine interface. See [server commands](SERVER.md) for the exposed subset.

Tag 63 selects the release-specific initial state for an item summoned through a command. Each launch velocity is a finite double between -1 and 1, inclusive. Inputs must normalize negative zero to positive zero. A negative zero in this record is invalid. The launch range is a Circuit input limit. Only ordinary, undamaged stacks with no component patch are supported, up to 64 items and subject to the individual registry limit. The reference controls retained two oak boats, 17 buckets and 65 clay balls in a single item and changed explicit zero counts to one. Circuit rejects these inputs. In the dry controls, Java 1.21.4 starts with Health 0 and Fire 0. Fire becomes -1 on the first actual item step. Java 1.21.8 starts with Health 5 and Fire 0. Tags 3 and 22 keep their existing direct-spawn behavior.

Tag 64 stores a resolved target. Network entity numbers and client posture flags are never written. Replay checks the effective posture at this point in the ordered inputs and reads the current inventory. A reloaded entity with a different simulation ID does not accept a stale interaction. Milk uses the existing inventory and ordinary item formats.

Tag 58 presses sneak and tag 66 releases it. Each carries only the player UUID. A release needs a nonzero UUID and a v14 or v15 history. It clears the voluntary key state for subsequent commands and the environment in that tick. A low ceiling can still force a crouch. Neither input survives the tick boundary.

Tags 67 and 68 require a v14 or v15 player history. Both record the request before the simulation resolves it.

- Tag 67 records the slot, eye, orientation, reach and game mode flag from the item use. Its hit flag must be zero. The current player position and pose determine the ray origin during execution and replay. The view uses the rotation in the request. Reach is 4.5 blocks in survival and 5 in creative. Tag 26 retains its original interpretation of an explicit hit or a missing target.
- Tag 68 records the same UUID, entity ID and hand as tag 64. At execution, the item in that hand determines whether to feed the animal or milk the cow. Earlier actions in the same tick can change that item. Tag 64 still requests only milking and tag 65 only feeding.

Only v15 accepts tags 69 through 78. Tag 69 creates a controlled cow. Tag 70 summons an item without gravity. Tags 71 and 72 request changes to the scoreboard and custom boss bars. Tag 73 summons a walking adult cow. Tags 74 and 75 select controlled sheep and chickens respectively, without changing stationary tag 59. Tags 76 and 77 select walking adult sheep and chickens. Tag 78 is exclusive to temperate unsaddled pigs in the Overworld. It carries species 4, the same position, age and love counters, an absent egg timer, then one mode byte (0 stationary, 1 zero speed, 2 walking). Earlier animal tags cannot represent a pig. The sheep records cannot carry an egg timer. Both chicken profiles require the signed timer. The server applies these changes in admission order. The unchanged replay and log numbers do not permit reading a v15 history with an earlier rule set.

Tag 96 records a warm or cold cow, pig or chicken under v15 on 1.21.8. It uses the animal fields from tag 59, including the egg timer only for chickens. Two bytes follow. The first is the movement profile (0 stationary, 1 zero speed, 2 walking), the second the variant (1 warm, 2 cold). Temperate animals retain their previous tags. The older release rejects tag 96 in replays and both log formats.

Tag 98 records an Overworld cow, pig or chicken summon without NBT in v15 on both releases. The body is one species byte (1 chicken, 2 cow, 4 pig) followed by X, Y and Z as three doubles. It carries no timers, movement flags, age, color or variant. Execution creates a walking adult and draws the initial egg timer for a chicken. On 1.21.8 it resolves the variant at the feet using the world seed, stored quart samples and the configured biome source. Restoring an existing animal uses its recorded variant. The 1.21.4 path omits that field. Explicit movement profiles and timers still require their earlier tags.

Tag 95 assigns a complete command storage value under v15. The input names the Overworld because the value is global. It stores a two-byte resource ID length, the qualified ASCII ID, a four-byte value length and one nameless NBT compound. The lengths are little-endian and the NBT retains its standard big-endian fields. An empty compound removes the entry. Replay uses the captured value, so a source path or selector cannot resolve to different data after restart.

The v14 and v15 checkpoint layout keeps player state under the player's UUID even when the inventory is empty. It includes position, orientation, held slot, game mode, food, health and active effects, including the levels that will resume when a stronger effect expires. Leaving removes the player from the active simulation. A subsequent connection can resume the saved state within the [supported scope](SERVER.md). Offline identities are unverified, so anyone who can connect with the same name can assume that identity.

Before changing builds, stop the old server cleanly and back up the complete directory. If it crashed, recover a copy on the original build first. Two builds can read the same format and still resolve an outstanding input differently. For example, the current v14 rules apply exhaustion to successful survival mining and account for rain when a player is burning. The current v14 rules also allow offhand shears to carve pumpkins and harvest full hives. Replay any pending uses on the original build before upgrading. Use the same build, data packs and rules when testing exact replay.

The `circuit:server` checkpoint extension has its own version. Versions 1–3 and worlds without that extension replay their journal with the original immediate unload policy. On the first writable startup, Circuit validates the recovered ticket counter and publishes two generations of version 4 metadata before accepting new live journal records. This keeps the fallback on the correct lifecycle. A flag after the pack fingerprint records whether untyped tickets still need startup cleanup. Reopening before the first live tick preserves pending cleanup. Read-only recovery leaves the old metadata in place.

A custom [flat generator](SERVER.md) with the plains biome uses version 5 of the same extension. It appends a layer count and the bottom-to-top list of block resource locations and heights. A new world starts the player above the last layer. The spawn coordinates of an imported world are stored separately. Circuit checks the layer names, total height, surface and player clearance before replaying the journal. Each layer is resolved in the selected release, including ordinary opaque blocks. Earlier builds can reject worlds that use layers outside their supported set. A column first reached during replay uses the saved generator. Loading an existing column preserves its edits, including blocks that were removed.

For another standard biome, version 6 adds its resource location after the last layer. Readers check the name against the saved version and require a non-plains biome and at least one explicit layer. Older extensions continue to select plains. The server restores the biome before journal replay and uses it for both existing and newly generated columns. Even a single stone floor keeps the layered form if collapsing it would drop the biome.

You can omit the generator settings when reopening a layered world. A different layer list, a different biome or an explicit legacy `floor-y` on that world is rejected. You also cannot apply a new layer list to an existing single-floor save. Older servers that read only versions 1–4 cannot open the layered format. New single-floor worlds without experiments still use version 4.

A single floor or a nonempty stack with [one built-in experiment](SERVER.md#built-in-experiments) uses extension version 7. After the version 4 fields it stores the layer count, the layers, the biome and the experiment name. A zero count denotes a single floor and requires plains. The version 4 fingerprint covers the selected stack. The manifest binds the release, and the prepared pack must match the release protocol, name and fingerprint even if there is no journal to replay. Older writers cannot open this extension. Ordinary floors and nonempty stacks without an experiment retain their previous format.

The [empty overworld](SERVER.md#empty-overworld) uses version 8. Both the floor and the internal spawn ground must be one block below minimum build height. The player’s feet are at minimum build height. After the version 4 fields, the record contains a zero layer count, the biome `minecraft:the_void`, the experiment name (empty for the default data), and one Boolean for the presence of an explicit empty structure list. Typed tickets are required. This generator is selected before replay of any column creation.

Anvil import and writable startup check that the entire start ticket, including its border ring, fits inside the world border before publishing a checkpoint. A zero `spawnChunkRadius` needs no ticket. If a stored radius would extend beyond the border, the world remains available for read-only recovery and export. A live radius change must pass the same check before Circuit logs the tick or removes the previous ticket.

## Column generations

Opening a world for play reads the original `circuit-world 1` directory, replays its log and publishes a `circuit-world 2` manifest in place. Export reads either layout without changing the manifest. Anvil import starts a new column generation. Keep a copy of the complete stopped directory for use with earlier builds. A successful switch keeps the game version, rule set, entity namespace and WAL format. It is one-way for that directory.

| File | Contents |
| --- | --- |
| `manifest` | Bundle, rules, hashes of the current and previous checkpoints, and their ordered WAL segments |
| `gen-<tick>-<generation>.bin` | Generation number, sealed world header, optional shared terrain rows and sorted SHA-256 references for external columns |
| `col-<sha256>.bin` | One immutable column, shared across generations when its contents are unchanged |
| `wal-<tick>-<generation>.log` | Inputs after the indicated tick, each record checked with CRC-32 |

Each column record starts with `CIRCCOL`, version 1, the checkpoint format and the dimension. Its length-delimited fields are named `sections`, `block_entities`, `entities`, `ticks` and `torch_turn_offs`. The sections field includes the column coordinates, generation and load state. Missing, duplicate and unknown fields cause a read error. Unloaded columns keep their saved entities, pending ticks and return times. A removed column drops out of the index.

The header holds world and level data, including the entity allocator, random states, player records, tickets and the ordered block-event queue. A tick with no visible changes can still consume a scheduled tick or advance the allocator. The writer accumulates the engine's persistence changes between checkpoints. When the writer has every tick's changes, it reuses unchanged external files. It rechecks shared terrain against each current snapshot. After recovery, a change in storage policy or a gap in tracking, it compares all columns by content.

The generation index starts with `CIRCGEN` and a version byte. Ordinary saves still use version 1. Circuit writes version 2 only when a newly spawned entity lands in an ungenerated column, one horizontal block from a known column in the same dimension. The level header holds these entities until their destination first loads. This does not generate terrain. An unloaded column already owns its saved entities. Without shared terrain, the next save uses version 1 once all destinations exist.

Version 2 requires at least one such entity. The reader and writer check ownership, world bounds, zero tick counts, absence of scheduled returns and unique IDs across the entire snapshot. Column records, checkpoint formats, manifests and journal entries are unchanged. Earlier readers reject a valid version 2 generation even if a readable previous generation exists.

Generation version 3 is an optional storage layout for exact copies of flat overworld terrain. The caller supplies either a single stone floor, flat layers or a deliberately empty profile. Each matching column keeps its coordinate, generation, load and simulation levels, save time and resume time in the world header. Its sections are empty there. At least one such column is required. The index stores one row table immediately after the header, before the external reference count. A big-endian 16-bit count precedes one 32-bit raw block state per row starting at the minimum Y. Interior air counts, trailing air is invalid and a zero count means void. The manifest hash covers the table and the header pins the block registry.

Only columns with all the expected cells and no extra cells, entities, block entities, scheduled ticks or torch history qualify. Matching is based on actual state, including natural changes. Restoring every cell to its original state can make a column eligible again. The block-event queue stays in the header in its original order. Version 3 can also hold the waiting entities described above. Readers check their ownership against both stored and reconstructed columns. Shared terrain is limited to 262,144 columns and 33,554,432 non-air cells per generation. Excess columns retain ordinary files.

Recovery uses the recorded rows without invoking generation, placement or random ticks. Reading needs no write option. Turning off the policy writes ordinary files at the next save. Both generations remain available for recovery, so files referenced by the previous index can remain until another successful save. Earlier readers reject a valid version 3 generation. Keep a backup before enabling this layout. It does not define procedural tree placement or change how loaded plants grow.

Generation version 4 represents the zero-layer start platform. It replaces the version 3 row table with nine big-endian 32-bit integers in order. The inclusive X and Z ranges are both −8 through 24. The next fields give the platform Y (minimum Y plus 3), center X and Z (both 8), raw stone state and raw cobblestone state. Readers verify all nine fields against the format and the saved release. Only the center is cobblestone. A shared column recovers just the intersection of its footprint with this fixed square. Columns outside the square are empty in the template. Removing every block from a column inside the square still requires an ordinary column file. The same ownership, clock and fallback rules apply as for version 3. No neighboring column is created during recovery.

Server metadata versions 14 through 16 wrap a named preset around a live world record. Version 14 requires a version 5 layer list and compares each saved layer against the original pack on reopen. Version 15 requires a version 4 record with no layers. It rebuilds the spatial field from the original pack and checkpoint seed before replaying the journal. Version 16 uses the spatial layout and requires an explicit biome field. All three require typed tickets, the original ordered pack fingerprint and a spawn above the unmodified generator surface at the origin.

Server metadata version 22 uses the version 16 layout with a column-local tie rule for explicit multi-noise biome lists. Within each column a previous winner remains selected when it ties for the minimum distance. Each column starts independently. Version 16 retains declaration-order ties so a new reader can recover an earlier omitted biome field without changing its digest.

Generation version 5 stores a periodic tree on flat layers. A version 3 row table ending in dirt is followed by a big-endian u16 count from 1 to 1,024 and sorted (local X, absolute Y, local Z, raw state) cells encoded as u8, i32, u8, i32. The template covers the entire column, including portions of neighboring crowns. Cells must be unique and above every base row. Each template has a straight 3 to 16 block oak or birch trunk at the origin and dry, nonpersistent oak or birch leaves with distances 1 through 6 to the nearest periodic trunk. The loader validates the frozen cells against the saved release and restores only recorded owners. It never calls a tree placement algorithm. A different trunk, a missing cell or a changed leaf property keeps the affected column in a physical file. The limits and lifecycle rules for version 3 apply to both the base and decorations.

Generation version 6 stores seeded trees over a version 3 row table topped with dirt. The original 16-byte descriptor carries the algorithm number, a big-endian copy of the checkpoint seed (all 64 bits), independent log and leaf providers (0 for oak and 1 for birch), base height, radius, crown height and two nonnegative height increments. Each field other than the seed is one byte. The height plus both increments cannot exceed 16.

For fancy foliage, algorithm 1 places trunks at column origins and requires at least one nonzero height increment. Fixed-height trees at the origin still use version 5. Algorithm 2 selects a local X and Z before the height draws, even when both height increments are zero. Blob foliage uses algorithm 3 for column origins and 4 for scattered roots. Its 17-byte descriptor inserts a second discriminator immediately after the seed (0xb3 for algorithm 3 and 0xb4 for algorithm 4). The random corner draws follow the two height draws even with fixed bounds. Flat blob worlds prefix the tree metadata with version 18. A mismatched algorithm, discriminator or pack is rejected.

Algorithm 5 in a version 6 tree profile wraps algorithms 1 through 4 with a rarity filter. The seed is followed by a selector byte (0xc1 through 0xc4), a positive signed 32-bit chance, then the existing fields for the selected algorithm, including the second discriminator for blob foliage. A single float draw before any offset or height draw must be less than the reciprocal of the chance. The owning column supplies the seed even when another column first needs part of the crown. Server metadata version 19 stores the chance as a VarInt before the wrapped metadata, including version 18 for blob foliage. The reader verifies the pack and saved parameters before rebuilding any omitted terrain.

Algorithm 6 stores a fixed placement count before the horizontal offsets. The seed is followed by byte 0xd2 or 0xd4, a big-endian unsigned 16-bit count from 0 through 256, and the fields of square algorithm 2 or 4. A count of one uses the original algorithm with no wrapper. This field cannot be combined with the rarity wrapper. Server metadata prefix 20 records the count as a VarInt and requires the scattered profile. Each attempt uses the same column stream in order, including all the corner draws for a blob. Coincident trunks and leaves have one owner per cell.

The scattered algorithms reconstruct a column from its own tree and the eight surrounding candidates. For radius r, the maximum decoration count charged per column is the maximum trunk height plus (4r + 1) squared times the number of crown layers, at most 2,720 cells. Only the local trunk belongs to the receiving column.

Algorithm 7 stores a distribution of counts. After the seed, byte 0xe2 or 0xe4 selects scattered fancy or blob foliage. A big-endian unsigned 16-bit length from 1 through 257 precedes the ordered entries. Each entry has a big-endian unsigned 16-bit count from 0 through 256 and a big-endian signed 32-bit positive weight. Their sum must fit in a signed 32-bit integer. The inner fields follow the same layout as algorithm 6. A uniform interval expands into ascending unit-weight entries. The first bounded draw of the source column selects the entry, even with a single choice. Server metadata prefix 21 stores the maximum count as a VarInt. The pack fingerprint binds the distribution and its order.

The expansion bound for either count algorithm is the smaller of the summed per-attempt bounds and the entire volume between the root and the tallest possible crown, inclusive. Algorithm 7 uses the greatest possible count for this bound.

The loader checks the descriptor and seed before expanding columns. Each crown is selected from its own anchor regardless of which columns exist. Recovery never reads a neighbor or advances simulation randomness. The version 3 expansion bound includes the maximum decoration count. Version 6 alone cannot store a cut log, a different leaf distance, pending local updates or any other deviation.

Generation version 7 stores unmodified spatial terrain using server metadata 15. The index contains the algorithm number 1, an unsigned 16-bit count and one length-prefixed, lowercase hexadecimal SHA-256 digest per inline overworld record in record order. Each digest covers the algorithm byte, signed 32-bit chunk coordinates X and Z, the unsigned 16-bit palette length, 32-bit raw palette states and one palette index byte per cell in Y,Z,X order, including air. Integer fields are big-endian. The 33,554,432-cell limit charges the entire volume, up to 341 full-height columns per generation. Any excess stays in ordinary column files.

Generation version 8 stores a version 5 or 6 tree profile with pending leaf updates. Immediately after the world header it stores the profile version byte, a VarInt count and strictly increasing (X, Y, Z) triples of signed big-endian 32-bit positions for explicitly absent leaves. The ordinary tree profile follows. The overworld header preserves the exact scheduled ticks with registry targets and any changed raw leaf distances, including distances on leaves without a tick of their own.

Each of the three lists has a limit of 262,144 entries. Every change must belong to a reconstructed column with its own pending leaf tick. Each target must match the species of a generated dry, nonpersistent leaf. Algorithm 6 with multiple attempts can also leave a scheduled leaf update at an unchanged generated trunk. In that case the target must still match the configured leaf provider. The tick retains its original time, ordering and target even if the trunk will make it a no-op. Missing leaves cannot have distance overrides or scheduled ticks. Readers reject invalid positions and duplicates. All other differences, including log changes, persistent leaves and changes to the ground, use full column files. Versions 1 through 7 retain their existing layouts.

Generation version 9 uses the spatial layout with algorithm 2. Each digest includes all version 7 fields with the new algorithm byte, then the biome palette size as a big-endian unsigned 16-bit integer, its length-prefixed resource names in order and one byte per biome cell. Each section contributes 64 cells, with X changing fastest, then Z, then Y. A different biome source, even with identical stone and air, cannot silently replace the original generator.

Generation version 10 uses the same tree profile and position encoding as version 8. At least one saved distance or explicit removal must belong to a reconstructed column with no pending jobs. That can happen when the last scheduled leaf update runs. Under v15 the header can therefore omit the registry tick marker when the entire world no longer needs it. Every override still has to match a generated dry, nonpersistent leaf, even when no updates remain. A tick in a different column cannot authorize a version 8 record. With no remaining overrides or ticks the writer returns to version 5 or 6.

Generation version 11 carries leaf changes over a spatial profile. A byte after the world header selects the inner profile (7 or 9). The next byte is 1 if a column needs leaf changes without a pending job, otherwise 0. Then come the removal list from version 8 and the spatial profile with its per-column digests. These digests cover the reconstructed terrain before any leaf changes. Recovery requires v15, a matching tree generator and a valid, ordered set of overrides on its crowns. The regular spatial format still applies to a regenerated forest without changes or leaf ticks. Any unrelated column edits require a regular column file.

Generation version 12 keeps completely empty Nether and End columns in the world header under v15. Each inline record explicitly represents air at every cell, with its own dimension, position and lifecycle. Nothing is inferred from the overworld or from the seed. A biome override, block, local entity, block entity, scheduled tick or torch history still requires a column file. Events and entities awaiting first load retain their existing header rules.

Immediately after the sealed header, a byte selects a base generation from 1 through 11 or generation 13. A positive VarInt counts the empty secondary columns already present in the header. The rest follows the base layout. The combined limit is 262,144 inline columns across the three dimensions. Readers reject nested wrappers, invalid lifecycle records, mismatched counts, hidden column data and multiple owners of a coordinate in one dimension. If there are no eligible secondary columns, the writer emits the original layout.

Generation version 13 uses the version 11 spatial layout for a column set with at least one pending fluid tick. The header stores the exact queue, including each tick's list, position, target, deadline, priority and suborder. A water update can address a regenerated water source, an unchanged waterlogged leaf or a source replaced by generated tree soil or a log. For a displaced source, the reader checks the original terrain and preserves the pending water target. A lava tick requires the original lava source. A precise flowing water tick can also address a generated falling water cell. Other unsupported or mixed queues require full columns. A tree profile is only required for leaf changes or leaf ticks.

Recovery authenticates the original cells before applying the queue. One leaf and one water update can share a position. A duplicate within either list, an unverified source, a wrong target, a queue attached to a file-backed column or an incompatible marker prevents recovery. The writer keeps full columns for unmatched ticks, terrain changes or unsupported fluids. After the last source fluid tick the writer can use the earlier layouts again.

The reader resolves the generator from the original pack fingerprint, preset and saved seed. A missing provider, an unknown algorithm or a different reconstruction prevents recovery of a sealed index, including fallback to a prior generation. Turning off omission writes ordinary files at the next checkpoint. Recovery of a previous compact generation still needs its original pack.

On Linux the local filesystem stages new columns in groups of at most 32 open files and 4 MiB of encoded data. A larger file is written alone. The writer can request early writeback for the group. Every temporary file still needs a successful `fsync` and close on the descriptor used for writing before its rename. A failed group cannot publish a new generation. After interruption, a retry verifies already renamed columns against their expected contents.

An active column directory can accept one optional preparation request between saves. A POSIX worker writes immutable column files from a private copy of an earlier snapshot while the owner keeps appending to the WAL and tracking changes. Other filesystems prepare synchronously. On Linux the worker skips batches when it cannot confirm sufficient descriptor headroom. Preparation never changes the manifest, the WAL or the recovery point. It cannot replace a conflicting column or archive a damaged one.

The owner waits for any worker before saving, recovering or releasing ownership. The next save reports any preparation error separately and still stages the current snapshot using the full change history since the last committed checkpoint. It checks the bytes of prewritten files against the new payloads. An interrupted preparation can leave unreferenced files for a later successful save to collect.

At a tick boundary the writer syncs the old WAL, stages immutable columns, the new index and a fresh WAL, then syncs the directory. It replaces and syncs the manifest before removing files unused by either generation. Recovery selects a complete generation and replays its WAL in order. If the current checkpoint is damaged it can fall back to the previous checkpoint and the retained logs. Damage to a column needed by both prevents opening the directory. An incomplete WAL tail is reported and discarded. A new checkpoint starts a fresh segment before further appends.

Each tick holds at most 1,048,576 commands and 64 MiB of encoded input. The writer rejects larger inputs before appending and leaves the tick available for retry. The server also checks the next command admission number after including any derived ticket commands. It must fit the signed 64-bit checkpoint field, so the last admission a server can log is `2^63 − 2`. Recovery stops with an error if a required segment is missing or unreadable, if the next segment starts at the wrong tick, or if a complete record with a valid checksum cannot be decoded or skips a tick. Keep the original files for diagnosis. In ordinary logs a short write or a failed checksum ends the readable prefix of a segment.

### Optional WAL for input prefixes

The storage API supports partial inputs for a single tick under player rules v14 or v15. Opening a directory with `WalMode::prefixes` permits reading WAL 19 and leaves existing WAL 18 writes unchanged. Other rules keep their ordinary format and reject prefix mode.

To activate WAL 19, call `checkpoint_with_prefix` on a writable column history. This publishes the snapshot at completed tick T and a nonempty prefix of tick T+1 in one manifest replacement. Acknowledge the commands only after both publication and execution succeed. `uses_prefix_wal()` identifies an activated history. After activation, readers without prefix support reject the manifest, even when an earlier ordinary checkpoint exists.

`append_prefix` syncs each additional nonempty prefix without advancing the completed tick. A single `append` closes the tick with the remaining input, which can be empty. With no prefix, `append` writes one whole tick. Admission numbers must increase across frames but can have gaps. The input limits apply to the combined tick. Prefixes cannot set `spawnChunkRadius` because the application derives a ticket at the end of the tick. Checkpointing is disabled while a tick is open.

The version 2 manifest marks the activation segment with `wal19 <name> first` and later segments with `wal19 <name>`. The 52-byte little-endian header contains `CIRCPFX`, version byte 19, the base tick, generation, world namespace (high then low), last logged admission and a CRC-32 of the first 48 bytes. Each number before the checksum occupies eight bytes. If an older history supplies no admission bound, activation records zero. Later segments retain the last logged admission even across empty saves.

Each frame carries a 32-bit length, its bitwise complement and a CRC-32 of the body. The body contains a kind byte (whole, prefix or tail), a consecutive ordinal starting at zero, the namespace, base tick, generation and the ordinary encoded tick input. Recovery rejects complete corrupt frames and an activation missing its first prefix. It reports and discards an incomplete trailing frame. If the last complete frame is a prefix, recovery combines all prefixes of that tick into one input and reports the implicit close. After an uncertain publication or append, recover the directory before writing again. Replay recovered inputs once, then checkpoint the completed state to resume logging.

The serving loop opens player worlds with prefix support. Opening or saving an ordinary world alone leaves its WAL format unchanged. A frozen clock can activate the new format on the first supported hand interaction. With player rules and local commands enabled, an eligible group of coordinate teleports can also activate it between ticks. The server synchronizes the group before sending early position confirmations. Recovery closes an interrupted tick from its last complete prefix, so it can recover the move even if the confirmation did not reach the client. Earlier versions of the server cannot reopen this history. Keep an independent backup before switching binaries.

`World::apply_frozen` can execute a hand inspection on a supported animal with earlier move, sneak and hand selection inputs from the same overworld queue. It consumes a complete group in admission order. A different command blocks that group and later groups until the next normal tick. Staged inputs, executed groups and the remaining tail share the same queue capacity. The ordinary tick still derives any start-ticket change at the end of the tail.

A successful receipt exposes the actual slot changes. A persistent world syncs the group before returning the receipt. The first group also checkpoints the preceding complete tick if the world still uses the ordinary log. The actor can receive the resulting inventory updates while the clock is frozen. Other session reads still see the preceding complete tick. Live entities retain their UUID reservations.

During an open tick the application rejects checkpoint and export calls. The console defers a save request to the next completed tick. Several requests can share that checkpoint. A step or normal advance closes and syncs the tail, even if it is empty. The server pauses inbox consumption when a frozen batch uses at least half the command budget, leaving space for a final batch without advancing the clock. Shutdown closes pending work before saving. After a crash, recovery replays confirmed groups as one tick if the closing frame is missing. A caller must discard the in-memory world after an execution or storage error.

## Historical behavior

The sections from [World directory](#world-directory) through [Checkpoint format](#checkpoint-format) document the first generation (`pre-refactor`). Use the [current command reference](SERVER.md) for supported options and player state. In particular, the old `--migrate-world` command and first-generation player session saves are unavailable in this executable.

The first generation's server saved its world in a world directory: checkpoints of the engine state plus a write-ahead log of the inputs admitted after them. After a crash, the server restarts from the latest durable checkpoint and replays the logged inputs, so it continues exactly where the durable history ends.

Choose the matching version for [Anvil import and export](#anvil-import-and-export). Conversion covers a subset of the overworld for Java Edition 1.21.4 and 1.21.8. By default, unsupported content detected during import causes an error.

## World directory

Set `world-directory` in the server configuration, or pass `--world <dir>`:

```bash
xmake run circuit-server --serve --offline --world "$PWD/worlds/main"
```

Without a world directory the world lives in memory only, and the server says so at startup.

| Key | Default | Meaning |
| --- | --- | --- |
| `world-directory` | none | Directory of the saved world |
| `autosave-ticks` | `6000` | Ticks between checkpoints (5 minutes) |
| `log-sync-ticks` | `20` | Input log records are synced to disk every this many ticks; `1` syncs every tick |

A crash loses at most the inputs of the ticks since the last log sync. Every input that was synced is recovered, including the ticks after the last checkpoint.

The directory holds:

| File | Content |
| --- | --- |
| `manifest` | The current checkpoint, the previous one and the log segments after the previous one, with SHA-256 digests of the checkpoints |
| `ckpt-<tick>-<generation>.bin` | A checkpoint: the canonical engine state at the end of `<tick>` |
| `wal-<tick>-<generation>.log` | Log segment: one record per tick after `<tick>`, each with its length and CRC-32 |
| `session.lock` | Ownership of the directory; holds the owner's process id |

Each checkpoint has a new generation number, so no file that the durable manifest names is ever rewritten.

### Ownership

One process at a time owns a world directory. The owner holds an exclusive `flock` on `session.lock` before it reads or writes any world file, and keeps it until it stops; the kernel releases it when the process exits for any reason, so a crash never leaves the world locked. Any other owner is refused before it touches a file, with an error that names the holder:
- **Servers:** a second server on the same directory, in the same or another process, does not start.
- **Tools:** import, export and migration take ownership of every directory they use, so they refuse a world that a running server owns. Stop the server first, or export a copy (see the backup section in `docs/RELEASE.md` at `pre-refactor`).

A server binds its port before it opens its world, so a server that cannot listen fails without changing the world.

### Migrating between versions

A world directory records its bundle and rule set, and a server of another bundle refuses it. To move a world to another version:

```bash
xmake run circuit-server --migrate-world "$PWD/worlds/main-1.21.4" --world "$PWD/worlds/main" --game-version java-1.21.4
```

The migration owns both directories while it runs. It reads the latest durable state, replays its log, and writes a new world directory for the target bundle; the source is only read. The same command moves a world to a newer rule set of the same version (a server refuses a world of another rule set and names this command). Between rule sets it needs a world stopped cleanly, with no log after its last checkpoint: the log could only be replayed by the rules that wrote it. The state carries over, and the new rules apply from its tick on.

## Durability protocol

Each tick, the server logs the tick's input before the engine applies it. Every `log-sync-ticks` ticks the record is synced before the tick runs. A change that players saw is therefore either in the durable log or after the last sync.

A checkpoint has two phases.

**Begin, on the game thread, between ticks:**
1. Take a copy-on-write snapshot of the engine. This costs time in the number of columns, not of blocks.
2. Sync the current log segment, so that the current checkpoint plus the log reach the new checkpoint.
3. Create the new, empty log segment for the ticks after this one, and sync the directory.
4. Replace the manifest with one that still names the current checkpoint but adds the new segment. Logging continues in the new segment right away.

**Finish, on a writer thread, while the game runs on:**
5. Encode the snapshot and write it to a temporary file, sync it, rename it and sync the directory. Sections that did not change since the last checkpoint reuse their earlier encoding.
6. Replace the manifest with one that names the new checkpoint and keeps the previous one, with the segments the fallback needs.
7. Remove files the new manifest no longer names.

Each manifest replacement writes a temporary file, syncs it, renames it over `manifest` and syncs the directory. Every manifest names complete files, and recovery never sees a mixture of two.
- **Crash between the phases:** recovery continues from the current checkpoint through the new segment.
- **Crash after step 6:** recovery starts from the new checkpoint.

The server writes a checkpoint at startup, every `autosave-ticks` ticks and when it stops; the first and the last are written synchronously. One checkpoint is written at a time. If the previous one is still being written when the next is due, that autosave is skipped and the log keeps every input meanwhile. The evaluation in `docs/STORAGE_EVALUATION.md` at `pre-refactor` has the measurements behind this design and the choice of compression.

## Recovery

At startup the server reads the manifest:
1. **Checkpoint:** it loads the current checkpoint and checks its digest. If the current checkpoint is unreadable or damaged, it uses the previous one and replays the longer log; the log names this fallback.
2. **Log replay:** it replays the log records after the checkpoint in order, up to the first incomplete or damaged record. A torn record at the end of a segment is expected after a crash and is discarded, with a log note. A later segment that a checkpoint started at the last complete record continues the history.
3. **Fresh segment:** it writes a checkpoint of the recovered state before accepting players, so that new records never follow a discarded tail.

Recovery fails, and the server does not start, when:
- another process owns the directory;
- the manifest names a world saved by another bundle or rule set;
- no named checkpoint is readable;
- a log record has a valid checksum but cannot be decoded, which means the log is corrupt rather than torn.

An input that the engine cannot apply during replay ends the history before it. The server logs the tick and continues from the last good one.

Files from which recovery discarded data are not deleted: a damaged checkpoint, or a segment with a discarded tail. Once no manifest needs them, they are renamed to `damaged-<name>` and kept for diagnosis. Delete them when they are no longer needed.

Replay tags 87 and 88 require v15. Tag 87 records one recipient UUID, a single item with its components, an unsigned 16-bit total from 1 through 9900, a 64-bit launch stream and a strict crouch byte. The simulation applies the item-specific limit of 100 stacks.
Tag 88 records the attacker's UUID, a nonzero, non-sentinel 64-bit animal ID, nonnegative 32-bit charge ticks and a strict sprint byte. It never carries a network entity number.

Replay tag 90 requires v15 and a sheep. The standard animal payload has no egg timer. Two more bytes specify the movement profile (0 stationary, 1 controlled, 2 walking) and the color (1 through 15). White sheep keep tags 59, 74 and 76. Other species and noncanonical profile or color bytes are invalid.

For v15, replay tag 82 switches a named player to adventure mode. It carries the same player key and mode byte as tag 50 but requires mode 2 and a nonempty player key. Historical tag 50 inputs with mode 2 keep their original rejection behavior. Checkpoint marker 88 wraps the other markers whenever a saved avatar has mode 2, including disconnected players. The mode uses the existing avatar byte. Readers reject missing or redundant markers and older rule sets cannot open these snapshots.

Players are not connected after a restart: their chunk tickets are removed in the first tick, with every other ticket the target versions do not save (all but forced and portal tickets); the start ticket is added again. Every start counts as the levels' creation for the idle-level rule. Player inventories are simulation state: every change is a logged command, so recovery restores them like the world. Player positions, game modes, health, hunger, recipe books (the recipes known and still highlighted, the books' settings and the recipe advancements done, by id), status effects (each level with those underneath it), the attributes a player has (by name; their modifiers come back from the effects and the game mode), absorption, the fire ticks (a burning player rejoins burning), the air supply and the frozen ticks are saved with each checkpoint and when a player leaves; a crash can lose those since the last checkpoint, but never logged world or inventory changes. In worlds using the older player files, a player who left dead joins respawned around the world spawn without effects or absorption. Player data written before the attributes (version 5 and earlier), the fire ticks (version 6) or the air supply and frozen ticks (version 7) is still read.

With the v15 player rules the death screen survives a disconnect. The player history records the last death, portal contact, cooldown and progress through the credits. Optional checkpoint layers 81 and 84 preserve a personal respawn point and sleep progress respectively. A point contains a dimension, a block position, a heading and a forced flag. The sleeping position is separate because an operator can change a player's point while they are in bed. The sleep timer can also survive briefly after the player wakes. Neither layer is written when its data is absent. The server disconnects saved presences on startup, which releases any occupied beds. Replaying a simulation checkpoint without a server restart retains active sleepers.

## Failure handling

The server fails closed on storage errors. If a log record cannot be written, the server does not run the tick. It tries to write a checkpoint of the state before the tick, disconnects every player and stops. The same happens when an autosave fails. `circuit-server --serve` then exits with a non-zero status, and the next start recovers the last durable state.

## Checkpoint format

A checkpoint begins with `CIRCKPT\0` and 32-bit version words. The current layout is `[123] [122] [121] [120] [119] [118] [117] [116] [115] [114] [113] [112] [111] [110] [109] [108] [107] [106] [105] [104] [103] [102] [101] [100] [99] [98] [97] [96] [95] [94] [93] [92] [91] [90] [89] [88] [87] [86] [85] [84] [83] [82] [81] [80] [79] [78] [77] [76] [75] [74] [73] [72] [71] [70] [69] [68] [67] [66] [65] [64] [63] [62] [61] [60] [59] [58] [57] [56] base`, with each optional marker appearing at most once in that order. The base is 53 for v12, 54 for v13 and 55 for v14 and v15. It determines the UUID and player fields. The remaining header holds the bundle and rule-set IDs, block registry ID, seed, tick, and raw and compressed body sizes. A zlib-compressed body follows, then a SHA-256 digest of all preceding bytes. Readers reject a different block registry.

Marker 56 stores yaw and pitch as two finite 32-bit floats after the random state of each dropped item. Marker 56 alone leaves other entity records unchanged. Without 56 both angles default to positive zero. Writers include 56 exactly when a dropped item has a nonzero bit pattern in either angle, including negative zero.

Marker 57 retains a dimension with named random sequences but no columns, no player presences and zero last-active time. Writers include 57 exactly when at least one dimension needs this protection. Its existing sequence records carry the stream states. A dimension with none of these features remains absent. Worlds without such sparse sequences keep their original bytes and digest.

Marker 58 enables stationary chickens, cows and sheep on base 55 with a persistent namespace. See [animal state and encoding](ANIMAL_STATE.md#encoding) for the record and validity requirements.

Marker 59 requires base 55, a persistent namespace and one of the two supported Java releases. Each item stores one boolean after its optional angles. A true flag records the command origin of an item with generated terrain. The emitter drops the marker when no item requires it. Existing health and fire values never imply a command origin. Anvil export refuses these entities because the destination cannot encode their origin.

Marker 60 requires base 55 and a persistent namespace. A newly created hopper starts at `-1`. Its first block entity tick clears this value even if the hopper is disabled or empty. A transfer may start a positive cooldown immediately. Only a five-slot hopper with a matching block and no previous tick can carry `-1`. A checkpoint or column carries 60 exactly when it contains such a timer. In a marked record all hopper cooldowns use signed 16-bit integers in the range `-1` to `255`. Other block entities and all unmarked records keep the original unsigned byte. This preserves historical `0` and `255` as distinct values.

Under v14, Anvil import preserves an integer `TransferCooldown` in this range and treats a missing field as zero. Strict import refuses malformed or out-of-range values. Explicit substitution reports the field and uses the historical fallback of zero for non-integers or a clamp to 0–8 for integers. Earlier rules retain that fallback.

Marker 61 requires marker 58 on base 55. It appears exactly when at least one animal has nonzero forced growth or a stored love cause. Each animal in that record then carries a signed 32-bit growth counter and a presence flag after its optional egg timer. A present cause occupies two 64-bit words, including when both are zero. Without 61, the counter defaults to zero and the cause is absent.

Marker 62 requires base 55 and persistent identities. It appears exactly when a dropped item has an accepted portal contact awaiting processing or a positive cooldown. A marked checkpoint body carries a reserved boolean immediately after the level startup clock. Only false is accepted. A marked item list carries a strict boolean and a nonnegative signed 32-bit cooldown after each item's optional rotation and command-origin fields. A true flag requests entry from the overworld and requires zero cooldown. A pending return uses a separate field in marker 65. Cooldowns can occur in the overworld and the End. Either state requires a generated host column. Items without the extension default to false and zero.

The v14 simulation rejects nondefault portal state at restore. Anvil export rejects pending transfers before writing a partial world. A correctly sealed record with unsupported portal metadata blocks recovery from an older generation. Ordinary integrity failures retain the existing fallback behavior.

Marker 63 requires v15, persistent identities and marker 58. It records nondefault cow activity. Existing stationary animals do not enable this extension.

Marker 123 requires v15, base 55 and persistent identities. It is selected only when at least one fluid tick has an exact target. In a marked record, each fluid tick carries a canonical nonnegative VarInt after its suborder. Zero retains the historical coarse identity. Values `0x40000001` through `0x40000004` identify water, flowing water, lava and flowing lava respectively. Both water variants use the water block type, including water inside another block. Lava uses the registry block type. Distinct names can share a position. A historical job reserves its entire type at that position until it drains. A replaced fluid cannot change the saved target or receive a tick addressed to a different variant.

Marker 122 requires v15, base 55 and marker 58 or 107. A checkpoint or column uses it exactly when a farm animal or endermite has an air supply other than 300. In a marked body, each farm animal and endermite carries a signed 32-bit air supply after its optional name and trait fields. The field retains negative values and values above 300. Without this marker every such entity starts with 300.

Marker 121 requires v15, base 55 and marker 107. A checkpoint or column uses it only if at least one endermite needs an extension. Each endermite then has one flags byte after the optional name fields. A zero byte retains the original behavior.

| Bit | Saved state | Extra field |
| --- | --- | --- |
| 0 | Disabled AI | None |
| 1 | Disabled gravity | None |
| 2 | Persistence independent of naming | None |
| 3 | Left handed | None |
| 4 | Follow range bonus | Finite binary64, including signed zero |
| 5 | Imported hurt display | One byte from 1 to 10 |
| 6 | Lifetime outside 0 through 2399 | Signed 32-bit integer |

The extra fields follow in bit order. Bit 7 is invalid. Bit 5 requires a living endermite with no native hurt timer. A new hit replaces the display clock. Bit 6 requires a zero placeholder in marker 107. Once a negative lifetime reaches zero, the value fits in marker 107 again. Either naming persistence or bit 2 stops aging. Both can be present. An already expired lifetime of 2400 or more still causes removal on the next turn.

Marker 120 requires v15, base 55 and marker 58 or 107. A name, forced display or naming persistence on a farm animal or endermite activates the marker. Each such entity carries a flags byte after the optional marker 119 fields. Bit 0 adds a name, bit 1 requests visibility even without a name and bit 2 records persistence forced by naming. Bit 2 requires bit 0. Higher bits are reserved. The name consists of the protocol number as a VarInt and a VarInt length followed by up to 1 MiB of canonical `custom_name` component data. The protocol must match the world.

Marker 119 requires v15, base 55 and marker 58. When any farm animal needs it, each farm animal has a flags byte after the marker 118 fields. A zero byte keeps the original animal profile. Omit the extension when all flags are zero.

| Bit | Meaning |
| --- | --- |
| 0 | Mobile animal imported with its activity profile |
| 1 | `PersistenceRequired` is false |
| 2 | `LeftHanded` is true |
| 3 | A finite binary64 follow range bonus follows the flags |
| 4 | A binary32 yaw and pitch pair follows the optional bonus |
| 5 | A stationary `NoAI` record has independent gravity, retained velocity or fall distance |
| 6 | An imported mobile animal has `NoGravity` |
| 7 | Reserved |

Bit 5 excludes bit 0. Bit 6 requires bit 0. Yaw lies strictly between −360 and 360 degrees, and pitch ranges from −90 to 90 inclusive. An imported walking animal's normalized steering angle must agree with its stored yaw. Two positive zeros omit the angle pair. Signed zeros in an angle or an explicit bonus retain their bits. The bonus is distinct from an absent modifier.

Marker 118 requires v15 and base 55. It appears when a farm animal or endermite needs one of the following fields. In a marked snapshot or column each such actor carries a flags byte after any marker 117 fields. A zero byte adds no further data.

- Bits 0 through 3 identify active levels that lack an applied speed, slowness, jump boost or invisibility modifier, respectively. Bit 3 is specific to the 1.21.8 waypoint attribute. Bit 4 retains a materialized default movement speed when an unbound level is present and no speed modifier is applied.
- Bit 5 retains a zero-duration poison level awaiting the first turn. It adds two bytes, an unsigned amplifier followed by a display mask with bits 0, 1 and 2 for ambient, particles and icon. This pending level cannot coexist with active poison. Bits 0 through 5 require a fixed farm animal with AI and gravity disabled.
- Bit 6 adds a 32-bit float for the raw previous hit when a living, protected actor survived more raw damage than its maximum health. The ordinary previous-hit field is then saturated at the species maximum. The extra value expires with protection. An equal or weaker hit is blocked even if Resistance has since expired. A stronger hit applies the current reduction to the difference.
- Bit 7 and all unused display bits are reserved. A world without these fields retains its earlier encoding.

Marker 117 requires v15 and base 55. It appears only when an animal or endermite retains an attacker reference or an extra hurt timestamp. After the optional marker 116 field, each such species has a flags byte. Bits 0 and 1 indicate a player credit source and a last attacking mob. They share one nonzero UUID when both are present. Bit 2 preserves the original Anvil timestamp before the first turn. Bit 3 indicates a nonzero mob timestamp. All higher bits are reserved. The selected fields follow in order, with the UUID first if either source is present, then signed 32-bit player, mob and original timestamps if bits 0, 3 and 2 respectively are set. The player clock agrees with marker 114 on a live actor. A dead body cannot grant further experience. Older checkpoints with anonymous credit keep their original bytes.

Marker 116 requires v15 and base 55. An Anvil load can leave a farm animal with a hurt animation that no longer blocks a new hit. Each farm animal in a marked snapshot or column carries an unsigned byte after any marker 115 field. Only an active imported animation needs the extension. At least one animal must carry a remaining time of 1 to 10. Zero denotes no separate timer. A protected wound, a snowball contact or death excludes this value. Ordinary native saves retain the original protection clock without marker 116.

Marker 115 requires v15 and base 55. It records active fire on an uninjured farm animal, or any fire clock above 100 ticks on a farm animal or endermite. In a marked snapshot or column, append an unsigned two-byte field after any marker 114 counter on every farm animal and endermite. Zero leaves the existing marker 92 or 109 field authoritative. A positive value replaces that field, which must be zero if present. The largest active value is 32767, matching the positive range of the signed short `Fire`. Shorter clocks on injured animals and endermites retain the old representation. A decoder rejects duplicate clocks, noncanonical short clocks or an unnecessary marker. Each column selects its own markers.

Marker 114 requires v15 and base 55. It preserves the remaining time for awarding experience after a player hit. It is present exactly when at least one living farm animal or endermite has a positive counter. In a marked body, append one unsigned byte per farm animal and endermite after its other entity fields, including any list from marker 112. Zero means no remaining credit, and 100 is the maximum. A dead body cannot retain credit. Each independent column makes the same decision from its own entities. An older body starts with zero credit and an expired counter leaves the earlier encoding unchanged.

Marker 113 requires v15 and base 55. It is present exactly when a chunk has a nonzero inhabited time. A marked checkpoint adds one minimal, nonnegative VarLong after the reload clocks of each chunk, before any stored biome palette. Each separate column uses its own marker. Inline lifecycle records, including empty columns in secondary dimensions, retain their counters without requiring a separate terrain file. A terrain edit still needs its own column payload. Zero in every column leaves the older checkpoint and column encodings unchanged.

Marker 112 requires v15 and at least one endermite or livestock record. It appears only when an endermite or an uninjured animal has active effects. In a marked body, append an effect list to each endermite and each animal with no active injury, using the same list encoding as the living player. Injured livestock continue to use the earlier animal effect record exclusively. The marker is independent of a potion still in flight.

Marker 111 requires v15 and base 55. It marks only snapshots and columns containing a player-thrown splash potion. The entity carries its seeded random stream and water history. After the stream, write a flags byte, owner UUID, yaw and pitch floats and one complete splash potion item. Bit 0 records separation from the owner. Bit 1 is mandatory even when the item has no components. Higher bits are invalid. Components must belong to the release of the world.

Marker 110 requires marker 58, v15 and 1.21.8. Include it when a cow, a pig or a chicken outside the offspring profiles has a non-temperate variant. In a marked body, append one variant byte to each of those eligible animal records (0 temperate, 1 warm, 2 cold). Every cow and pig qualifies, including offspring. Hatched and bred chickens use marker 102 exclusively. If both markers appear, other chickens have zero in the marker 102 slot followed by the marker 110 byte. Sheep have no variant slot.

Marker 109 requires marker 107. Include it when at least one endermite in the snapshot or column has nonzero combat or pursuit state. In a marked body, append 27 bytes to each endermite's marker 107 data. Store the target player UUID (all zero for none), a float for the protected hit amount, a two-byte idle counter, then one byte each for the attack delay, unseen time, search delay, local waypoint and arrow fire (0 to 100 ticks). Zero values restore the idle state. An unmarked body has no extension and keeps its original digest.

Marker 108 requires v15 and base 55. It appears only in the world header and only for nonempty command storage. Individual columns reject it. After the optional scoreboard, custom boss bars and display order, write a two-byte entry count followed by entries in strictly increasing resource ID order. Each entry contains the same fields as tag 95, with big-endian lengths and a nonempty compound. Removing the last key restores the earlier layout.

Circuit accepts up to 4,096 entries and 8 MiB of compound data in total. An ID may use up to 256 bytes. Each value is limited to 256 KiB, 4,096 tags including its root, 512 fields in any compound and depth 64 with the root at depth zero. Duplicate field names, invalid modified UTF-8 and trailing bytes are rejected. Array elements count toward the byte limit. Each array counts as one tag.

Marker 107 requires v15 and base 55. It appears exactly when a snapshot or column contains an endermite. After the entity's own random state, each endermite stores a two-byte lifetime (0 to 2399), four floats for yaw, pitch, head yaw and health, then one byte each for hurt and death time. These are separate from the runtime tick counter, which resets on a chunk reload. Every endermite needs a generated host column and a seeded stream. Marker 121 preserves additional traits and lifetimes outside the original range.

Marker 106 requires v15 and base 55. It marks the world header exactly when one or more offline players own suspended pearls. Columns reject this marker. A live pearl in a level still uses 105. Each player record ends with a VarInt count and the saved flights in order. Each flight stores a dimension byte, UUID, three doubles each for position and velocity, the 48-bit random state in a signed long, yaw and pitch as floats, and a flags byte. Bit 0 records departure from the owner. Bit 1 adds one pearl stack with its components. The player record supplies the owner. The runtime ID, ticket clock and water contact are temporary. The owner must have an avatar, no presence and no active pearl. Occupied UUIDs include all saved flights. Anvil export refuses a suspended pearl.

Marker 105 requires v15 and base 55. It appears exactly when the snapshot or column contains an ender pearl in a level. The stored throw uses the owner, rotation, flags, water contact and random state layout of 104 with the pearl item. One byte after the optional item gives the remaining turns until ticket renewal (0 through 39). The enclosing level gives the flight dimension. The owner may be in a different dimension. A pearl alone needs no bottle marker. Anvil export refuses an active pearl.

Marker 104 requires v15 and base 55. It appears only in snapshots and columns with a player-thrown experience bottle. Each bottle keeps its own seeded random state. Its shared water-contact field records immersion at the end of the last turn. The next byte records separation from the owner in bit 0 and a custom stack in bit 1. Other bits are invalid. The owner UUID, yaw and pitch floats follow, then one bottle with matching components if bit 1 is set. A plain bottle needs no stack. This layout is independent of dimensions and the egg marker. Anvil export rejects an in-flight bottle.

Marker 103 requires v15 and marker 101 or an animal activity marker. It occurs exactly when a saved level outside the Overworld contains a player egg or active livestock. The enclosing level identifies the host without adding bytes to individual entities. Young and grown offspring retain their existing origins. Adults placed by a spawn egg in the Nether or End have origin 11 for cows or 12 for chickens, sheep and pigs. These two origins are invalid in the Overworld. Other adult origins are invalid in those two dimensions. Stationary chickens alone retain the old layout.

Marker 102 requires v15 and the active chicken marker 72. It applies to hatchlings and non-temperate offspring. Append one byte per chicken after the existing animal data. The low two bits store the variant (0 temperate, 1 warm, 2 cold). Only protocol 772 supports warm and cold variants. Bit 2 records hatching and is independent of color and age. Higher bits are invalid. A hatchling without walking steering also stores its original yaw as a finite float in degrees from −360 through 360. Walking chickens retain the existing steering field. The variant and hatch flag require a born or walking offspring profile. Ordinary temperate offspring keep the original encoding.

Marker 101 requires v15 and base 55. Only snapshots and columns containing player-thrown eggs use it. Each egg requires a seeded random stream. The random state is followed by a flags byte, the owner UUID and finite yaw and pitch floats. Bit 0 means the egg has left the owner. Bit 1 appends a stack of one egg. Ordinary eggs without components omit the stack. Blue and brown eggs require protocol 772. Higher bits are invalid. Anvil export rejects these projectiles.

Marker 100 requires v15 and marker 58. Its lifetime is independent of the projectile. A checkpoint or column with a snowball impact ends each animal record with a byte. Zero means absent, 1 represents residual motion of an otherwise immobile animal, and 2 through 11 mean 1 through 10 remaining protected turns. A nonzero damage cooldown excludes this state. It cannot represent an arrow wound or cause the animal to lose health. Absent impacts preserve earlier encodings.

Marker 99 requires v15, persistent identities and base 55. Only snapshots and columns with a player-thrown snowball use it. Each snowball in that body adds a flag byte after its random state. Zero keeps the old ownerless record. Bit 0 introduces a player UUID and two finite floats for yaw and pitch. Bit 1 means it has left the owner, and bit 2 appends a single snowball with its nonempty component patch. Both require bit 0. The remaining bits are reserved. An ordinary throw carries no stack. World loading verifies component data even while the projectile is inactive. Anvil export refuses player snowballs. Import rejects owned or customized snowballs, or counts and omits them under explicit substitution.

Marker 98 (v15) requires 58. It appears only in checkpoints or columns containing a nonwhite sheep. Each sheep in that body then has an unsigned color byte after the optional sheared flag and before the optional grazing clock. Colors run from 0 (white) to 15 (black). A sheared adult keeps its underlying color. No other species has a color byte. White-only bodies retain their original encoding.

Marker 97 (v15) retains fractional health or a fractional previous hit for an animal with an injury record. It requires 58 and either 85 (landing) or 91 (direct damage). At the end of each animal record, after any effects, a byte selects the remaining health (bit 0) and previous hit (bit 1), in that order. Each selected field stores a finite positive non-integer binary32 value below the species maximum. Other bits are zero. For fractional health the ordinary damage byte is the larger of one and the maximum health minus the ceiling of the remaining health. For fractional previous damage the ordinary hit byte is the larger of one and the floor of the hit. These bytes retain the existing injury and death discriminators. A reader rejects inconsistent pairs and empty extensions. Whole values alone never require 97.

Marker 96 preserves a dropped item's pickup recipient (v15, base 55). If any item in the record has a recipient, append a presence byte to each item after its optional Nether entry, then the nonzero UUID (two 64-bit words, high first) when present.
The recipient can be offline. It does not claim an entity identity. Owned items need a known host column, including during cold storage. A stale or unused marker is an error. Public-only saves keep their previous layout.

Marker 95 retains active animal effects and post-hit recovery under v15, base 55. It requires animals (58) and an injury layout. Append a recovery bool and an effect list to every animal after its optional injury fields. Use the player list encoding, with strictly ascending effect IDs and decreasing amplifiers within a stack. A hidden level may expire while hidden. The first level must be active. Only injured records can carry effects.

Recovery is true exactly when cumulative loss falls below retained arrow loss (91), or when a later landing (85) is fully healed. A retained arrow loss cannot exceed the species' maximum health. A fully healed landing has zero cumulative loss and no retained arrow loss. This permits full health with residual motion and a running hurt timer. When no animal retains effects or recovery, omit 95 and both fields. Old readers reject the outer marker.

Marker 94 requires v15, base 55, animals (58) and arrow wounds (91). It extends stationary and controlled records only. Write the three injury bytes, arrow loss and optional burn clock (92) after the animal data, including any activity fields. Omit the landing flag for both profiles even when another animal requires marker 85. A fixed profile without a wound writes all zeroes in a mixed body. An injured one must have a positive arrow loss and may retain residual velocity without becoming a walking animal. The last such wound leaving a checkpoint or column restores the previous encoding.

Marker 93 preserves ammunition carried by a player arrow. It requires marker 90 in the same snapshot or column. Bit 4 of a shot's flags appends one item stack after the enchantment levels. An unmodified ordinary arrow omits the flag and the stack. A spectral arrow, a tipped arrow or an ordinary arrow with components has count one and no damage. A shot without a permitted stack, a stack from a different protocol or a marker without ammunition is invalid. Removing the last such arrow restores the earlier layout.

A player arrow's carried stack is independent of the legacy entity stack. Opening a live world validates its protocol components and requires an ammunition decoder before WAL replay. An intangible arrow must also have restricted pickup. Losing a potion in the ground clears the stack and preserves the pickup flag. The last such arrow can therefore return its column to the older representation. A physical server start is represented by the ordered LevelsStarted input. Reopening a replay checkpoint alone cannot restart the embedded potion timer.

Marker 92 preserves ongoing fire after a flaming arrow hit. It requires v15, base 55 and a layout with animal injuries (74, 76, 78, 79 or 94). Append one unsigned byte to each injury record after the optional landing and arrow loss bytes. Values 1 through 100 count remaining active turns and require positive cumulative damage. Zero denotes an unlit body. Marker 91 retains its own meaning and remains present while the latest injury is an arrow wound. A later landing can replace that wound without extinguishing the animal. When the last timer clears, omit marker 92 and all its bytes.

Marker 91 preserves arrow wounds independently of a surviving projectile. It requires v15, base 55 and an animal injury layout (74, 76, 78, 79 or 94). In a marked checkpoint or column, append an unsigned byte to each animal injury triplet after any marker 85 landing flag. A nonzero byte records the most recent arrow loss, bounded by the animal's accumulated damage and mutually exclusive with the landing flag. A fatal shot can be saved at death time zero. Removing the final arrow wound restores the previous encoding.

Marker 90 requires v15 and base 55. A checkpoint or column uses it only if it contains an arrow shot by a player. After each arrow's random state, a byte is zero for an ordinary arrow or carries the shot flags. Bit 0 is required on a shot. Bits 1, 2 and 3 indicate creative-only pickup, critical flight and departure from the shooter. Higher bits are reserved. The rest of a shot is the owner's UUID, a shake byte from 0 through 7, finite Float yaw and pitch, then the Power and Punch levels as two unsigned bytes. The owner's current connection and location are irrelevant. Removing the last player arrow restores the prior encoding for that scope.

Marker 87 requires v15 and at least one configured passive spawner or an adult it created. Origin 9 uses the cow layout and origin 10 uses the flock or pig layout. The origins remain meaningful after the cage is gone. Ambient generation (86) is independent. In a marked record each block entity of kind `other` carries one extra byte after the beacon flags. Zero preserves the old opaque record. Values 1 through 4 encode chicken, cow, sheep and pig. Seven signed 16-bit fields follow a nonzero species in the order delay, minimum and maximum delays, spawn count, nearby limit, player range and spawn range. The active record has no opaque data, inventory, or other block state. Its overworld host must be the ordinary spawner block and have a unique creation order. New configurations use command tag 81, which adds the same species and seven values to tag 62. Ordinary command and direct writes keep their old encodings. Anvil export writes the selected species and one matching alternative with weight one. Import keeps spawners opaque unless explicitly enabled. With active import, both the selected entry and its alternatives must match the supported profile. Missing block entities, extra fields and nonstandard component data stop the conversion, even with substitution enabled. Native history retains creation order. Anvil import assigns fresh order by position, as for other block entities.

Marker 86 requires v15 and a natural adult in the overworld. Origin 7 uses the cow walking layout (69). Origin 8 uses the walking sheep or chicken layout (78) or the pig layout (79). The origin occupies the existing byte. These values distinguish ambient groups from persistent summons and bred animals. Both a missing marker and a marker with no natural adult are invalid. The marker describes saved animals independently of whether the server may generate new groups.

Marker 85 requires v15 and a stored impact injury in a cow, sheep or pig. In a marked snapshot or column, each non-chicken injury record (74, 76, 78 or 79) appends a boolean after the damage, hurt time and death time. True records damage that includes a ground impact, even after the hurt timer expires. A fatal impact can have zero health, hurt time 10 and death time zero at the end of its first turn. Without this flag the existing void injury constraints still apply. Other columns keep their earlier bytes.

Marker 83 requires v15, marker 71 and a sheep with a nonzero grazing timer. After the optional coat byte and before feeding data, each sheep in the marked record carries one unsigned byte. Zero means idle. Active values range from 1 through 39. A grazing sheep can have an intact or sheared coat. A record without any active grazing retains its older layout.

Marker 82 requires v15, marker 58 and a sheared adult white sheep. The affected snapshot or column stores a boolean after the timer fields of every sheep and before optional feeding or activity data. Other species have no such field. The marker disappears when no sheared sheep remain. Older records represent an intact coat.

Marker 80 requires at least one walking adult with an active food route or a nonzero restart delay. Its species must be marked separately (69 for cattle, 78 for sheep or chickens and 79 for pigs). Under marker 80 every walking animal, including idle walkers, has three bytes directly after its steering fields. Other animals have no extra bytes. They encode an active flag, a remaining delay (0–99 turns) and a waypoint (zero for none or 1–9 in the same local grid as courtship). Only an active route may have a waypoint. An active route cannot also be delayed. The food route never stores a mate UUID or an online session identifier. A stopped route with no delay has all three bytes zero. Checkpoints and columns select this marker independently.

Marker 79 requires v15, base 55, marker 58 and at least one unsaddled pig. For each pig, the timer and optional feeding data are followed by a profile byte. Profile 0 is stationary. Other profiles carry the decision and optional mate identity and elapsed time. Walking profiles also carry yaw and the waypoint code. Each newborn (2) and walking pig keeps the three injury bytes, including all zeros for a healthy animal. Pigs never select cattle, sheep or chicken markers. Anvil export accepts the farm animal profiles described below.

Marker 78 adds walking sheep and chickens in v15. It requires marker 58 and the corresponding species markers (71 or 72). The entity kind carries the species and each walking record retains its origin (5 for summoned, 6 for a world-born adult activated by feeding, with other walking origins under 86, 87 and 103). Each walking animal carries five steering bytes and three injury bytes. A sheep has no egg timer. Each chicken retains its own timer. Cow steering (69 and 76), newborn injury (74), and player travel (77) keep their original layouts. Anvil export accepts walking records only in the imported farm animal profile described below.

Marker 76 preserves injuries on walking cows in v15. It requires 69, 63 and 58 on base 55. If a walking cow has an injury or falls below the Overworld floor (Y = -64), every walking cow in that stream carries the three injury bytes after its steering fields. This also protects the descent before the first damage tick from old readers. The format of a healthy, in-bounds walking cow alongside an injured newborn in an older stream remains unchanged. Markers 76 and 74 apply independently, both to a full snapshot and to each column.

Marker 74 requires v15, base 55, marker 58 and at least one of 63, 71 or 72. Use it only when a naturally born animal has nonzero void damage. It appends three unsigned bytes to each origin-2 activity record in that stream. They store damage already taken, remaining hurt time and elapsed death time. A lethal hit starts at death time 1. No record persists at 20. A healthy sibling in the same stream carries three zero bytes. Stationary and controlled adults have no injury fields. The original bytes return after the last affected record disappears.

Marker 73 requires v15 and marker 62. It distinguishes Nether item entry and cooldown from End portal state.

Markers 71 (white, unsheared sheep) and 72 (chickens) require v15, base 55, persistent identities and marker 58. Each applies to one species only and appears exactly when that species has breeding activity. A marked species appends an origin byte to every one of its animal records. Zero denotes a stationary animal and ends the record. Origin 1 denotes a zero-speed adult and 2 a naturally born animal. Both store a decision phase, a strict target presence flag and, for a present target, the nonzero partner UUID and elapsed intervals. The usual signed egg timer remains mandatory for every chicken and absent for all sheep. These records cannot carry steering or implicitly convert a cow, sheep or chicken into another species.

Marker 69 requires marker 63. A walking adult stores a single-precision yaw and a one-byte horizontal waypoint immediately after its activity. Zero means no waypoint. Values 1 through 9 name the surrounding three-by-three square in row-major order. The origin byte distinguishes a summoned walker (3) from a walker born in this world (4). Both use the same steering record. A cow born here without steering (2) keeps its original bytes across a read, a save or simple aging. Unknown origins and walking records without the marker are invalid.

Marker 64 requires v15 and persistent identities. It appears exactly when at least one dropped item has gravity disabled. Each dropped item in the marked record stores a strict boolean after its optional rotation, command origin and portal state. Missing flags mean normal gravity. Command origin, portal state and gravity remain independent. Disabling gravity alone does not require a generated host for an otherwise valid waiting drop.

Marker 65 requires v15, a persistent namespace and marker 62. It is present exactly when at least one item is waiting to return from the End. Every dropped item in the marked record carries one strict boolean after the portal fields and optional gravity flag. A true return flag requires a generated host in the End, zero cooldown and a false entry flag. Earlier item formats always decode with a false return flag. An entry flagged in the End remains invalid.

Markers 68 and 67 require v15. A nonempty custom boss bar list selects 68. A nonempty scoreboard selects 67. Both can appear in one header. In the payload the scoreboard comes first, followed by custom boss bars, then the game rules. The records persist the state needed to restore the displays. Pending command responses and connection-specific display IDs are not saved.

Marker 66 requires v15, base 55 and persistent identities. Writers include it when at least one scheduled block tick names a registry target. In a marked record every block tick of type `other` carries a canonical nonnegative VarInt after its suborder. A positive value is the default state ID of the target block in the selected registry. Different targets can share a position. Zero preserves a historical tick whose block name is unknown and reserves the entire registry slot at that position. A slot cannot mix historical and named ticks. Marker 66 alone does not change fluid ticks or block ticks with dedicated types. Each column selects its own markers. Recovery checks the generation header against the combined state.

The generation header uses the format selected for the entire snapshot, including waiting items and entities in unchanged columns. Each column may carry 74, 73, 72, 71, 69, 66, 65, 64, 63, 62, 61, 60, 59, 58 and 56 in that order over the same base and never carries 57 or the generation restart flag. The generation index version still describes ownership. Readers check the markers after attaching the columns, so a split header without its terrain cannot trigger a false rejection. Earlier readers refuse an enhanced checkpoint or generation even with a readable previous generation. Only an original version 53 checkpoint qualifies for format 53 identity migration.

Named sequences first appeared in version 24. A complete snapshot in versions 24–56 that relies on a sequence alone to retain a dimension is noncanonical. Readers explicitly reject this case and refuse to fall back to an older generation that could overwrite those sequences. Ordinary checksum damage still permits recovery from a valid previous generation.

Versions 1–52 remain readable under the historical rules.
- versions before 53 have no beacons with rules of their own and no beacon payment slots: beacons come back as the modeled blocks, their block entities keeping the levels and powers their saved data names (`Levels`, `primary_effect`, `secondary_effect`; a name they kept is not carried over), and one without a block entity gets an empty one; no player has a payment in a beacon window;
- versions before 52 keep no recipe placed into an open crafting table: its grid makes the first recipe that takes it;
- versions before 51 keep no crafting recipes known to players: none is known until the player joins again;
- versions before 50 name no hotbar slot in players' presences, and their maps no holders: the first slot is in the main hand, and no one has explored a map;
- versions before 49 have no maps and no open cartography tables: none was made, none is open;
- versions before 48 have no chiseled bookshelves with rules of their own: they come back as the modeled blocks with empty block entities;
- versions before 47 have no shulker boxes with rules of their own: they come back as the modeled blocks with empty block entities (contents an earlier Anvil import kept in their saved data are not carried over);
- versions before 46 have no ender chests with rules of their own and no ender inventories: ender chests come back as the modeled blocks with empty block entities, and players' ender inventories are empty;
- versions before 45 have no composters with rules of their own: they come back as the modeled blocks;
- versions before 44 have no barrels with rules of their own: they come back as the modeled blocks with empty block entities;
- versions before 43 have no chest viewers and no trapped chests with rules of their own: nobody views a chest, and trapped chests come back as the modeled chests with empty block entities;
- versions before 42 have no lecterns with rules of their own: they come back as the modeled blocks with empty block entities;
- versions before 41 have no open enchanting tables and no enchantment seeds: none is open, and each player's seed is Circuit's own from the player;
- versions before 40 have no open anvils: none is open;
- versions before 39 have no recipes a furnace cooked: none are kept;
- versions before 38 have no entity randoms: each is seeded with its entity's id when first used;
- versions before 37 have no player experience: players have none;
- versions before 36 have no experience orbs: entities have no experience and one orb;
- versions before 35 have no brewing stand block entities: brewing stands were blocks without rules of their own, and they come back as the modeled blocks with empty block entities;
- versions before 34 have no open looms: none is open;
- versions before 33 have no open grindstones: none is open;
- versions before 32 have no crafter block entities: crafters were blocks without rules of their own, and they come back as the modeled blocks with empty block entities;
- versions before 31 have no open smithing tables: none is open;
- versions before 30 have no open stonecutters: none is open;
- versions before 29 have no open crafting tables: none is open;
- versions before 28 have no furnace times, and their furnaces, smokers and blast furnaces were blocks without rules of their own: they come back as the modeled blocks with empty block entities;
- versions before 27 have no random-tick position state: each level's starts at 0;
- versions before 26 have no difficulty: the world is peaceful until the server sets the configured one at its start;
- versions before 25 have no fall distances: every entity starts its count again;
- versions before 24 have no random sequences: each loot table's starts when it is first used, with the default settings;
- versions before 23 have no minecart yaw (0, not flipped);
- versions before 22 have no redstone torch turn-offs;
- versions before 21 have no piston pushes: no entity was pushed in the tick;
- versions before 20 have no minecarts or boats;
- versions before 19 have no arrows;
- versions before 18 have items at full health;
- versions before 17 have no primed TNT;
- versions before 16 have no falling blocks;
- versions before 15 have no entities waiting to come back with a reloaded chunk;
- versions before 14 have no entity tick counts: an item's is its age, which nothing reset before;
- versions before 13 store entity positions and velocities in 1/4096-block units, which are read exactly as doubles, and no level random: each level's is seeded as for a new world, from the seed and the level; their entities are items;
- versions before 12 have no weather: clear, with every timer at 0;
- versions before 11 have no day time: it is 0;
- versions before 10 have no game rules: every rule has its default;
- versions before 9 do not record when saved columns dropped: their pending ticks wait from the checkpoint's tick;
- versions before 8 have untyped tickets: each is read as a forced ticket of level 31 over its radius (its load radius is dropped), and each ticking column as entity ticking, each border column as border without simulation;
- versions before 7 hold the overworld alone, and their tickets are the overworld's;
- versions 1–4 also predate the registry: their block states are a subset of `circuit-blocks-1` and are read as such;
- versions before 6 have item stacks without components.

The body holds:
- the time, the entity id counter, counted over all levels, the tick the levels last started, the game rules away from their defaults (name and value), the day time, the weather (timers, flags and levels), the settings new random sequences start with (salt and flags), and the difficulty;
- per level (overworld, Nether, End; only those with columns, players, an active tick or named random sequences): its counters, the last tick it had players or forced chunks, the state of its level random and of its random-tick position generator, the players in it (position and whether a spectator), columns with their load and simulation levels, the tick a saved column dropped and the tick a reloaded column resumes, palette-packed sections, block entities, entities (their kind, tick count, position and velocity as doubles, an item's stack, age, pickup delay and health, a falling block's state and fall time, primed TNT's fuse, an arrow's being stuck, life and fire, a boat's wood, last state and last vertical move, a minecart's water, the tick and amount of its last push by moving blocks, how far it has fallen, and for an entity of a reloaded chunk the tick it comes back), scheduled ticks, pending block events, the recent turn-offs of its redstone torches (position and tick, for their burnout) and its loot tables' random sequences (id and state, by id);
- chunk tickets: type, level, square radius, the tick their lifetime ends and their level (dimension);
- player inventories: the 46 slots, the carried stack, a drag in progress, an open crafting table's result, grid and the recipe placed into it from the recipe book, an open stonecutter's input, result and chosen recipe, an open smithing table's and grindstone's slots, an open loom's slots and chosen pattern, an open anvil's slots, typed name and cost, an open enchanting table's slots and offers, an open cartography table's slots, an open beacon's payment slot, the player's enchantment seed once enchanting changed it and the chest, barrel or ender chest the player views, the player's ender inventory, and the crafting recipes the player knows; item stacks carry their damage and their other data components;
- block entities' components (a container's name), a chest's or barrel's viewers, a beacon's levels, powers and whether its beam was open, and the saved data of block entities of blocks without rules of their own (empty for one a player placed: an Anvil export writes the official defaults of its type);
- named extras, such as the server's metadata and player positions.

Light is not saved: it is a function of the blocks, and the engine computes it again after a restart.

Decoding checks every length, count and the digest. The engine's restoring constructor then checks the semantics: positions inside known columns, valid block states, and no duplicate ids. The server checks every item component of the checkpoint and the log as it checks a client's, and refuses a world with components of another protocol or outside the registries it synchronizes. A restored engine continues exactly like the one that produced the checkpoint.

Server metadata version 17 prefixes a typed version 4 or 5 record for an experimental fixed plains habitat. It is incompatible with custom palettes, blob trees (18), density presets or heading overrides. It identifies the replay mode even when the checkpoint contains no natural adults. The server checks it before replaying the first log entry. Worlds without this setting retain their existing metadata bytes.

The server's metadata records the fingerprint of the [data packs](DATA_PACKS.md#the-worlds-data) the log was written with; a server with other data refuses to replay that log.

Log segments start with `CIRCWAL` and a format byte:
- 17: commands include closed windows that name their block;
- 16 (read only): commands include window buttons of creative players;
- 15 (read only): commands include names typed into anvils and experience changes;
- 14 (read only): summoned experience orbs carry their value, count and age;
- 13 (read only): commands include slot toggles;
- 12 (read only): commands include window buttons;
- 11 (read only): commands include closed windows whose items drop;
- 10 (read only): commands include the difficulty;
- 9 (read only): commands include summoned entities, player uses with where they clicked and items used along the view;
- 8 (read only): spawned items may carry a pickup delay and an age;
- 7 (read only): positions and velocities in commands are doubles;
- 6 (read only): commands include the weather;
- 5 (read only): commands include day times;
- 4 (read only): commands include game rule changes;
- 3 (read only): tickets are typed, and commands include players' presence and server starts;
- 2 (read only): commands name their level; tickets are read as forced ones;
- 1 (read only): overworld commands whose stacks carry components;
- 0 (read only): records written before stacks carried components.

A world directory written by an earlier release (version 6 checkpoints, format 1 segments, `circuit-reference-rules-v7`) is kept as a test fixture (`tests/fixtures/storage/`). `storage_tests` checks that other rules refuse it, and that under its own rules every record is read (tickets as forced ones, commands as the overworld's) and new records use the current formats. The server opens such a world only through `--migrate-world`, which needs a world stopped cleanly (no log after its last checkpoint). A world whose server metadata predates typed tickets (metadata version 3) keeps none of its tickets: they were all spawn and player tickets, and the server adds them again. A world written and stopped by the last `circuit-reference-rules-v9` server (game rules, day time, weather and a forced chunk set) is kept as a second fixture: `server_tests` checks that it is refused, migrates with `--migrate-world`, and opens under the current rules with its state. A world written and stopped by the last `circuit-reference-rules-v10` server, 20 ticks after a player primed TNT in a forced chunk, is a third: `server_tests` checks that it is refused, migrates, and opens with the primed TNT, which explodes when its saved fuse runs out. A world written and stopped by the last `circuit-reference-rules-v11` server, 3 seconds after a player started a flying engine toward an obsidian wall in forced chunks, is a fourth: `server_tests` checks that it is refused, migrates, and opens with the engine in flight, which flies on until the wall stops it. A copy that is stopped and started again 40 ticks later holds the same machine at every tick as one that runs without stopping.

## Anvil import and export

Circuit can use [superflat](https://minecraft.wiki/w/Superflat) layers from `level.dat` to generate unexplored overworld columns. The following requirements apply to both supported versions.

- In `Data.WorldGenSettings`, both `generate_features` and `bonus_chest` must be present as Byte tags set to 0.
- In `dimensions`, the `minecraft:overworld` entry must have type `minecraft:overworld` and its generator must have type `minecraft:flat`.
- For a nonempty stack, the generator's `settings` compound must contain exactly the five [supported settings](SERVER.md#layered-flat-overworld). By default the biome must be `minecraft:plains`, `features` and `lakes` must be Byte tags set to 0, and `structure_overrides` must be an empty list. Each entry in `layers` must contain only a supported String `block` and an Int `height`. The stack must leave at least two blocks of headroom.

For decorated flat terrain, supply the same flat settings and single directory pack at import. The writer preserves the feature flag, layer stack, seed, fixed plains biome, disabled structures and the standard Nether and End generator settings. Only overworld chunks are converted. The pack must define one dry plains biome with eleven decoration steps, one supported tree placement and one configured tree. No carvers, spawn entries or extra resources are allowed. A different pack, spawn, heading or generator is rejected. Existing full columns take precedence over regenerated foliage. Pristine column omission requires the same exact match on import as on a native save. An incomplete chunk can still be skipped, and a future crown that depended on generation order can differ from a particular reference run.

For a named custom density world, the Anvil writer emits just the overworld, the selected biome source, a named noise settings ID, the original seed and no structures or bonus chest. It records `vanilla` followed by one `file/` pack. Only external JSON for the selected biomes, world presets, noise settings, noise and density functions is carried in the pack. The reader verifies this selection, the exact generator compound, the resource names and bytes, and the biome in every full section. An altered or missing pack cannot be replaced by block substitution. Returning to native storage preserves the imported block state in existing columns and selects metadata 14, 15 or 16 for future generation. Import rejects a biome edit that the selected generator cannot reproduce, even in substitution mode. With omission enabled the import checks pristine columns before the first checkpoint.

The server imports a single standard biome together with its explicit flat layers. The low-level Anvil API provides the same option. Callers that retain both fields can set `ImportOptions::read_flat_biome` and take `ImportReport::flat_biome` together with `flat_layers`. With the API default, a non-plains generator with positive layers is omitted with a warning and saved terrain is still eligible for import. The server enables the fixed biome reader.

For an empty layer list the server enables `ImportOptions::read_empty_flat` as well. The biome must be `minecraft:the_void` with features and lakes disabled. The `structure_overrides` key may be absent or an empty list. Preserve the resulting `ImportReport::void_preset` in `ExportOptions::void_preset`. The preset is independent of the current column contents. A reader that cannot retain the preset must refuse this input, including in substitution mode.

When enabled, the reader requires a fully qualified biome name from the selected version's registry in the flat settings. A non-plains biome requires the complete supported generator. Each imported full column must declare all 24 section heights exactly once, including air sections, in any order. Each must have a single String palette entry matching that biome and no packed biome data. Only extra light sections just above or below the world are allowed. The reader checks duplicate NBT keys in `level.dat` and, for a non-plains generator, in terrain records. Both import policies reject malformed or conflicting fixed biome data.

`ExportOptions::flat_biome` defaults to `minecraft:plains`. Export writes the name into the generator and every section. Other names require valid explicit layers and a matching registry entry.

Import rejects conflicting settings supplied by the caller. A single stone layer above optional air can use the earlier floor representation. The conversion API can export a legacy floor anywhere from Y −64 through 319. Floors at 318 and 319 lack the headroom required to restore the generator on import. With an unsupported generator, existing columns can still be imported subject to the content limits below. New columns then use Circuit's floor generator and may diverge from the original terrain.

`SpawnX`, `SpawnY` and `SpawnZ` in `Data` default individually to 0, 1 and 0. Both import policies require each supplied coordinate to be a Byte, Short, Int or Long within the signed 32-bit range. Anvil records the height of the player's feet. Circuit stores the ground one block lower. Both heights must fit in that range, so import rejects `SpawnY` of −2147483648 and export rejects ground Y of 2147483647.

```bash
xmake run circuit-server --import-anvil /path/to/java-world --world "$PWD/worlds/imported"
xmake run circuit-server --export-anvil /path/to/new-java-world --world "$PWD/worlds/imported"
```

Import reads the source world and never writes to it. It creates a new world directory and refuses one that already holds a world. Export reads the latest durable state of a world directory and writes no world file to it. It takes ownership of the directory, so it refuses a world while a server runs on it. It writes a new world to a temporary sibling directory and renames it at the end, and it refuses a target that exists.

The selected game version determines the block palette, item table, component codec and DataVersion throughout the conversion. Java Edition 1.21.4 uses 4189 and 1.21.8 uses 4440. Both read and write the overworld. The level must match the selected version. With the default policy, chunks and saved data from a different release fail import too.

**Other dimensions.** Import checks the Nether (`DIM-1`) and the End (`DIM1`) separately. Any nonempty region file in `region`, `entities` or `poi` counts as evidence of that dimension, even in the absence of terrain. The check uses the file name and size and does not decode the contents. A saved forced chunk also counts. Default import refuses these dimensions. Explicit substitution omits them and reports each affected dimension once. Missing directories and zero-byte region files alone have no effect. Failure to inspect a directory or a matching region file stops either import policy.

**Forced chunks.** A save can name permanently forced overworld columns in `data/chunks.dat` before any of them exist in the region files. An absent file means an empty selection. Circuit omits the file when exporting an empty selection. Both formats below were checked against saves from the corresponding official server after `/forceload add` and removal.

| Release | Contents of the gzip-compressed NBT file |
| --- | --- |
| 1.21.4 | `DataVersion` 4189 and the Long array `data.Forced`. Each Long holds signed X in the low 32 bits and signed Z in the high 32 bits. The empty array is valid. |
| 1.21.8 | `DataVersion` 4440 and the list `data.tickets`. Each supported compound has a String `type` of `minecraft:forced`, an Int `level` of 31 and an Int array `chunk_pos` containing X and Z. An empty save can omit the list. |

The conversion API returns the selection in `ImportReport::forced_chunks`. The imported dump contains no tickets. The caller assigns ticket IDs and supplies a unique list sorted by X then Z in `ExportOptions::forced_chunks` to write it back. This keeps transient session tickets out of the exported selection. Both border rings around each forced column must fit within the world. Malformed files, duplicate forced positions and out-of-bounds positions fail under either import policy. Other ticket types, levels and extended ticket payloads require explicit substitution, which reports and drops those entries. Saved tickets in the Nether or End stay separate from the overworld and require substitution to omit.

The file is limited to 16 MiB both before and after decompression. `ImportOptions::max_chunks` limits the number of ticket records per file independently of the number of terrain columns. The default is 65,536. Unsupported tickets count toward this limit. Export checks the default limit, ordering and bounds before creating a world directory.

**World boundary.** Both official releases can save complete terrain columns beyond the playable area, even after the forced marks have been cleared. Circuit accepts horizontal block and entity coordinates from −30,000,000 inclusive to 30,000,000 exclusive. The equivalent range for each chunk coordinate is −1,875,000 through 1,874,999.

Default import rejects a world with full columns outside these bounds. Explicit substitution skips each such column and its contents, with separate counts for the columns, block entities, scheduled block ticks and scheduled fluid ticks. Entity records outside the world are also reported and omitted. All full columns count toward `max_chunks`, including those skipped. Substitution cannot override the requirement that both rings of a saved forced ticket fit inside the world.

A region name must allow all 32 positions along either axis to fit in signed 32-bit chunk coordinates. Block entity and scheduled tick positions must fit in signed 32-bit block coordinates. Invalid coordinates of these kinds fail import under either policy. Export rejects out-of-world columns, entities outside the horizontal bounds and non-finite entity positions before creating a directory.

**Entities and terrain.** An entity normally needs a unique terrain column at its position, even if the column is unloaded. A newly ejected item can also wait in the first block across an edge from an existing terrain column. Its destination must have no terrain record at all. Circuit writes the item to the destination slot in the entity region without creating terrain or forcing a load. The item stays in the world checkpoint until the destination first loads. It counts as an entity and its missing column does not increase the reported terrain count.

This exception requires an item with zero age, no elapsed entity ticks and no scheduled return. Its saved position, entity region slot and chunk coordinates must agree. Import requires explicit zero age, valid motion and a nonzero, unique source UUID for a waiting item. The existing identity mode determines whether that UUID is retained. Incomplete or skipped terrain cannot host a waiting item. Default import rejects unsupported items and explicit substitution reports omissions. Export refuses an invalid waiting item and removes the partial output.

Each nonempty entity slot without terrain counts once toward the same `max_chunks` limit as full terrain, including during substitution. When waiting items are present, export checks the combined count against the default import limit.

Earlier 1.21.8 imports stored scheduled ticks at Anvil `Time + delay` but left the unloaded columns' clocks at zero. Circuit restores those clocks to `Time` only for an unstarted import with version 3 server metadata, the original admission and ticket counters, no logged ticks and only untouched, unloaded overworld columns. Export applies this correction in memory. The first startup saves it with the metadata upgrade. Once the old server has started, the original import time may be lost and Circuit retains the stored clocks.

In v15 complete columns preserve the nonnegative Long tag `InhabitedTime` separately in each dimension. Missing values default to zero. The counter survives loading and saving. In v15 a column gains one tick if a non-spectator in that dimension is less than 128 blocks horizontally from its center and the column's load level is at most 31 on 1.21.4 or 32 on 1.21.8. This uses the loading ticket even when the simulation distance is smaller than the view distance. Multiple players still count once. The clock runs independently of random ticks and mob spawning, and saturates at the maximum signed Long. Conversion alone never advances it. The writer sets `LastUpdate` to the current save time. The delay of a scheduled tick uses the level clock at import, independently of both fields. A nonzero counter on an incomplete column or under older rules requires explicit substitution.

In 1.21.4 the entity field `FallDistance` is a float, empty block entity component maps are omitted, and random sequence settings include explicit flags. In 1.21.8 `fall_distance` is a double. The older release has a smaller set of supported item components. A successful round trip for one palette or item stack does not establish version conversion or full world fidelity.

Dropped items retain the signed `Health` and `Fire` counters through conversion. Both releases can save and reload a live drop with zero or negative health. With a persistent entity namespace, v15 also retains a hosted item’s nonnegative Int `PortalCooldown` and an optional pickup `Owner` (a nonzero UUID in a four-element Int array). Invalid or inactive owners are rejected. Explicit substitution omits the affected drop to avoid granting public access. A separate `Thrower` is unsupported and never supplies pickup rights. Nonzero `Invulnerable` is unsupported. Use a persistent entity namespace to keep UUIDs. This comparison covers the saved counters. Subsequent simulation can differ in how idle fire counters settle.

Under v15, both import policies reject duplicate keys anywhere in an entity region record, including nested names and equipment. A repeated key would otherwise overwrite the first value during NBT decoding, before a substitution could report the affected entity. This check applies to every species in the file. Earlier rule sets keep their existing behavior.

**Farm animals**

Under v15, both releases can exchange cows, chickens, sheep and unsaddled pigs in full Overworld columns with a persistent entity namespace. The converter accepts complete records with empty equipment. The older release uses explicit empty hand and armor lists and a false `Saddle` on pigs. The newer release stores one of the three supported variants for cows, chickens and pigs.

Farm animals and endermites preserve the signed short `Air` from each complete region record. A live counter outside the range −32,768 through 32,767 prevents Anvil export. Native checkpoints preserve the full counter.

`NoAI` and `NoGravity` are independent. Each is either absent or byte one. Both `PersistenceRequired` and `LeftHanded` are explicit booleans. A stationary animal with `NoAI` can retain motion without changing its position. The converter preserves yaw and pitch as two floats. The first AI turn resets the pitch. Downward travel uses the float `FallDistance` in 1.21.4 and the double `fall_distance` in 1.21.8.

A supported `CustomName` uses the release's text component format. Version 1.21.4 stores JSON in a string tag. Version 1.21.8 stores the typed component directly. Export can reorder object keys. It retains list order and checks the type and value of the restored component. `CustomNameVisible` may be absent or byte one even on an unnamed animal. A name on disk does not by itself imply persistence. The independent `PersistenceRequired` field is authoritative on import.

An imported mobile animal can be written back while it has no active pursuit, waypoint, feeding target or grazing clock. Anvil does not preserve Circuit's decision phase. The activity starts afresh on import. A `minecraft:follow_range` attribute with base 16 may supply a single `minecraft:random_spawn_bonus` modifier with operation `add_multiplied_base`. The converter preserves its signed double value.

The conversion retains the UUID, position, ground flag, motion, health including fractions, fire and death clocks, `Age`, `ForcedAge`, `InLove`, optional `LoveCause`, wool color and shearing, and the chicken's egg timer. A live animal's saved `HurtTime` counts down as a display clock. As on a fresh official load, it does not block an immediate hit. Native checkpoints independently preserve any actual protection window. Anvil does not store the Circuit random stream or the previous damage amount. Import initializes a new stream from each accepted entity's local ID and uses the remaining health deficit as an inactive prior loss.

In 1.21.8 a saved pair of `last_hurt_by_player` and `last_hurt_by_player_memory_time` keeps the attacker's UUID and up to 100 turns of experience credit, including while the player is absent. A remaining time of zero grants no credit. The record may also retain `last_hurt_by_mob` and its independent signed `ticks_since_last_hurt_by_mob`. The two UUIDs must agree when both are present. At a fresh load, a saved elapsed value of 9 becomes timestamp 9 against a local clock starting at zero. The first elapsed value is therefore −9. An untouched conversion retains the original timestamps until the first turn. The older release stores `HurtByTimestamp` without those references. An anonymous active credit cannot be exported.

The livestock converter retains speed, slowness, jump boost, regeneration, fire resistance, resistance, poison, invisibility, glowing, wither, slow falling, water breathing, weakness, strength and haste. The conversion covers saved levels, hidden levels, remaining ticks and display flags. A frozen poison record with no duration expires on the first turn without a damage pulse.

Movement speed, safe fall distance and the newer waypoint range are checked by resource ID. Present modifiers must match their visible levels exactly. An unchanged movement speed base may appear on its own. A level installed by a summon on a stationary animal with both `NoAI` and `NoGravity` can have no matching modifier. It continues counting down without changing that attribute. A stronger visible level or a visible duration extension can bind the modifier. Adding a hidden fallback alone leaves the visible binding unchanged.

A custom modifier or equipment item, an unknown field, a mismatched attacker record or behavior outside this profile prevents a partial conversion. Under substitution, an unsupported animal counts once and the entire entry is omitted. Identity and column integrity checks still apply. Export rejects unrepresentable actors before writing the destination, including active native damage protection on a living animal. Player-thrown projectiles and suspended pearls have separate native records and remain outside this conversion.

**Endermites**

The same v15 Overworld and identity requirements apply. The converter reads the release's equipment defaults and fall distance type. It retains the UUID, motion, ground flag, yaw and pitch, health, fire, death clock, signed `Lifetime`, `NoAI`, `NoGravity`, `LeftHanded`, follow range bonus and supported attacker fields. The display and `PersistenceRequired` are independent. Export sets `PersistenceRequired` if either the imported flag or a name tag requested persistence.

An imported live `HurtTime` changes only the display clock. Import initializes the private stream from the new local ID and the head angle from the saved yaw. Active effects use the same checked levels as farm animals. Strength and weakness require matching `attack_damage` modifiers with base 2. Detached modifiers and expired poison records are outside this profile.

Anvil export rejects a separate head angle, a live damage protection window and transient activity such as a pursuit, an attack delay or an idle counter. Use a native checkpoint to preserve these fields and the current random stream.

**Supported scope**

| Kind | Supported content |
| --- | --- |
| Blocks | Block states in the selected version’s palette. The blocks with rules of their own are air, stone, glass, obsidian, redstone block, slime block, honey block, lever, buttons, pressure plates, target blocks, daylight detectors, note blocks, rails, coral fans, dispensers, droppers, crafters, furnaces, smokers, blast furnaces, brewing stands, doors, trapdoors, fence gates, redstone torches, redstone dust, repeater, comparator, redstone lamp, observer, pistons and their heads, moving pistons, hopper, chest, water and wheat; every other block keeps its state, and those without rules of their own are inert in the rules. Redstone torches' recent turn-offs are not written to region files: the official servers keep them in memory only |
| Block entities | Chests, hoppers, dispensers, droppers, crafters, furnaces, smokers, blast furnaces and brewing stands with their items, custom name and components, the hopper transfer cooldown, furnaces' times (`cooking_time_spent`, `cooking_total_time`, `lit_time_remaining`, `lit_total_time`; the recipes a furnace used, `RecipesUsed`, are not kept and written empty), crafters' `disabled_slots` and `crafting_ticks_remaining` (`triggered` is written from the block state), brewing stands' `BrewTime` and `Fuel` (the ingredient a brew uses is not saved: a loaded brew carries on with the one in its slot), beacons' `Levels` (0 to 4), `primary_effect` and `secondary_effect` (a power a beacon does not give is dropped; the beam is found again at the next cycle), comparator output signals, daylight detectors and moving pistons. Block entities of blocks without rules of their own (signs, banners and the rest) are kept as saved and written back unchanged |
| Item components | Supported stack components, nested item lists and removals as described under **Saved item stacks** below |
| Entities | Every entity with how far it has fallen (`fall_distance`); item entities, with their age, pickup delay, health, fire (`Fire`), yaw and pitch (`Rotation`); experience orbs, with their value, the orbs merged into them (`Count`), age and health (the official 1.21.4 server saves their health as 0, and so does an export to 1.21.4); falling blocks, with their block state and time; empty minecarts and boats (a boat's kind by its id; a minecart's yaw as its `Rotation`, whether it is flipped not saved, as the official servers do; their state before the tick is not saved); plain arrows and snowballs (`inGround`, `life`, `Fire`). Owned arrows, weapons, custom arrow stacks and nondefault pickup, critical, piercing or damage values trigger rejection or an explicit counted omission on import. Export rejects player arrows. Ordinary arrows do not preserve shake or direction angles; primed TNT, with its fuse (`fuse`, `block_state` TNT and `explosion_power` 4 when exported; other display states and powers are unsupported on import) |
| Farm animals | Stationary and imported mobile cows, chickens, sheep and unsaddled pigs in the v15 Overworld profile above |
| Endermites | Complete Overworld records under v15 with the fields and restrictions described above |
| Scheduled ticks | Block and fluid ticks of blocks with rules of their own, lava's fluid ticks among them, and the block ticks of falling blocks, sugar cane, cacti, vines, dripleaves, farmland, fire, frosted ice and leaves, with their delay and priority |
| Level data | Time, day time, difficulty (`Difficulty`, normal when absent; the server sets its configured difficulty at every start, as the official dedicated server does), weather (flags and timers; the levels follow the flags, as when the official servers load a world), game rules (rules the version lacks, or has only with experiments, are ignored with a note; invalid values are refused), seed, spawn point and level name. An exported world holds every rule of the version; the official 1.21.8 server read the day time and rules of one |
| Random ticks | The official servers do not save the state used to select random-tick positions. Imports with terrain start it at zero |
| Random sequences | `data/random_sequences.dat`: the loot tables' random sequences (id and 128-bit state) and the settings new ones start with (salt and two flags, always written in 1.21.4 and omitted when true in 1.21.8). The official 1.21.8 server continued the sequences of an exported world and started new ones with its settings |
| Forced chunks | Permanent level 31 overworld tickets in `data/chunks.dat` |
| Command storage | Under v15 the global file `data/command_storage_<namespace>.dat` holds a `data.contents` compound keyed by resource path. The importer checks the selected release's `DataVersion` and retains each path's typed compound, including its field order. An empty namespace contributes no entries. The exporter writes only nonempty namespaces and uses gzip. Unknown fields, repeated keys and unsupported values fail import even with block substitution. |
| Maps | `data/map_<id>.dat` (center, scale, dimension, lock, tracking flags and colors; fields at their defaults absent, as the official servers save them) and `data/idcounts.dat` (the last map id given); the players who held a map, with their steps, are not saved, as on the official servers |

**Saved item stacks.** Both releases preserve `damage`, `custom_data`, `max_stack_size`, `max_damage`, `item_model`, `rarity`, `repair_cost`, `enchantment_glint_override`, `map_color`, `map_id`, `map_decorations`, `ominous_bottle_amplifier`, `intangible_projectile`, `glider`, `tooltip_style`, `note_block_sound`, `recipes`, `lock`, `container_loot`, `debug_stick_state`, `entity_data`, `bucket_entity_data` and `block_entity_data`. A key such as `!minecraft:container` records removal of a default.

The `damage` field holds a nonnegative Int. Circuit keeps the effective counter in 16 bits and retains the raw value separately when clamping would lose information. This preserves excess damage, damage without a wear limit and an explicit zero on an item with no inherited damage. Removing the default requires an empty `!minecraft:damage` compound. A counter above 65,535 prevents conversion. The same checks apply to nested stacks. A repaired stack with `damage` and `max_damage` can be read and saved without adding a missing stack limit.

The `entity_data` and `block_entity_data` compounds require a string `id`. A `bucket_entity_data` compound may omit it. Conversion preserves the exact id string, numeric types, list order and unknown fields. Removing any of these components requires an empty compound. Circuit sorts component ids and compound keys for stable comparison. The order of equally ranked keys in `/data` output can therefore differ from the original insertion order.

A saved `block_state` is a compound of strings. Duplicate network property names cannot be converted without losing a value. The `bees` component preserves list order and the signed Int fields `ticks_in_hive` and `min_ticks_in_hive`. The optional `entity_data` compound inside each occupant is omitted when empty. Unknown fields on the occupant record or a missing timer prevent conversion. Unknown fields inside its entity tag are retained. Both components require empty removal markers, including in nested items.

The formats for `custom_name`, `item_name`, `lore`, `unbreakable` and `dyed_color` depend on the release. The 1.21.4 converter accepts a restricted set of JSON text forms and the flags `hide_additional_tooltip` and `hide_tooltip`. The 1.21.8 converter also accepts `provides_banner_patterns`. Both handle named armor trims, ordered banner patterns and base colors. A 1.21.4 trim includes a tooltip visibility flag. Converting `enchantments` or `stored_enchantments` requires matching synchronized registry entries.

A 1.21.4 lore list holds JSON strings. In 1.21.8 a list can mix literal strings and text compounds. In that case each string occupies a compound with a single empty key on disk. The item reader preserves this encoding in chests and nested items. The `/data` command shows the underlying text. Removal markers for these text fields, stack limits, durability limits, model, tooltip style, rarity, repair cost, glint override and glider data must be empty compounds. Import rejects other values for these markers.

A `potion_contents` compound can contain a known preset, custom color, name suffix or ordered custom effects. Effects require known IDs, positive durations, unsigned Byte amplifiers and supported display flags. Hidden effect chains and unknown fields prevent lossless conversion. A 1.21.8 `potion_duration_scale` must be a finite, nonnegative Float. Ordered `suspicious_stew_effects` entries can repeat. Durations are signed Int values in ticks and default to 160 when absent.

An `instrument` holds a registry name or a compound containing `sound_event`, `use_duration`, `range` and `description`. A sound can be a registered name or a compound with `sound_id` and an optional fixed range. The fixed range keeps its sign. Instrument duration and range require finite positive Floats. Both releases save plain descriptions as strings and support a compound containing a single `translate` string. The 1.21.8 wire variant that defers instrument lookup has no distinct save form. Conversion refuses it to preserve that distinction.

A `use_cooldown` compound contains a finite positive Float `seconds` and an optional resource name `cooldown_group`. Removal entries `!minecraft:instrument` and `!minecraft:use_cooldown` require empty compounds. The same rules apply to child stacks in containers, bundles, charged projectiles and remainders.

Both `can_break` and `can_place_on` preserve ordered alternatives, direct block sets, block tag names, exact states, string property bounds and compound `nbt` predicates saved as SNBT strings. A saved tag name survives conversion even if the world currently lacks that pack. The 1.21.4 wrapper stores `predicates` and an optional `show_in_tooltip` flag. Version 1.21.8 saves one alternative directly or several as a list. Its exact `components` and partial `predicates` maps support `damage` and `custom_data`. Other component matchers prevent conversion. These save forms cover more conditions than the adventure permission checks can evaluate. Each predicate component permits up to 1,024 alternatives and 32,767 encoded bytes. Embedded SNBT is limited to 16 levels and 1,024 values, including array elements. Each removal requires an empty compound.

A `container` list records occupied slots with Int indices from 0 through 255. Duplicate saved slots are invalid. A `bundle_contents` or `charged_projectiles` list preserves stack order. A `use_remainder` holds one stack. Child counts range from 1 through 99. Indexed slots also enforce the item's stack limit. A single top-level patch permits 16 levels of nested stacks, at most 256 slots per list, 4,096 slots in total including gaps, and at most 1 MiB of component values. Every child needs a supported save form. The importer leaves the source files untouched. Export checks that the saved children can reproduce their component bytes before publishing the result.

**Named random sequences.** A world can have saved streams even when import finds no complete terrain columns. Circuit keeps those streams in an idle overworld, without creating terrain. Its independent level and random-tick generators start from the world seed as they would on first activation without the streams. Settings alone do not create a level.

Import accepts one gzip or zlib stream containing one NBT compound. Integer tags may use any width if the salt fits a signed 32-bit integer and each flag is 0 or 1. An absent salt defaults to zero, missing flags default to true and an absent sequence map is empty. Each source must contain exactly two LongArray words, at least one nonzero. A malformed field or repeated compound key in this file fails import even with substitution enabled.

Unqualified sequence names use the `minecraft` namespace. Two spellings of the same ID can share one state. If their states differ, import reports each conflicting ID and requires `--substitute-unsupported` to keep the last value in file order. A file from another DataVersion also requires explicit substitution, which skips the file.

Dropped items keep the exact bits of both `Rotation` floats, yaw first and pitch second, including negative zero. This also applies to items waiting for their first terrain load. A missing tag defaults both angles to positive zero. Import rejects a present tag unless it is a list of exactly two finite floats. Export rejects nonfinite angles before creating any files.

Every block property round-trips unchanged, including dust shapes, lever mounting, repeater locks, cave air and properties the rules only store, such as a chest's `waterlogged`.

**Unsupported content and policies.** Anything else is unsupported content, for example:
- blocks unknown to the selected release or with invalid properties; scheduled ticks of blocks without rules of their own (but falling blocks, sugar cane, cacti, vines, dripleaves, farmland, fire, frosted ice and leaves); other entities; and items with components that have no save form in Circuit yet, including book contents, nested containers and inline trim or banner pattern definitions;
- containers with a loot table or a lock;
- block entities with custom names, loot tables or locks;
- the Nether and the End;
- chunks that still have an older DataVersion because the game has not re-saved them.

By default, an import that meets unsupported content imports nothing and lists every kind with its count. With `--substitute-unsupported`, the import goes ahead:
- **Blocks** with invalid properties are replaced by a stand-in of the same coarse shape: air for blocks without collision, obsidian for unbreakable blocks, stone for full light-blocking solids and glass for other solids. Unknown blocks become air.
- **Dropped item gravity** accepts a missing `NoGravity` or a byte of zero or one. One requires v15 and persistent identities. Invalid or unsupported flags count as one substitution per drop and restore normal gravity. Export writes this tag only for true. Command-origin drops, pending portal entries or returns, and active cooldowns still prevent export. Import never infers pending travel from a saved item or its position.
- **Invalid item rotation** counts as one substitution per affected drop. Both angles become positive zero and an otherwise valid item is kept.
- **Other unsupported content** such as block entities, items and entities is dropped.

Export lists item components that have no save form and refuses to write the world if any are present.

For legacy registry ticks Circuit can only consult the block currently at the saved position. A leaf tick requires a matching species on import. Earlier rules can omit a scheduled tick when the original block has gone, such as a fire tick after the fire has gone out.

The server selects exact registry block and fluid targets on v15 import. The exporter reconstructs the enqueue order separately for each list from the saved suborders. Execution still uses due time and priority before the serial number. Library callers can request this behavior with `ImportOptions::read_tick_targets` under v15 with a persistent namespace. This keeps supported pending ticks across block replacement or removal, including multiple species at one position. A duplicate target is reported as unsupported. Export under v15 requires a name for each registry block tick and refuses to guess a historical target from the current block.

The report lists every replacement. Substitution changes behavior: for example, an enchanted tool or a container with a loot table is dropped. A substituted world is therefore not evidence about the original machine.

**Not kept.** Import keeps none of the following:
- light, heightmaps and spatial variations in biome.
- structures, pending post-processing and legacy blending or retrogen data. Import checks these fields even on incomplete neighbours. It refuses unsupported terrain history by default. Explicit substitution reports each affected field per column. A custom density generator requires an intact boundary even with substitution enabled.
- player data, raids, scoreboards, the world border, command storage under rules older than v15, and maps' banners and frames;
- the order of creation of block entities and entities in the source world. Circuit orders them by chunk position.

Circuit preserves positions and motion as doubles and limits motion to 64 blocks per tick on each axis. Item ages include -32768 (never). An entity's tick count starts again at 0 because the format does not save it. The game computes lighting on load.

Export writes these records.

- `level.dat`, with a superflat generator matching the saved layer stack or single stone floor
- `data/random_sequences.dat` and, for a nonempty selection, `data/chunks.dat`
- region files, written with zlib compression, and entity region files
- a single biome in every section, `minecraft:plains` by default
- four derived heightmaps per terrain column, including empty and unloaded columns

Each height is one above the highest matching block, measured from the minimum world Y. Empty cells have height zero. `WORLD_SURFACE` includes every non-air block. `OCEAN_FLOOR` includes solid blocks. `MOTION_BLOCKING` includes fluids as well, while `MOTION_BLOCKING_NO_LEAVES` excludes leaves even when waterlogged.

Export rejects duplicate block positions, blocks outside the vertical range and blocks without a terrain column. Import uses the block data and ignores any supplied heightmaps.

Unsupported compression schemes (LZ4 and custom) are refused with an error.

**Sources.** The formats come from minecraft.wiki revisions of August 2025 that describe 1.21.8:

| Page | Revision |
| --- | --- |
| Region file format | 3126113 |
| Chunk format | 3100914 |
| Entity format | 3118862 |
| Block entity format | 3131994 |
| Java Edition level format | 3110638 |
| Data component format | 3135677 |

Block data sections come from the Chest (3135926), Hopper (3131269), Redstone Comparator (3132038) and Piston/Technical components (3102833) pages. The coarse block shapes used for substitution come from the minecraft-data block table, like the protocol content tables; see [protocol data](PROTOCOL_DATA.md).

## Testing

| Check | What it covers |
| --- | --- |
| `storage_tests` | Includes crash-injection checks: <ul><li>checkpoint round trips of every scenario state, rejection of every flipped byte and truncation, and fuzzed bodies with valid digests;</li><li>the world directory: recovery, previous-checkpoint fallback, torn and damaged log tails;</li><li>a crash at every file operation of three logging policies, with and without torn unsynced data, each recovered and continued;</li><li>a failure at every operation, including short writes.</li></ul> |
| `anvil_tests` | <ul><li>export and import of the scenario states, with scheduled ticks, item entities and moving pistons, and a falling block in the air; primed TNT exported mid-fuse, imported, exploding on time;</li><li>both versions of forced chunk saved data, including empty selections, unsupported tickets and border checks;</li><li>both policies on hand-made worlds;</li><li>malformed and damaged region files;</li><li>the world tools.</li></ul> |
| First generation (`pre-refactor`) | `server_tests`: a world saved and restored with a player's position, the server binary killed with `SIGKILL` while a player acts and recovered with every synced change, a world of other rules refused; `simulation_tests`: engines restored from a dump continued exactly. Both return with the new runtime and server. |

The official 1.21.8 server also serves as a black-box check of the Anvil code. It runs outside this repository:
- **Export:** it loads exported worlds with ticking frozen and re-saves them, and the saved blocks, block entities, scheduled ticks and item entities are compared with the export.
- **Import:** worlds it builds are imported and compared.
