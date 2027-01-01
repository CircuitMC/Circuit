# Campaigns

A campaign plays on a real server process with protocol clients. Commands help only where a bot cannot play, and the report counts that help. It looks for what single scenes do not show: crashes, faults, lost things after a restart, growing memory and long ticks.

| Name | What happens |
| --- | --- |
| `short` | About a minute on a flat world: four players, one restart and one kill |
| `journey` | One player from the first tree to a beacon: tools, iron, diamonds, the Nether, blazes, the stronghold, the dragon, the outer islands and the wither. A restart or a kill follows every stage |
| `crowd` | Many players do ordinary things in no sensible order in three dimensions, leave, return and die |
| `farms` | Sugar cane machines, hoppers, a zombie cage, fields, animals and villagers over several days |
| `explore` | Players fly fixed lines over new ground, then back and forth over the same ground. Once a minute the report lists memory, entities, tick times and ground that stays loaded far from everybody |

They need Node.js with `mineflayer`, `minecraft-protocol` and `vec3`. Set `CIRCUIT_PROBE_NODE_MODULES` to their `node_modules`, and the variables of the [probe toolkit](../probe/README.md) for the official jars. A journey and a crowd on generated terrain need the biome reports as well.

```sh
python3 tools/campaign/campaign.py run short --circuit build/linux/x86_64/release/circuit-server --version 1.21.8
python3 tools/campaign/campaign.py run journey --circuit <server> --stages wood,stone,food
python3 tools/campaign/campaign.py run crowd --circuit <server> --players 16 --minutes 60
python3 tools/campaign/campaign.py run farms --circuit <server> --generations 6 --day 24000
```

Without `--version` both releases run. `--server official` plays on the official server instead. This shows whether a surprise belongs to the bot or to Circuit. Worlds, server logs, bot logs and `report.json` stay in the directory named by `--work`.

A campaign fails if

- the server stops by itself, reports a fault or refuses to open its world again,
- a player loses the connection without asking for it,
- position, inventory, experience or the blocks around a player differ after a restart or a kill,
- memory grows faster in the second half than `--growth` allows, or
- a stage does not reach its goal.

Tick times are reported, not judged. They depend on the machine, so use a release build and a disk that is not busy. Each log record reaches the disk within a second, and a slow disk makes the ticks wait.
