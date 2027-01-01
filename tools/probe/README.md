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

## Adding a version

1. Copy the description of the nearest version to `versions/<version>.json`. Correct `version`, `protocol`, `data_version`, `java_major`, `pack_formats`, `server_sha1`, `jar_variable`, `client_version` and `feature_packs`. Set `manifest` and `circuit_bundle` to `null` until Circuit has them.
2. Set the jar variable and run `probe.py detect --version <version>`. It asks the official server the questions of `capabilities.json` and prints each answer that disagrees with the file. Correct these. It also lists the few questions that no command can answer.
3. `probe.py versions` compares the file with `compatibility/versions` once a manifest exists.
4. Record the probes with `probe.py run --version <version> --server official`, then list what changed with `probe.py compare --between <nearest> <version>`.
5. A setup command that fails points to a difference that has no name yet. Add the question once; the probes that need it then work on all versions.
6. Set `circuit_bundle` when Circuit serves the version, and run the probes on it.

These parts do not carry over: the recordings themselves, clients for a protocol that `minecraft-protocol` does not know yet, exact tick control where the game has no `/tick`, and item components in versions that store item tags.

## Circuit

Circuit's console accepts the clock commands. All others go through a client that may use local commands, and its chat messages are turned back into console text with the language file in the official jar. For that reason, a Circuit run needs the jar, the client modules and a private loopback port. Circuit answers questions about the world only while its clock runs, so a question asked with a frozen clock is recorded as `unsupported`. The binary is copied first, so a build cannot replace it during a run.

A run ends only the servers it started. If the tool itself dies, the kernel ends them. Runs that share a work directory start one official server at a time.
