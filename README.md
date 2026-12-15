# Circuit

Circuit is an experimental Minecraft Java Edition server written in C++23 and built with xmake. Its first goal is to match vanilla server behavior on 1.21.4 and 1.21.8 and outperform Paper with one simulation thread. The next goals are independent islands, as in Folia, followed by parallel work within a single island.

## Experimental offline server

Circuit runs one version per process. The strict runtime advances the world on a single thread. PACE handles network connections. The server publishes visible chunks, light changes, entities and ordered events to each player. It has a flat overworld, basic inventory and block interactions, world checkpoints and input replay. Java Edition 1.21.8 also has partial Anvil import and export.

Local protocol tests cover two players joining, placing a block and reading it back after a restart on both versions. New test worlds can opt into [persistent player rules](docs/SERVER.md#persistent-player-trial) for saved positions, movement checks and health. Respawn, full survival play and complete container interactions remain under development. The executable accepts **offline identities only**. Keep it on a trusted local machine.

The [server guide](docs/SERVER.md) explains the supported commands, settings and save formats. See the [roadmap](TODO.md) for the remaining work.

## How behavior is checked

The [reference rules](docs/SIMULATION.md) cover mechanisms including redstone, pistons, fluids, inventories, machines and non-player entities. The strict engine and a separate sequential oracle execute the same rules. Tests compare their state, traces and ordered changes tick by tick. Recorded traces from both Java Edition versions provide an independent check on the rules. The [compatibility guide](docs/COMPATIBILITY.md) distinguishes protocol, content and gameplay coverage.

## Direction

1. **One simulation thread.** Complete the transition of player behavior into the rule tick. Complete and verify [all vanilla server gameplay](docs/VANILLA_COMPLETION.md) on both versions. Preserve vanilla order and improve performance through compact data layouts and incremental updates. The same full-feature build must beat Paper on equivalent workloads before work on islands begins.
2. **Independent islands.** Run independent groups of chunks on their own clocks without a global tick barrier. Each island advances on one thread at a time. Verify transfers and recovery, then measure performance against Folia.
3. **Threads inside an island.** Once independent islands pass their checks, divide work within an overloaded island. Verify causal order, replay and speedup as workers are added.

Strict mode remains the single-threaded reference. Each parallel mode must document any visible differences.

## Build

Requires Linux, xmake 3.0+ and a C++23 compiler with `std::expected` (GCC 13 verified), zlib and OpenSSL. xmake fetches PACE, the network library, at the release `xmake.lua` pins.

```bash
xmake f -m debug -y
xmake build -y --all
build/linux/x86_64/debug/circuit-server --serve --offline --game-version java-1.21.8
```

This starts a temporary world on `127.0.0.1:25565`. Stop it with Ctrl+C. Add `--world /path/to/a/new/directory` to save the world.

[The development guide](docs/DEVELOPMENT.md) lists the test programs, the gates and the official jars some cases need.

## License

Source is licensed under [AGPL-3.0-only](LICENSE). AGPL-compliant commercial use is permitted. A separate commercial license is available from the rights holders; see [the licensing policy](LICENSING.md).

Circuit is an independent project and is not affiliated with Mojang or Microsoft.
