# Gates

A gate is a list of steps. Each step ends as `PASS`, `FAIL` or `NOT-RUN`, the gate prints one line per step, and its exit status is 0 only when every planned step is `PASS`. A step that could not start is `NOT-RUN` and fails the gate; nothing is skipped silently. The scenario runner starts its server with `--on-fault stop`. A step also fails if the server log reports a fault, a withdrawn input or a presentation mismatch, even when the server went on.

| Tier | When | Command |
| --- | --- | --- |
| T1 | every step, in the lane's worktree | `tools/gate/t1.sh [scenario...]` |
| T2 | every merge into `main` | `tools/gate/t2.sh --tree <checkout> --work <directory>` |
| T3 | nightly on `main` | `tools/gate/t3.sh --tree <checkout> --work <directory>` |
| T4 | end of a stage | T3 plus that stage's exit conditions |

T4 also requires a review of stage-specific evidence.

## What every tier checks

- **Official jars required.** `CIRCUIT_VANILLA_JAR_1_21_8` and `CIRCUIT_VANILLA_JAR_1_21_4` must name readable files, and the test programs run with `CIRCUIT_REQUIRE_JARS=1`, so a case that needs a jar fails instead of being skipped.
- **Official reports required.** `CIRCUIT_BIOME_REPORTS_1_21_8` and `CIRCUIT_BIOME_REPORTS_1_21_4` must name the `reports` directories that the data generators of those jars wrote. The `reports` step fails without them, and so do the cases that read them.
- **Zero warnings.** A line with `warning:` in the debug build log fails the gate. An incremental build shows only the warnings of the files it compiled; `--rebuild` compiles all of them again, and T2 always builds its debug tree from nothing with the compiler cache off.
- **Test program coverage.** Before launching tests, `program-list` asks xmake for every active target ending in `_tests` in the requested build mode. Each must appear exactly once in `GATE_PROGRAMS` in `tools/gate/lib.sh`. A missing or extra entry, a duplicate, a configuration mismatch or a failed query stops the run. Register new targets in the same change. Run `bash tests/tools/gate_program_list_tests.sh` to check discovery and failure reporting.
- **Every registered case.** The gate clears inherited `CIRCUIT_TEST_FILTER`, `CIRCUIT_TEST_LIST` and `CIRCUIT_TEST_SHARD`. For each binary it runs unfiltered discovery once with `CIRCUIT_TEST_LIST=1` and saves the sorted, unique, nonempty inventory in `<mode>-<program>.cases`. For execution it sets `CIRCUIT_TEST_TIMES=1` and checks each completed name in order against the corresponding slice of that inventory. Missing, extra, repeated or misplaced cases fail even if the total is correct. T2 requires the list step and each planned shard separately.
- **Execution.** At most `--test-jobs` programs run at a time (default 6), longest first. Each process must exit 0 without a timeout or sanitizer report. Each execution log must end with the program's own summary matching the completed cases, with zero failures and zero skips. Run `bash tests/tools/gate_case_coverage_tests.sh` to exercise discovery, environment isolation and coverage errors, and `bash tests/tools/gate_environment_tests.sh` for the required inputs and the crash limit.
- **Compiler crashes.** When a build stops with an internal compiler error, it is continued from where it stopped, at most `CIRCUIT_GATE_COMPILER_CRASHES` times (default 5), and the build step says how often that happened. The log keeps every attempt, so the warning count still covers every file. No other failure is retried: a test program that dies is a failed step.
- **Timing.** Every step line carries its seconds; the programs line gives the side-by-side time and the sum of the single times. The longest program bounds the side-by-side time, so more than a few programs at a time gain little until that program is split into shards.

The programs that take minutes run as shards (`CIRCUIT_TEST_SHARD=i/n`, `i` from 0 to `n - 1`), each shard its own step: `evidence_tests` and `simulation_tests` in four, `storage_tests` in three, `content_tests` in twelve. `CIRCUIT_GATE_SHARDS="evidence_tests=8 storage_tests=2"` replaces that list and an empty value turns shards off. A shard may run zero cases only when its slice of the inventory is empty. `CIRCUIT_GATE_TEST_TIMEOUT` and `CIRCUIT_GATE_BUILD_TIMEOUT` bound a program and a build in seconds (defaults 7200 and 3600).

## Engine matrix

A complete lane run and every T2 mode check `engine-matrix.log` against
[`engine_inputs.txt`](engine_inputs.txt) and the expansion rules in
[`engine_runs.py`](engine_runs.py). Each row identifies the program,
selected engine, bundle, data packs, seed, input, outcome, fresh starts
and restores. The test observes these inputs at the factory. Missing,
duplicate and unexpected runs fail even if the case counts match. Only
logs from the current run are used. A failed shard invalidates the matrix.

The full gate requires `strict` as the selected engine. It also requires
an independent `oracle` row for each of the 476 harness traces, both with
and without the matching version's official data packs. Without packs, 64 of those
traces and 32 reference recordings must report missing loot data. Four
open traces must reproduce their recorded first mismatch. The report
counts these two groups separately from passes. The 41 fixed scenarios
and 64 random seeds run on both versions. Four persistent histories per
version start with a namespaced checkpoint. These report zero fresh starts
and count every restore, including the state at tick zero. Storage and Anvil scenario
round trips cover 1.21.8. Review catalogue changes with their fixtures
and run `python3 tests/tools/engine_matrix_tests.py` to check failure cases.

## T1: `t1.sh`

Runs `tools/check.sh --lane` in the tree the script belongs to, then the client scenarios named on the command line (or selected with `--tag`) against a copy of the `circuit-server` it just built. The copy matters: a later build rewrites the build output, and a probe must not have its server replaced under it.

Scenario settings come from the environment. A worktree made by `tools/worktree.sh` provides the port base, the work directory and the jars in `.circuit-worktree.env`; the evidence directories are named by `CIRCUIT_SCENARIO_MANIFEST`, `CIRCUIT_PROBE_DIR` and `CIRCUIT_REFERENCE_DIR`. When scenarios are named and a setting is missing, the scenario step is `NOT-RUN` and the gate fails. The server listens on the slot's port base plus 2 and gets, per version, a configuration that names the version and its official jar unless `CIRCUIT_SCENARIO_CONFIG_1_21_8` or `CIRCUIT_SCENARIO_CONFIG_1_21_4` names another file.

## T2: `t2.sh`

T1 and T2 disable xmake's compiler cache so each new object records its header dependencies. Before reusing an incremental tree, the gate checks the selected mode's object records. If a record lacks compiler dependency data, the gate rebuilds the mode. This prevents mixing callers and callees built with different versions of a shared header.

Exports one commit of a checkout (default `HEAD`; `--working-files` takes the files as they are), makes one copy per tree kind under the work directory, and in each copy builds every target and runs every test program:

| Tree | Build | Extra |
| --- | --- | --- |
| `debug` | from nothing, compiler cache off, zero warnings | compatibility ledger, ledger tool tests, gate tool tests |
| `asan` | incremental in the kept copy | `ASAN_OPTIONS=detect_leaks=1` |
| `ubsan` | incremental in the kept copy | `UBSAN_OPTIONS=print_stacktrace=1`; the mode stops at the first report |
| `tsan` | incremental in the kept copy | `TSAN_OPTIONS=halt_on_error=1`, run under `setarch -R` |

`--trees "debug ubsan"` selects kinds, `--side-by-side N` runs N trees at a time (default 1; each tree uses `--jobs` compilers and `--test-jobs` programs). The copy is verified against the exported commit before it is built. The gate uses the scripts next to `t2.sh`, not those of the candidate. Logs are in `<work>/<kind>/logs/`.

The work directory is the only place written. Give each concurrent run its own; nothing is shared between two work directories except the xmake global directory when `XMAKE_GLOBALDIR` is set.

## Client scenarios: `scenarios.py`

A scenario is a probe script and, per game version, exactly one official reference output. The probes and references are kept outside this repository, so the tool takes their directories as arguments, and a manifest pins every reference by path and SHA-256:

```text
# <scenario> <version> <reference> <sha256> <probe> [option=value ...]
effects2  1.21.8  c61/ef6-official-1.21.8.out  437a3457...  effects2.js  tags=effects
effects2  1.21.4  c61/ef6-official-1.21.4.out  0c9d11e2...  effects2.js  tags=effects
ns-place  1.21.8  c513b/np1-official-1.21.8.out  5b0e...    ns-place.js  compare=added-as-set refpack=c513b/nscraft
old-only  1.21.4  not-applicable
```

The manifest is rejected when a scenario and version has two lines, when a scenario lacks a line for a version, or when a line is malformed. A step fails when its reference is missing or no longer has the pinned hash, when its output is missing, or when the output differs. `python3 tools/gate/scenarios.py --help` lists the options of a manifest line.

| Subcommand | Purpose |
| --- | --- |
| `check` | validate the manifest, the pins and, with `--probes`, the probe files |
| `run` | start the given server binary once per scenario and version on the given port with a fresh world, run the probe, stop the server it started, and compare the output with the pinned reference |
| `compare` | judge outputs that are already stored as `<outputs>/<scenario>-<version>.out` |
| `diff` | show the steps where two outputs differ; the exit status follows the bytes, not the parsed view |
| `pin` | print `<reference> <sha256>` for new manifest lines |

`run` never kills a process it did not start: a port that is already in use makes the step `NOT-RUN`. A probe that times out, exits with an unexpected status, or loses its server fails its step. Probes that wait on the wall clock produce false differences on a loaded machine; `--cpus` pins the server and the probe to a CPU list.

## Shared functions: `lib.sh`

`tools/check.sh --lane` and the tier scripts source `lib.sh` for the step records, the build with its warning count, the side-by-side program runner and the summary.

## T3 and selected client suites

`bash tools/gate/t3.sh --tree . --work /absolute/path/outside/the/checkout` runs all four T2 configurations for one commit. It then builds a release server from the same commit export for timed client scenarios and verifies its executable digest again at the end. T3 accepts the T2 revision and parallelism options. It rejects working files and partial build or client selections. Set `CIRCUIT_CLIENT_JOBS` to run multiple independent protocol servers, each with its own world, port and simulation thread. For time-sensitive probes, set `CIRCUIT_PROBE_WORKDIR` to an existing local directory with low write latency. Each protocol case gets a fresh temporary directory there. The build, client worlds, replays and recorded results keep their normal paths. Leave enough free ports above `CIRCUIT_PORT_BASE` (default 25600). Use a test network isolated from public interfaces. Never enable local commands on a shared server.

For a lane, pass one or more `--case GROUP/NAME` options to T1. For example, `bash tools/gate/t1.sh --case client/smoke --case replay/craft` runs the lane checks and both suites on each supported version. Select both lighting scripts together. The existing name and tag selectors still run standalone protocol probes.

The independent inventory in `clients.txt` pins the script or probe bundle digest, step count and applicable references. The harnesses, captures and official outputs remain external. Each invocation creates a fresh results directory. Only a complete run produces `passed.json`. A reference check alone cannot produce it.

* **Protocol** uses the manifest and paths documented above. A probe bundle includes its arguments, environment overrides, expected exit, comparer and pack files. The gate starts a fresh offline server with player rules and loopback commands for each pair. It checks the actual output with the registered comparer twice and verifies the saved server configuration. The `drown` and `window-sync` probes use flat plains with bedrock, two layers of dirt and a grass surface. This keeps water in the drowning pit and supports the sand beneath the cactus. In the inventory probe, drawing water exposes the dirt at Y=-62. The player aims at that block to pour the water back.
* **Client** requires an executable `CIRCUIT_CLIENT_RUNNER`. It receives four positional arguments, the source tree with the built server, a new output directory, version and scenario. Use the build mode in `CIRCUIT_CLIENT_MODE` (debug on T1 and release on T3). It must launch the matching client on the built server, write the executed script as `NAME.txt` and the complete numbered client report as `NAME.report`. Smoke also writes the `reopen` and `location` scripts and reports after two restarts, with all three shutdown ticks in `ticks`. Keep the three pairs of `client.log` and `server.log` in `smoke/VERSION/{build,reopen,location}` and the saved `world` beside these directories. Report `manifest` as `circuit-world 2` and both `generations` as arrays of kind, tick, serial, SHA-256 and column count, in manifest order. The gate compares the recorded chain to the three actual server starts and stops and checks the retained generation files. The single `lighting` invocation writes two result directories `light-build` and `light-check` with the corresponding scripts, reports, `samples.txt`, count in `samples` and digest in `sha256`. The showcase uses an imported 1.21.8 world and a separately verified 1.21.4 fixture. The latter does not imply native 1.21.4 Anvil import support.
* **Replay** requires `CIRCUIT_REPLAY_RUNNER` with the same arguments. For `craft`, write the 48-step output to `actual.out` and retain `server.log` with the matching release, fresh start at tick zero and clean shutdown. For `v0-a` and `v0-b`, replay the fixed input and timing decisions twice and require identical output. Write outbound records to `actual` and include `events` and `frames` counts. Include the input digest in `script` and the output digest in `sha256`.

Retain the Fabric loader's game version line in each `client.log` and the matching server's start and stop lines in `server.log`. Store both logs under `NAME/VERSION/build` for crafting, survival and redstone, and in the individual result directory for showcase and each lighting step. Report `start` and `stop` ticks for showcase and both lighting steps. The lighting check must resume from the build's shutdown tick.

Each external runner must record the tested server's SHA-256 first in `inputs.sha256` in its output directory. The lighting pair shares one such file in `lighting-VERSION`.

Both external runners must exit successfully and write `result.json` with `version`, the unprefixed `suite`, integer `steps`, `result` equal to `PASS`, and the fields above. A missing, skipped, duplicate or mismatched case fails the run. Keep the scripts, worlds, reports and logs outside the public tree.
