# Running an offline server

Circuit can run a local, single-threaded simulation for Java Edition 1.21.4 or 1.21.8. Each process serves one version. Offline login accepts unverified identities. Keep the server on loopback or an isolated test network.

## Start and stop

Follow the [build instructions](DEVELOPMENT.md#build) from the repository root. For a first run, choose a new directory for your test world.

```bash
server="$PWD/build/linux/x86_64/debug/circuit-server"
"$server" --serve --offline --game-version java-1.21.8 --world "$PWD/worlds/trial"
```

The startup line prints the bound address, port and recovered tick. The default address is `127.0.0.1` and the default port is `25565`. Pass `--port 0` to choose an available port. Ctrl+C or SIGTERM stops the listeners, drains any remaining disconnects and saves the world. Run the same command again to reopen it. Without a world directory the simulation lives in memory until shutdown.

Use `--game-version java-1.21.4` and a separate world directory for 1.21.4. Circuit rejects a world with a different bundle, rule set or persistent entity namespace.

## What to expect

New overworld columns have one stone layer. Protocol clients can join, confirm their initial position, receive chunks and light, see nearby entities, use basic inventory actions and place or break supported blocks. Local tests with two simultaneous connections cover block updates, prediction acknowledgements and restart with saved changes on both versions.

The command accepts offline sessions only. Movement has basic distance and world-boundary checks. Full collision and survival handling, container screens, persistent player positions and unmodified-client playthroughs remain under development. The game mode controls initial play and a limited set of actions. Players spawn at the world's spawn point on each login. The simulation keeps their inventory across a saved restart.

## Configuration

Pass a UTF-8 text file with `--config <path>`. Use one `key=value` per line. Blank lines and lines starting with `#` are ignored. Command-line values override the file. Additional `--data-pack` entries follow any packs in the file.

```properties
game-version=java-1.21.4
bind-address=127.0.0.1
port=25566
online-mode=false
world-directory=worlds/trial-1.21.4
game-mode=creative
view-distance=3
simulation-distance=2
game-rule.spawnChunkRadius=1
```

```bash
"$server" --serve --config trial.properties
```

| Setting | Default | Meaning |
| --- | --- | --- |
| `game-version` | `java-1.21.8` | Either bundle listed by `--list-versions` |
| `bind-address`, `port` | `127.0.0.1`, `25565` | Listening address and port |
| `online-mode` | `true` | Startup requires `--offline` or `online-mode=false` |
| `motd` | `A Circuit server` | Server-list text |
| `max-players`, `max-connections` | 20, 256 | Players in play and total open sockets including login and status |
| `compression-threshold` | 256 | Bytes before compression, or `-1` to disable |
| `max-queued-bytes` | 16777216 | Output limit per connection |
| `login-timeout`, `keep-alive-timeout` | 30, 30 | Seconds for login through configuration and for a keep-alive reply |
| `view-distance`, `simulation-distance` | 6, 4 | Sent radius of 2–32 chunks and simulated radius of 1–8 |
| `pause-when-empty-seconds` | 60 | Delay until simulation pauses without players. Zero or less disables pausing |
| `game-mode` | `survival` | Initial `survival` or `creative` mode |
| `difficulty` | `easy` | `peaceful`, `easy`, `normal` or `hard` |
| `seed`, `floor-y` | 1, −61 | New worlds retain these values across restarts |
| `game-rule.<name>` | Bundle defaults | Initial boolean or integer rule value for a new world |
| `world-directory` | Unset | Save directory, equivalent to `--world` |
| `autosave-ticks`, `log-sync-ticks` | 6000, 20 | Checkpoint and input-log synchronization intervals |
| `entity-namespace` | Unset | Persistent identity UUID, equivalent to `--entity-namespace` |
| `vanilla-server-jar`, `data-pack` | Unset | Matching official jar followed by optional pack directories or zip files |

## Saves and entity IDs

The server takes exclusive ownership of the world directory. It writes inputs before advancing each tick and saves full checkpoints. After an interruption it restores the latest usable checkpoint and replays the durable log. For a shorter window of potential data loss, set `log-sync-ticks=1`. Reopening a world with pending log entries requires the data packs used to record them.

The default rule set is v12 with checkpoint format 53. For persistent entity UUIDs, choose a distinct nonzero, lower-case namespace UUID for a new world and pass it with `--entity-namespace`. This selects v13 and format 54. Keep the UUID with the world's backup records and provide it on every open, including exports. This option cannot convert an existing v12 world. Back up the original before testing any different server build.

## Data and world tools

Use your own official server jar for the selected release. See [data packs](DATA_PACKS.md) for precedence and supported resources. Repeat the same data options for a server, import or export that uses these packs.

```bash
"$server" --data-report --game-version java-1.21.8 --vanilla-jar /path/to/server.jar
"$server" --compatibility --game-version java-1.21.4
```

Anvil interchange supports the 1.21.8 overworld with DataVersion 4440. Stop both servers before conversion. Use a copy of the Java world and new destinations.

```bash
"$server" --import-anvil /path/to/java-copy --world "$PWD/worlds/imported"
"$server" --export-anvil /path/to/new-java-world --world "$PWD/worlds/imported"
```

The importer reports unsupported content. Opting into `--substitute-unsupported` can replace blocks and discard unsupported entities or items. Review the report. Export covers a subset of saved state and leaves lighting and heightmaps for the game to compute. Keep the original world.

## Trace fixtures

The server's fixture commands exercise the strict runtime. The separate `circuit-fixture` program uses the sequential oracle. A recording made by either tool describes Circuit's own behavior. Only independently observed traces can establish compatibility.

```bash
"$server" --check-fixture tests/fixtures/harness-1.21.4/lever_attachment.ctrace
"$server" --record-fixture tests/fixtures/skeletons/hopper_chain.ctrace --output /tmp/hopper.ctrace
"$server" --diff-fixtures /tmp/hopper.ctrace tests/fixtures/reference/hopper_chain.ctrace
```
