# Vanilla compatibility and completion

Circuit targets the dedicated servers of Java Edition 1.21.4 (protocol 769) and 1.21.8 (protocol 772). **Both releases have partial support.** A world runs on one simulation thread. Choose the version and profile when creating the world.

Start with the [compatibility ledger](VANILLA_LEDGER.md) for the counts on this revision. It separates features with code, comparisons reproducible from the repository, earlier comparisons that require outside evidence, known differences and missing work. The [server guide](SERVER.md) explains how to use the supported features. The [data guide](../compatibility/README.md) explains how to reproduce the report.

## What works and where the evidence ends

| Area | What Circuit does | What still needs checking |
| --- | --- | --- |
| Terrain | Generates terrain from noise, biome sources, carvers, aquifers and surface rules. Places features and structures. | Tests compare selected frozen columns, tree layers, dripstone, ores and template placements. The [wider terrain comparison](SERVER.md#custom-terrain-profiles) reports differences in basalt deltas, foliage, ores, caves and structure interiors. Its region files are held outside the repository. |
| Entities | Runs individual creature and vehicle rules, handles passengers and equipment, and sends entity updates to clients. | A registry name can share a simulation kind with other variants. A successful spawn checks one appearance. Movement, targeting, saved state and viewer updates need their own checks. |
| Villages and bosses | Villagers claim sites, follow schedules, trade and respond to danger. Raids, the End fight, the Wither, trial spawners and vaults have rules. | The [gift test](../tests/view/probe_village_cases.cpp) observes a throw to a nearby hero within 6,600 ticks. Some 1.21.4 [distance and reload trials](../tests/view/probe_gaps.txt) still differ. Local fight and recovery tests cover only part of a full encounter. |
| Building and survival | Supports block updates, redstone machines, placement, tools, attacks, food, effects, crafting and menus. | Placing a block in a recorded context covers one action. Digging, drops, inventory changes and recovery are independent. Several player comparisons require an external client. |
| Commands and packs | Builds command trees by permission level, offers completions and executes commands, functions, scoreboards and advancement actions. | All recorded declarations and [suggestion requests](../tests/view/suggestion_cases.cpp) are compared. The 1.21.8 tree includes `test` even though Circuit cannot execute it. [Command replies and stored results](../tests/view/command_exchange.hpp) have separate differences. |
| Clients and login | Online mode verifies sessions over HTTPS. The server also supports explicit offline login, encryption, compression, signed chat and configuration of the selected packs. | The [login tests](../tests/net/login_cases.cpp) use controlled replies. A live account, the displayed result in an unmodified client and each failure path need separate evidence. |
| World storage | Saves native worlds, replays operations and reads and writes supported Anvil data for both releases. | A round trip through Circuit can preserve a field that the official server would interpret differently. Verify both directions, including player, entity, village and scheduled data. See [persistence](PERSISTENCE.md). |

### Reading a result

A passing test can protect a **known difference**. For example, a recorded command marked with a minus sign must still produce a different answer. If Circuit starts matching, the test signals that the exception needs review. The feature keeps its difference label even when many other examples pass. A difference in a command can affect both a command name and a mechanic, so feature totals and counts of differing answers have different units.

The ordinary navigation run samples the stable trials in each topic. The full run compares every stable answer and includes long village checks on both versions. Official runs sometimes disagree with one another. The navigation file marks those answers with `?` and the report counts them separately.

The default profile and the built-in `minecart_improvements`, `redstone_experiments` and `trade_rebalance` profiles have separate results. Configuration checks compare pack selection, registries and tags. Metadata checks follow saved flags through restart and conversion. The optional cart and redstone traces cover specific machines. Selection of the trade pack alone says nothing about the prices a villager will offer.

## What counts as complete

The target is the server behavior visible to players, operators, data packs and saved worlds. It includes survival, creative, adventure, spectator and hardcore play, each difficulty, technical machines, multiplayer and administration. Client rendering, the launcher, hosted services, Bedrock networking and third-party plugin APIs are outside this scope.

Each milestone describes a question that the evidence must answer for **each release**. Work can reach a later milestone while an earlier question remains open. The [work packages](../compatibility/PACKAGES.md) list the mechanics with work remaining.

| Milestone | Acceptance question |
| --- | --- |
| C0 · Evidence | Can another person reproduce the observation for the stated version, profile and initial state? |
| C1 · Data | Do registries, tags, packs, components and block states preserve their meaning, including rejected values? |
| C2 · World state | Do light, clocks, weather, tickets, loading and unloading agree at the same ticks, including across dimensions? |
| C3 · Entities and TNT | Do creation, movement, collisions, ignition, fuses, explosions, removal and restart agree? |
| C4 · Technical builds | Do real redstone, piston, rail, hopper and TNT machines produce the same intermediate changes across chunk edges and restarts? |
| C5 · Blocks and items | Do use, placement, updates, drops, crafting, processing and menus preserve the expected state and stacks? |
| C6 · Players | Do movement, corrections, combat, equipment, food, effects and progression agree in each mode? |
| C7 · Worlds | Do the same seed, preset and packs produce the expected terrain, structures, portals and arrivals? |
| C8 · Creatures | Do species, navigation, spawning, farms, villages, raids and boss encounters agree over time? |
| C9 · Commands | Do syntax, permissions, completions, results, functions, scoreboards, advancements and reloads agree? |
| C10 · Clients | Can an unmodified client log in and use the features with the expected state, sounds, messages and displays? |
| C11 · Interchange | Can both servers reopen the same supported world without silent loss, including after interruption or migration? |
| C12 · Release | Have the required profiles, end-to-end campaigns, long runs and failure tests passed on the measured revision? |

Record the starting world, seed, game rules, pack order, player inputs and tick timing. Compare official outputs with the same version of Circuit. Independently compare the runtime with the [oracle](../tests/oracle/) byte for byte, including random state, events and recovery. A rule change belongs in both engines. Agreement between them alone cannot establish official behavior.

Before claiming complete support, resolve every required unknown and difference, including lower-confidence observations. Check delayed inputs, invalid values, boundary cases, sanitizers and save recovery. Exercise machines, crowded farms, survival progression, exploration and imported worlds across restarts. Publish tick-time percentiles, memory, storage and network costs for the same single-threaded revision. The two planning rows for parallel performance in V36 have no bearing on gameplay evidence.

## Needs a recording

These scenes would settle specific open questions. Use both releases unless a row names one. Keep the original inputs and compare repeated runs before treating an answer as stable.

| Scene | What to capture |
| --- | --- |
| Random block drops | Use `/setblock` and break one block in survival per fresh world as in [block-drops.tsv](../tests/fixtures/loot/block-drops.tsv). By hand, glowstone gave four dust on both versions and gravel gave flint on 1.21.4 and gravel on 1.21.8. Diamond ore with a Fortune II iron pickaxe gave two and three diamonds respectively. These stacks are reachable, but the starting random states are unknown. Save the seed, tool components, level and named sequence states before and after the break and all drops in order. Shearing persistent oak leaves already gives the recorded leaf block without a draw in Circuit. |
| Hidden command scores | Replay `tests/fixtures/commands/clone2-<release>.txt` through exchange 100, including the command blocks, function and `sendCommandFeedback false`. Set `r zR` and `s zS` to −99, then run `execute store result score r zR store success score s zS run random roll 1..2 t:q`. Capture both scores independently of chat before the second roll. The broadcast shows 1 but the recording says `= -` (both targets untouched). Circuit gives `1 1`, as do the official `talk_quiet` runs with feedback off after `random reset * 0`. Repeat that control in a fresh world. |
| Forced chunk rings | Repeat [chunk_level_rings](../tests/fixtures/open-skeletons/chunk_level_rings.ctrace) with no initial load, `forceload add 320 0` at tick 1 and removal at 100. Observe x = 17…23, z = −3…3 for 120 ticks. Two border columns appear at tick 1 on 1.21.4 and four at tick 4 on 1.21.8. The rings fill at ticks 4 and 5 respectively. Circuit publishes the rings at tick 1. Record when each column finishes loading and when it becomes available to simulation, alongside each tick's final statuses. |
| Spawn chunk radius | Repeat [spawn_chunk_radius](../tests/fixtures/open-skeletons/spawn_chunk_radius.ctrace) with initial radius 2 and changes to 0, 3, 1, 2 at ticks 1, 40, 80, 120. Observe x and z from −12 to 12 for 160 ticks. Both recordings publish 81 columns at tick 42. Circuit publishes them at 40. Capture the same readiness and status data as for forced rings. [Chunk map order](TRACE_FORMAT.md) varies and is already ignored. Load delays vary across fresh runs, so neither trace establishes a fixed delay. |
| Unstable paths | Repeat every `?` trial in [navigation.txt](../tests/fixtures/behavior/navigation.txt) with its specified body, target, commands and tick limit. For example, run `husk_breaker@hard` for 1,200 ticks on `doors/oak_closed` in 1.21.4 and `doors/copper_closed` in 1.21.8. Record door changes and whether the husk passes 8.3 blocks. |
| Terrain across a seam | Recorded twice in each order on 1.21.8 with seed 20261223, ticks frozen, at the nine Overworld columns x = 45–47, z = 56–58. The order decides the ores, stone patches, leaves and block entities near the edges: 1,798 blocks differ between forward and reverse. Two forward runs still differ in 17 blocks and two reverse runs in none. Biomes never differ, and (743, −24, 925) is gravel above tuff in all four. So a comparison there must allow for the order of the columns. 1.21.4 is still to be recorded. |
| Summon and remove | On a flat floor with mob spawning off, use the [single-summon test](../tests/view/command_matrix_cases.cpp) for every applicable kind without a recorded admission result. Run one summon at (5.5, 0, 5.5) per fresh world. Record the success count, entity type, first appearance and metadata for 12 ticks, then kill the named type and capture removal for 22 ticks. Keep refusals and server-only entities separate. |
| Trade rebalance | Enable only `trade_rebalance` over vanilla. Level a swamp librarian to master and snow and taiga armorers to expert, as in the [trade test](../tests/sim/village_cases.cpp). Record offer stacks, second inputs, enchantments, prices and experience before and after trading, restocking and reopening the world. |
| Online login | With online mode enabled, use an unmodified client and a valid account to join a fresh world, send one signed chat message to a second player, disconnect and rejoin. Record the client-visible login, configuration and chat outcomes and the order of events. Omit credentials and session secrets. |
