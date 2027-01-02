# Feature probes

A probe asks a running server one question about the game and records the answer. The same probe runs on the official server of every described version and on Circuit. Comparing two recordings gives the difference between two versions, or says what Circuit supports.

```bash
export CIRCUIT_VANILLA_JAR_1_21_8=/path/to/server.jar        # one variable per version
export CIRCUIT_PROBE_NODE_MODULES=/path/to/node_modules      # only for probes with a client
export CIRCUIT_PROBE_WORK=/path/to/scratch                   # worlds, logs, unpacked libraries

python3 tools/probe/probe.py list
python3 tools/probe/probe.py run --topic commands --server official
python3 tools/probe/probe.py run --topic commands --server circuit --circuit build/linux/x86_64/debug/circuit-server
python3 tools/probe/probe.py compare --topic commands                          # Circuit with the official server
python3 tools/probe/probe.py compare --topic commands --between 1.21.4 1.21.8  # two versions
python3 tools/probe/probe.py table --format markdown                           # by ledger family and version
```

Select probes by id, `--topic`, `--family` or `--version`. The tool needs Python 3.12, Java for official servers, and Node with `minecraft-protocol` for clients. You supply the jars. The tool checks their SHA-1, downloads nothing, and keeps jars, worlds, logs, reports and recordings out of the repository. Recordings go to `.local/probe` or `CIRCUIT_PROBE_RECORDINGS`.

The [survival recording guide](SCENES.md) lists independent commands, durations and controls for travel, vehicles, chunks, ghasts, experiment packs and structure loot.
The [player scene guide](PLAYER_SCENES.md) gives recording commands, sampling plans and
remaining evidence gaps for screens, scores, world rules, viewers, joins, chat, administration,
command blocks and commands. The `scenes` table in `capabilities.json` groups those probes
for the Python dry run. Each probe still selects versions through its own `requires` list.

## Results

| Result | Meaning |
| --- | --- |
| `same` | Both sides were observed and agree. Only this is evidence of support. |
| `differs` | Both sides were observed and disagree. The first difference is printed. |
| `unsupported` | Circuit refused a command or input, or did not answer it. |
| `not-applicable` | The version's description says that it lacks something the probe or case requires. |
| `failed` | At least one side has no usable observation: a crash, a timeout, a scene that could not be built, a damaged or missing recording, or recordings of different revisions, seeds or sample sizes. |

A probe's result is the worst of its cases, in the order `failed`, `differs`, `unsupported`, `same`, `not-applicable`. A probe covers the cases it lists and not its whole family.

A recording is a file of JSON lines: a header with the probe, its revision, version, seed, sample size, tool commit and the hash of the jar or binary; one row per case and sample; and an end line. Without the end line the run counts as failed. The revision is a hash of the probe's files and `LIBRARY_REVISION`, so a changed probe has to be recorded again on both sides.

### Reading the creature trials

Each id under `creature_trials` in `capabilities.json` runs alone. Its list names shared Python files that count toward its revision. For navigation the revision also includes the selected corridors, starting positions, summons and durations from `tests/fixtures/behavior/navigation.txt`. Changing a verdict or closing a question leaves the scene intact.

In a timed section `t = 0` is the first sample, before the first turn. The last sample is taken with the clock stopped. A client event labeled 1 belongs to the first turn. Events before its boundary carry 0. A census only lists first sightings, so an empty list with a complete clock is meaningful. A navigation row gives the first tick of a frame, position relative to the lane, motion, ground contact, health, hurt and fire timers, crouching, sitting, age and love timer. Equal consecutive frames share one row.

Read the script's opening note before interpreting a result. In particular, check `triggered` before counting an interruption, `crossed` for a transfer and the observed occupancy or light for spawn tests. Compare like trials across runs. A single missed random event gives no cutoff. The separate `streams` rows contain saved named sequences and the next draw after the observation. They cannot reveal the level's unnamed random draws.

Run `python3 tests/tools/probe_tests.py CreatureTopics` for a dry check. It exercises the generated commands for each release, including functions at permission level two. The recorded command trees give roots and digests. Argument checks use the forms of these scenes and the available registry, command and world recordings. Only a live run exercises the server parsers and measures elapsed time.

## Layout

| Path | Content |
| --- | --- |
| `versions/<version>.json` | Everything that differs between versions |
| `capabilities.json` | The questions each of these files answers, and how to find the answers |
| `topics/<topic>/<probe>.json`, `.py` | Probes: data, with a script where data is not enough |
| `placement_fixture.py` | Writes the recordings of `blocks/placing_*` as the fixture of `tests/evidence/placement_cases.cpp` |
| `clicking_fixture.py`, `hearing_fixture.py`, `setting_fixture.py` | The same for `blocks/clicking_*`, `blocks/hearing` and `blocks/setting`, read by `tests/view/click_cases.cpp` |
| `recording_fixture.py` | Writes a recording as a fixture: `tests/fixtures/probes/<topic>/`, or for a conversation `tests/fixtures/commands/` |
| `probekit/` | The library: servers, console, RCON, client, tick recorder, NBT, recordings, comparison, table |

A test in `tests/tools/probe_tests.py` rejects a version number anywhere else in this directory.

## Recording the survival scenes

The `scenes` index in [capabilities.json](capabilities.json) groups the independent probes for doors,
raids, villagers, breeding and merchants. Each script starts with the seed, repetitions and how to
interpret the observations. A repetition is a new subject or group within that world. The estimated
minutes apply to one version. With both jar variables and `CIRCUIT_PROBE_NODE_MODULES` set, for example

```sh
nice -n 10 python3 tools/probe/probe.py run creatures/closing --server official \
    --work "$CIRCUIT_WORK/probe" --recordings "$CIRCUIT_WORK/recordings"
```

Omit `--version` to record every described release. For Circuit use `--server circuit --circuit PATH`.
The experimental stock census uses its own fresh world. Missing structure destinations on the flat
map leave map offers unresolved. Retain an unsuccessful attempt in the sample. Check its prerequisites
before interpreting it, particularly actual village claims, raid membership and column absence.

The tick functions record changes before movement, with game time and time of day. Unchanged fields
hold until the next row within a continuous observation. Client events stay in packet order per viewer.
Compare random trials by outcome counts and timing, allowing for different UUIDs, entity numbers and
startup ticks. The dry check runs without a server or protocol modules

```sh
nice -n 10 python3 -B tests/tools/probe_tests.py SceneTests
```

It walks the recorded command trees and exercises reply parsing. Only recording can establish registry
acceptance, actual timings and gameplay.

## Writing a probe

The JSON file names the ledger `families`, what the probe `needs` (`console`, `ticks`, `client`), the capabilities it `requires`, its usual `minutes`, `seed` and `samples`. `world`, `rules` and `feature_packs` prepare the server. `tolerance` allows a numeric difference; the default is none.

If every case only runs commands, no script is needed. Each case fills the commands in `ask`; `${field}` is a field of the case, and `${rule:...}`, `${entity:...}` and `${text:...}` come from the version's description:

```json
"defaults": {"at": "positioned 0.5 -60 0.5"},
"ask": ["execute ${at} if predicate ${predicate}", "execute ${at} unless predicate ${predicate}"],
"cases": [
  {"name": "clear sky", "setup": ["weather clear"], "advance": 150, "predicate": {"condition": "minecraft:weather_check", "raining": false}},
  {"name": "custom name", "requires": ["entity_component_predicates"], "predicate": "..."}
]
```

A case can replace `ask` and any other default. `players` joins clients of these names first; then `needs` is `client`. `pack` installs data pack files before the server starts, with keys such as `loot_table:minecraft/blocks/chest.json`. `case_files` turns a field of each case into a file of its own, and `${id}` is the case's name in it: `"case_files": {"item_modifier:t/${id}.json": "modifier"}`. Use a file and not a command when number types matter, because a command reads the same JSON as SNBT. Choose modifiers and tables without random draws; otherwise two equal servers differ.

`setup` commands must succeed; a leading `?` allows one to have nothing to do. `advance` runs that many ticks, and `then` runs more setup after them. Ask each question so that a "no" is visible as well, like the pair above. If no command of a case is answered, the case fails.

Otherwise put `run(context)` in `<probe>.py`, and `prepare(context)` if something must exist before the server starts. `context.case(name, function, requires)` records the value the function returns. In probe code:

- Ask `version.can(...)`, `version.form(...)` or `version.name(...)`. Never compare version or protocol numbers. If a difference has no name yet, add a question to `capabilities.json` and answer it in every description.
- Wait with `server.step(n)` or `server.sprint(n)`, never with `sleep`. With `ticks` in `needs` the clock is frozen from the start. A sprint can run a tick too many. `TickRecorder` counts for itself and samples exactly the ticks it was asked for.
- Record parts that may be supported separately as cases of their own, so that one missing command does not hide the rest. `capture(function)` reads such a part at the right moment and records it later; `menus/beacon` shows how.
- `client.rows()` returns everything the server sent up to now, including the effects of what the client just sent.
- `probekit/stage.py` is for scenes with creatures, hands and advancements: `trackers(...)` makes a pack that logs every trigger, and `Stage` cleans the place, summons, clicks, strikes and reads the log. `drops()` returns the items that appeared, in order.
- `probekit/talk.py` runs conversations: commands an operator sends in the chat and every message, component for component, with the success and result `execute store` gets. Such a probe is data only; its script imports `run` and `prepare`.
- Return names, not registry numbers: `context.reports.names("item")` maps them. The official server generates that report from its own jar.

## Recording survival encounters

Each of these probes starts in its own world. The Python file beside its definition gives
the controls, repetitions and interpretation. The seed fixes the world. Choices made by
entities and loot can still change between copies. The minutes in the definitions are
estimates per release, including the planned restarts.

| Question | Probe IDs |
| --- | --- |
| First fight, leaving during death, interrupted ritual, repeat rewards | `end/fight`, `end/ritual` |
| Returns, gateways, cities, shulkers, crystals and fruit | `end/portals`, `end/ship`, `end/shulkers`, `end/chorus` |
| Wither creation, bars, kills, armor, skulls and terrain | `creatures/wither_charge`, `creatures/wither_combat`, `creatures/wet_skull` |
| Chamber registration, vaults, conversion, arena combat, spawners and farm variants | `trials/chamber`, `trials/omens`, `trials/combat`, `trials/cages` |
| Heart and guardian, resin, harvests, flowers and growth | `creatures/creaking`, `blocks/pale_garden` |
| Explosions, credit, transformations and storms | `creatures/blast_drops`, `creatures/blast_credit`, `creatures/lightning`, `worlds/storms` |
| Attribute sums beyond the numbers, displays and hanging bodies aboard, rails in place of rails | `commands/overflow`, `vehicles/things_aboard`, `blocks/setting_rails` |
| Which of the neighboring columns was loaded during an action | `worlds/borders` |

From the repository root with the jar and client variables above, this records one scene on
both releases. Substitute any ID in the table. Use a fresh recordings directory to retain
an earlier draw.

```bash
nice -n 10 python3 tools/probe/probe.py run end/fight --server official --retries 0 \
    --work "$CIRCUIT_WORK/probe" --recordings "$CIRCUIT_WORK/recordings"
```

`probekit/encounter.py` writes a world sample before each tick and one at the end of an
interval. Use `frames[i].time` to align intervals, particularly after a restart. In
`views.<player>.events`, index zero precedes the first tick announcement. Index one
follows the first announcement, and so on. Player actions can be processed while the
world is frozen. Natural storms instead log each newly observed bolt during a sprint.
The official run reads command storage from a flushed save. Some questions also use
region files, scheduled block ticks and level data. A missing prerequisite can leave a
case failed or unsupported on Circuit.

Check the initial state, held stack, tracked bodies, loading flags and actual hits before
interpreting a negative result. A random phase that never occurred remains open. Compare
identities **within** a run and counts across repetitions. UUIDs, packet IDs, absolute time
and random draws can make a raw comparison differ even when the behavior agrees.

`nice -n 10 python3 tests/tools/probe_tests.py Encounters` runs the scripts against
simulated clients without opening a socket. The dry checks verify command paths against
the recorded tree digests and exercise readouts with saved chunks and recorded replies.
Only a live run checks pack loading, interactions, game timing and the interpretation of NBT.
## Survival scenes

Run one scene with `python3 tools/probe/probe.py run --server official survival/shooting` or all of them with
`python3 tools/probe/probe.py run --server official --topic survival`. Each starts with its own world. A restart
inside a scene reuses that world. The descriptions gate Mending in player body and saddle slots and the explicit
potion scales in `survival/bolts`. The unscaled controls run on both versions.

The header of each script describes how to read its cases. Each world uses seed 20261223. Counts in `defaults`
refer to separate trials in that world, including eight fishing casts of 750 ticks and 32 orb pickups per gear
combination. A world seed does not fix every entity draw. Inspect the spread across copies and follow identities
within one recording. Random UUIDs, timing and spread can produce differences even between two official runs.

A frozen world still lets players take turns. The `turn` column measures the player's play time. A `sent` row
describes client inputs. Check accepted positions and corrections before using them as evidence. The scripted
client supplies each movement itself. For a live sequence inspect the clock for gaps. The landing pack also
checks all 101 consecutive samples. For a stepped projectile the first sample is at launch and each step advances
one world tick. Chat messages delimit packets in each connection. The `later` field keeps the tail up to the
final synchronization. Only infer chunk unloads when the loaded checks show them.

Run `python3 tests/tools/probe_tests.py Survival` for the dry checks. They walk the command declarations whose
hashes are pinned by the recorded command trees, including commands in the generated functions. They check item
component names against suggestions and exercise reply readers with recorded data. The game still has to verify
the registry values, pack codecs, timing and packet exchanges.

## Adding a version

1. Copy the description of the nearest version to `versions/<version>.json`. Correct `version`, `protocol`, `data_version`, `java_major`, `pack_formats`, `server_sha1`, `jar_variable`, `client_version` and `feature_packs`. Set `manifest` and `circuit_bundle` to `null` until Circuit has them.
2. Set the jar variable and run `probe.py detect --version <version>`. It asks the official server the questions of `capabilities.json` and prints each answer that disagrees with the file. Correct these. It also lists the few questions that no command can answer.
3. `probe.py versions` compares the file with `compatibility/versions` once a manifest exists.
4. Record the probes with `probe.py run --version <version> --server official`, then list what changed with `probe.py compare --between <nearest> <version>`.
5. A setup command that fails points to a difference that has no name yet. Add the question once; the probes that need it then work on all versions.
6. Set `circuit_bundle` when Circuit serves the version, and run the probes on it.

These parts do not carry over: the recordings themselves, clients for a protocol that `minecraft-protocol` does not know yet, exact tick control where the game has no `/tick`, and item components in versions that store item tags.

## Circuit

Circuit's console accepts the clock commands. All others go through a client that may use local commands, and its chat messages are turned back into console text with the language file in the official jar. For that reason, a Circuit run needs the jar, the client modules and a private loopback port. Circuit answers questions about the world only while its clock runs, so a question asked with a frozen clock is recorded as `unsupported`. The commands that build a scene take effect there in the next tick. A sample before that tick is marked as not read, and the comparison begins with the next one. With `--turns`, the run spends the ticks that such a question or the input of a client needs. Use it for scenes that do not count ticks. The binary is copied first, so a build cannot replace it during a run.

A run ends only the servers it started. If the tool itself dies, the kernel ends them. Runs that share a work directory start one official server at a time.

### Survival scenes

Run `python3 tools/probe/probe.py run --topic survival --server official` for both versions,
or give one id such as `survival/mining` in place of `--topic survival`. The same ids
work with `--server circuit --circuit <binary>`. A refusal while the clock is frozen
counts as unsupported. The scripts explain which observations distinguish the rules.
Rows of changed states repeat until the next entry. Packet order describes what reached a
client, which can combine multiple writes to the same cell. Compare distributions of
random trials separately from deterministic transitions.

A script that also reads other files lists them in `sources`, relative to its JSON file,
so those files count towards its recording revision. To check the scenes without a server
run `python3 tests/tools/probe_tests.py SurvivalProbes`. This walks the recorded command
trees, including commands inside functions. It cannot run the official argument codecs,
simulate the game or prove packet delivery.
