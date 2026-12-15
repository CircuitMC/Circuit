# Circuit Roadmap

Circuit targets Minecraft Java Edition 1.21.4 and 1.21.8, one version per server process. The first goal is full vanilla server behavior on **one simulation thread**. Independent islands follow that milestone. Threads within an island come last.

## Phase 0 — Foundation

- [x] Tag the first generation as `pre-refactor`. Retain its rules, oracle, evidence, protocol, content data and storage while replacing the runtime and server.
- [x] Define the engine interface, inline block access, network boundary and common entity header. Pin PACE through xmake.
- [x] Restore scenario and seed comparisons through the engine interface with the oracle as the first implementation.
- [x] Run the test programs with both official jars and update the compatibility ledger to reflect the retained code.
- [x] Record [initial black-box measurements](docs/BASELINES.md) for the official server, Paper and Folia.

## Phase 1 — Single-threaded runtime and server components

Only the simulation thread advances the world. PACE handles network I/O on separate threads. The sequential oracle checks the runtime against the same ordered inputs.

- [x] Verify that the complete test suite runs and exercises the selected engine. Compare strict mode with the oracle every tick, including recovery, random state and ordered events.
- [x] Store world data in a hashed column index with paletted sections and compact storage for entities and scheduled ticks. Compare the baseline with active columns and ordered tick queues, then with incremental chunk and light updates.
- [x] Verify storage recovery and existing Anvil interchange on the strict runtime.
- [x] Implement PACE login, compression, encryption and session verification components. Test batched writes, shared frames, multiple reactors, connection limits and failure handling. The runnable server uses offline login.
- [x] Give eight entity kinds versioned data and share health, effects, attributes and equipment rules between players and mobs.
- [x] Run [persistent players](docs/SERVER.md#persistent-player-trial) in the simulation tick with movement checks, hunger, damage, effects and saved state. New worlds can opt in with v14.
- [x] Track viewers by chunk and publish light, entities, state changes and ordered events to each player.
- [x] Run an [offline strict server](docs/SERVER.md) for either version. Verify local protocol clients, restart and replay, fixture commands, data reports and the supported 1.21.8 Anvil conversions.

## Phase 2 — Playable server on both versions

- [x] Verify login, first chunk delivery, a redstone interaction and reconnect after a save and restart with real game clients.
- [x] Restore the first generation’s tested inventory, crafting, survival and combat scenarios on both versions. Compare client behavior and recorded packet streams.
- [x] Save dirty columns consistently and test recovery at every interrupted write.
- [x] Trial whole-server benchmarks with reproducible inputs and checks for equivalent work.

## Phase 3 — Full vanilla behavior and single-thread performance

- [ ] Complete the [vanilla server inventory](docs/VANILLA_COMPLETION.md) for each version, with separate evidence for the default and bundled experimental profiles.
- [ ] Cover all blocks, items, production, player actions, entities, technical machines and version-specific behavior.
- [ ] Complete world generation, dimensions, structures and portals using parameter data with documented provenance.
- [ ] Cover mob AI, spawning, farms, trading, raids, bosses and survival progression.
- [ ] Complete commands, data packs, client-visible behavior, server administration and world interchange on both versions.
- [ ] Verify each behavior against the corresponding official server. Test fresh and imported worlds, multiplayer sessions and recovery. Resolve all known deviations and gaps in evidence.
- [ ] Beat Paper on both versions with one simulation thread and the full feature set enabled. Compare equivalent work and report tick-time percentiles, memory and I/O costs.

Island development starts only when the same revision passes both the gameplay and performance checks. Strict mode stays available as the reference for later work.

## Phase 4 — Independent islands

- [ ] Identify independent groups of chunks, accounting for shared state and distant interactions. Run one simulation thread at a time per island, each island on its own clock.
- [ ] Merge and split islands as dependencies change. Schedule islands across cores without a global tick barrier.
- [ ] Verify cross-island transfers, consistent saves and recovery. Document visible differences from strict mode.
- [ ] Beat Folia on equivalent multi-island workloads before introducing parallelism within an island.

## Phase 5 — Threads inside an island

- [ ] Estimate chunk costs and divide an overloaded island into connected groups.
- [ ] Preserve causal order across boundaries, support replay and allow idle workers to help.
- [ ] Match strict mode with one worker and demonstrate increasing speedups on large islands as worker count grows.

## Phase 6 — Extensions and release

- [ ] Design an extension API for islands and restore plugin-specific tools.
- [ ] Qualify each execution mode for release, upgrades and operation on both versions.

## First generation (`pre-refactor`)

The first generation included a region-parallel engine, a playable creative and survival server for both versions, persistence with crash recovery and Anvil interchange, native and Java extensions and technical tools. See the [current status](README.md) for capabilities available in the new server.
