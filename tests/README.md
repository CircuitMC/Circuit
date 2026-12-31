# Tests

Each directory below holds one test program; `xmake.lua` builds every `.cpp`
file of the directory into it.

| Program | Directory |
| --- | --- |
| `contract_tests` | `tests/contracts/` |
| `net_tests` | `tests/net/` |
| `rules_tests` | `tests/rules/` |
| `simulation_tests` | `tests/sim/` |
| `evidence_tests` | `tests/evidence/` |
| `protocol_tests` | `tests/protocol/` |
| `data_tests` | `tests/data/` |
| `content_tests` | `tests/content/` |
| `progress_tests` | `tests/progress/`, including the [criterion audit](../docs/ADVANCEMENTS.md) |
| `storage_tests` | `tests/storage/` |
| `anvil_tests` | `tests/anvil/` |
| `soak_tests` | `tests/soak/`, see [its guide](soak/README.md) |

When adding a program, register its `*_tests` target in `xmake.lua` and
`GATE_PROGRAMS` in `tools/gate/lib.sh` in the same commit. The gate checks
each active test target appears exactly once in the list.

## Adding cases

Add a new `.cpp` file to the program's directory and define cases with
`CIRCUIT_TEST` from `tests/support/check.hpp`:

```cpp
// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"

using circuit::test::require;

CIRCUIT_TEST("levers power the block they are on") {
    require(1 + 1 == 2, "arithmetic");
}
```

No other file changes: the build picks the file up, and the program's runner
finds the case. Case names are unique within a program; a duplicate makes the
program exit with status 2. `CIRCUIT_SOURCE_DIR` is the repository root, for
reading `tests/fixtures`.

The file that holds a program's `main()` (`<name>_tests.cpp`) registers its
cases with `suite.run(name, body)` and runs every case of the program in
`suite.finish()`. Bodies given to `suite.run` execute in `finish()`, not where
they are written. These files change only together with the interfaces they
share with other work; new cases go into new files.

## Running

A program runs its cases sorted by name and ends with one summary line:

```
net_tests: 8 passed, 0 failed, 0 skipped for a missing jar
```

The exit status is 0 when every case passed, 1 when a case failed, and 2 when
the selection or the set of names is invalid.

| Variable | Effect |
| --- | --- |
| `CIRCUIT_TEST_FILTER=text` | Run only the cases whose names contain the text |
| `CIRCUIT_BEHAVIOR=all` or text | `content_tests`: compare every recorded way of a creature, or those whose line contains the text (default: one in forty). All of them take hours in a debug build |
| `CIRCUIT_BEHAVIOR_TABLE=1` | `content_tests`: print each recorded answer and the one given here |
| `CIRCUIT_TEST_SHARD=i/n` | Of the selected cases, sorted by name, run those whose index modulo `n` is `i` (`0 <= i < n`); `n` processes with `i` from 0 to `n - 1` run every case exactly once |
| `CIRCUIT_TEST_LIST=1` | Print the selected case names, one per line, and run nothing |
| `CIRCUIT_TEST_TIMES=1` | Print the duration of each passed case and the engine matrix rows |
| `CIRCUIT_SAVED_TICKS=n` | `simulation_tests`: save and reopen the world after the first four ticks of each engine and then after every `n`th (default 1, every tick; 0 turns the check off). A world of more than 256 columns is checked at its first tick and then once in four times as many ticks as it has columns |
| `CIRCUIT_DISTURBED_TICKS=n` | `simulation_tests`: a search, off by default. Copies the world every `n`th tick and at the end of each engine, disturbs each copy in some 50 ways (teleports, blasts, fluids, removals, bodies at their last point of health and more), runs it for a few ticks and saves it. 100000 leaves only the last state of each engine. It takes hours |
| `CIRCUIT_DISTURBANCE=text` | Restrict that search to the disturbances whose names contain the text. The sweeps of creature sources are searched only with it |
| `CIRCUIT_ENGINE=oracle` | Select the engine under test (currently the only engine) |
| `CIRCUIT_ENGINE_RUNS=1` | Print matrix rows without enabling timings |
| `CIRCUIT_REQUIRE_JARS=1` | Fail every case that needs an official server jar that was not given |

In `simulation_tests` every engine that a case opens checks itself: after each
tick its state must pass the checkpoint writer, come back equal from the
reader and open again with the same dump. A state that cannot be saved or
reopened fails the case, whatever the case itself asserts. The linker replaces
the engine factories (`--wrap` in `xmake.lua`,
[`support/saved_ticks.cpp`](support/saved_ticks.cpp)), so cases need no changes.

Use selection variables when running a test binary directly or via `xmake run`.
`tools/check.sh` clears inherited filters, shard selections and list mode.
The gates select their own shards with `CIRCUIT_GATE_SHARDS` and verify the
completed names against an unfiltered list from each binary. Keep case names
nonempty and on one line. Shard processes use ephemeral ports and their own
temporary directories.

## Official server jars

Some cases of `content_tests` and `data_tests` read the data packs of the
official server jars named by `CIRCUIT_VANILLA_JAR_1_21_8` and
`CIRCUIT_VANILLA_JAR_1_21_4`. They get the paths from
`circuit::test::official_jar()`. Without a jar such a case leaves out the
checks that need it, still passes, and is counted in the summary line as
skipped for a missing jar. With `CIRCUIT_REQUIRE_JARS=1` it fails instead, so a
gate cannot pass without having run those checks.

The built-in world presets also need the reports of the official data
generators, named by `CIRCUIT_BIOME_REPORTS_1_21_8` and
`CIRCUIT_BIOME_REPORTS_1_21_4` and read through
`circuit::test::official_reports()`, which follows the same rules.

## Long cases

The following programs split large inputs across cases so that shards
can share the work.

- `evidence_tests` checks each version's traces, the repository's fixtures
  and the skeletons in four parts each.
- `content_tests` checks the official traces with the official data packs
  in four parts per version.
- `storage_tests` injects a crash at every file operation, with one case
  per history and storage policy.
- For each version, `simulation_tests` runs each fixed scenario as its own
  case and divides 64 random seeds among eight cases.

Each fixture part takes every fourth file of the sorted directory listing
(`tests/support/fixture_parts.hpp`), so each file is checked in exactly one
part.

When adding a scenario or a recorded input, update the [engine matrix](../tools/gate/README.md#engine-matrix)
in the same change. A matrix row identifies one input within a case. For
example, each batch of eight seeds must produce eight different rows.
