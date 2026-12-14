# Circuit

Circuit is an experimental Minecraft Java Edition server written in C++23 and built with xmake. Its first goal is to match vanilla server behavior on 1.21.4 and 1.21.8 and outperform Paper with one simulation thread. The next goals are independent islands, as in Folia, followed by parallel work within a single island.

## Status: core restructuring

The project is being restructured around a new runtime. The first generation (tagged `pre-refactor`) reached a playable creative and survival server for 1.21.8 and 1.21.4, but its region-parallel engine did not scale with threads and its host-side player code could not grow into mobs, islands or large player counts. That runtime, the network server, the player code and the extension system have been removed; the parts below were kept because tests pin their behavior.

What the tree contains now:

- **Contracts** (`src/contracts`): identities, logical time, version bundles, normalized commands, traces and replay records.
- **Reference rules** (`src/gameplay`): redstone, pistons and moving blocks, containers, hoppers, dispensers and droppers, crafters, furnaces, brewing, fluids, fire, plants and random ticks, light, falling blocks, TNT and explosions, items, experience orbs, arrows, minecarts and boats, chunk tickets, player inventories and menus. The rules are plain functions over `RuleContext` and know nothing about threads or storage.
- **The oracle** (`tests/oracle`): a sequential executor that applies the rules in the vanilla order. It is the specification of the single-threaded runtime.
- **Strict runtime** (`src/runtime`) advances the world on one thread using paletted sections and a column index. The tests compare its trace, state and output streams with the oracle every tick.
- **Evidence** (`src/evidence`, `tests/fixtures`) includes the circuit-trace format and runner. The oracle matches 231 official traces on 1.21.8 and 226 on 1.21.4. On each version, 32 of these require official data packs and four additional traces have known differences.
- **Protocol** (`src/protocol`): codec, NBT, framing with limits, item components and packet tables for protocols 772 (1.21.8) and 769 (1.21.4).
- **Content data** (`src/data`, `src/server`): data packs from the official jar, loot tables, recipes, the recipe book, synchronized registries, packet layouts and the block palette.
- **Storage** (`src/storage`, `src/server/anvil.cpp`): crash-safe world directories with checkpoints and a write-ahead log, and 1.21.8 Anvil import and export.
- **Tooling**: the compatibility ledger, data generators, worktree slots and fail-closed gates.

There is no runnable server in this state. See [the roadmap](TODO.md) for the order in which the runtime, networking and player view return.

## Direction

1. **One simulation thread.** Restore the playable server with PACE networking, players in the rule tick and a per-player view. Complete and verify [all vanilla server gameplay](docs/VANILLA_COMPLETION.md) on both versions. Preserve vanilla order and improve performance through compact data layouts and incremental updates. The same full-feature build must beat Paper on equivalent workloads before work on islands begins.
2. **Independent islands.** Run independent groups of chunks on their own clocks without a global tick barrier. Each island advances on one thread at a time. Verify transfers and recovery, then measure performance against Folia.
3. **Threads inside an island.** Once independent islands pass their checks, divide work within an overloaded island. Verify causal order, replay and speedup as workers are added.

Strict mode remains the single-threaded reference. Each parallel mode must document any visible differences.

## Build

Requires Linux, xmake 3.0+ and a C++23 compiler with `std::expected` (GCC 13 verified), zlib and OpenSSL. xmake fetches PACE, the network library, at the release `xmake.lua` pins.

```bash
xmake f -m debug -y
xmake build -y --all
xmake run rules_tests
tools/check.sh --lane
```

[The development guide](docs/DEVELOPMENT.md) lists the test programs, the gates and the official jars some cases need.

## License

Source is licensed under [AGPL-3.0-only](LICENSE). AGPL-compliant commercial use is permitted. A separate commercial license is available from the rights holders; see [the licensing policy](LICENSING.md).

Circuit is an independent project and is not affiliated with Mojang or Microsoft.
