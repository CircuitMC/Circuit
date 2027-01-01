# Engine benchmarks

## Navigation work

Build `xmake build path_bench` in release mode and run
`build/linux/x86_64/release/path_bench`. Each row counts 64 turns or
queries after one warmup, on one simulation thread. The pen has no section
cursor, so `reads` counts every block probe. `columns` counts explicit
column availability checks. Allocation counts use the resource collector
below. Compare the same row in alternating builds and check its result
digest before comparing work.

- `food` follows wheat behind an unbroken wall.
- `wall` keeps a spider pushing toward an unreachable target.
- `steps` checks a floor and one edge on level ground.
- `repeat` finds the same partial path up to a wall. `fresh` moves both
  endpoints one cell along the wall each time.

## Generated terrain

`terrain_bench` generates the columns of a square area on one thread, in the
coordinate order in which a level that gains a view installs them. It needs
the official jar and the biome reports of its data generator. The times are
CPU times of the thread, so that other work on the machine disturbs them less.

```bash
xmake f -m release -y
xmake build terrain_bench
build/linux/x86_64/release/terrain_bench --version=1.21.8 --jar=server.jar \
    --reports=generated/reports --seed=20261223 --dimension=overworld --at=54,-8 --side=17
```

- The second line holds digests of blocks, biomes, scheduled turns, block
  entities, residents and structures. A change of the cost must leave them
  equal, for every `--revision`. Heightmaps and light belong to the level and
  are not part of it.
- `--stages=1` lists each stage with its runs, the distinct columns it ran
  for, and its time per generated column without and with inner stages.
  Cheap stages look dearer than they are, because their clock is read too.
- `--samples=FILE` notes call stacks by CPU time.
  `samples.py PROGRAM FILE` prints the shares of the functions. It needs line
  tables: `xmake f -m release --cxflags=-g1`.
- `--columns=1` prints the time and a digest of every column.

## Whole worlds

`engine_bench` measures one simulation thread with a full trace and no
data packs. The Python runners default to `--engine oracle`. Pass
`--engine strict` to all three runners for a strict series. Direct binary
invocations take a trailing `--strict` after the tick count. Strict checks
compare the prepared engine and every measured tick against a separate
oracle as well as checking restart. Timings run the selected engine alone
and include its change feed and internal dumps.

## Checking and measuring

From the repository root, with the [build environment](../../docs/DEVELOPMENT.md)
configured, build the benchmark and generate the inputs.

```bash
xmake f -m release -y
xmake build engine_bench
python3 tools/bench/workloads.py
bin=build/linux/x86_64/release/engine_bench
"$bin" --check java-1.21.4 tests/fixtures/workloads/water_flood.ctrace 32
"$bin" --check java-1.21.8 build/bench/workloads/idle_16_stone.wl 32
```

For either target version, `--check` compares uninterrupted execution
with a second engine restarted from the end of setup. It checks the
initial state and then each tick's state, digest, trace, ordered events,
final changes and persistence keys. A rejected command fails the run.
Lengths are in ticks, from 1 through 10,000.

For a series, use an available CPU number and keep other work off that
CPU. This example uses CPU 8. Record the host, compiler, commit and load
alongside the output. Use a separate output file for each version.

```bash
python3 tools/bench/run.py --cpu 8 --ticks 32 --repetitions 3 \
    "$bin" java-1.21.8 tests/fixtures/workloads/*.ctrace > build/bench/runs.txt
python3 tools/bench/table.py build/bench/runs.txt digests
python3 tools/bench/table.py build/bench/runs.txt scaling
```

The file list defines the series. The runner pins itself and its children
to the selected CPU. It checks every file before timing any of them, runs
one process at a time in fixed file order by default, and prints the series
only if each measurement matches its check. Each process starts from a new
world with seed zero. Setup provides the warmup. Each `--time` sample
covers one `Engine::advance` with already prepared commands. The driver
counts work and validates commands outside the clock. It reports individual
nanoseconds and the mean, nearest-rank percentiles and maximum in
milliseconds. Only a release build can produce timing records.

## Resource reports

On Linux x86-64 with the GNU linker, build a separate collector. Use
release builds of both programs from the same checkout.

```bash
xmake build engine_resources
dir=build/linux/x86_64/release
python3 tools/bench/resources.py --ticks 256 --slice 32 \
    "$dir/engine_bench" "$dir/engine_resources" java-1.21.8 \
    build/bench/workloads/idle_16_stone.wl tests/fixtures/workloads/water_flood.ctrace
```

For each input, `engine_bench --work` runs the restart check and reports
work per tick. Then `engine_resources --collect` runs one instrumented
engine. The runner compares every tick's work, the run totals, settings,
initial and final digests and random states. It checks the binary and input
hashes again before printing one JSON line per input. Neither pass measures
time. Keep these results separate from timing rows.

Each window sums the counters from `first` through `last` inclusive,
starting at 1 after setup. The final window can be shorter. `draws`
includes every raw level random draw, including rejected samples.

- The oracle counts `reads` including reads of unloaded positions and
  reads made by writes. Strict records `section_lookups` on cursor misses.
  These counters have different meanings. Both engines report `writes`
  and random-tick dispatches (`random_columns`). `requested_columns` counts
  distinct dimension and chunk pairs across those three operations per
  tick. One column requested in ten ticks contributes ten.
- Strict also reports `storage_columns`, the distinct dimension and chunk
  pairs visited per tick by the column store, including misses, light
  imports and iteration over saved columns for snapshots.
- `allocations` and `allocated_bytes` cover successful scalar, array and
  scalar nothrow C++ allocation calls wrapped at link time during
  `advance`. The totals exclude the observer's own set allocations, aligned
  allocation, direct C allocation and calls internal to shared libraries.
- `peak_rss_kib` is the collector process's Linux `VmHWM` sampled after
  the final dump. It includes setup and instrumentation. No per-window
  memory peak is inferred.

## Checking a complete series

Use the same explicit, ordered file list for all three commands. Keep
one set of results per release. The example uses two recorded inputs.
Run the timings on an otherwise idle CPU after builds and tests finish.

```bash
dir=build/linux/x86_64/release
inputs=(tests/fixtures/workloads/{piston_engines,water_flood}.ctrace)
args=("$dir/engine_bench" "$dir/engine_resources" java-1.21.4 "${inputs[@]}")
python3 tools/bench/resources.py --ticks 256 --slice 32 "${args[@]}" > resources.jsonl
python3 tools/bench/run.py --cpu 8 --ticks 256 --repetitions 6 --order alternating \
    "$dir/engine_bench" java-1.21.4 "${inputs[@]}" > timings.txt
python3 tools/bench/baseline.py --cpu 8 --resources resources.jsonl --runs timings.txt \
    "${args[@]}" > baseline.jsonl
```

The reference protocol uses six repetitions of 256 ticks. Odd repetitions
use file order and even ones reverse it. This gives each input the same
number of early and late positions. Keep every sample. `baseline.py`
checks the expected input list, binary hashes, CPU, row order, repetition
numbers, tick samples, execution settings, work and results. It fails
before printing any rows if even one complete input is missing.

Each JSON line includes the median of the six run means in milliseconds
and separate medians of their p50, p95, p99 and maximum. The spread is the
range of run means divided by their median. A spread over 10% sets
`stable` to false, using unrounded totals. Retain unstable rows for
diagnosis and exclude them from performance comparisons. For inputs
whose work changes with time, compare the same 32-tick windows using
their work counts and `median_mean_ms`. The opening window alone cannot
stand in for the whole run.

## Comparing runs

Run `python3 tools/bench/table.py runs.txt digests` before using a timing
table. The reference has no region or task scheduler. Those columns are
marked with a dash. The phase report applies only to legacy runs.

The table tool checks setup, execution parameters, binary and input hashes,
work counts, initial and final random state, repetition numbers and sample
statistics when supplied. Different final digests for a workload are
marked `NO` in the digest report and stop all timing reports. The table
alone cannot detect removal of a complete workload or reconstruct
metadata that a legacy tool never recorded.

## Workloads

**Recorded** workloads are the five `.ctrace` files of
`tests/fixtures/workloads/` (`tools/generate_workloads.py`): setup, the
fixture's settle time, then the timed ticks. Tick 1 loads the columns and tick 2 is fixture
tick 0. The window starts on tick 6 for the flood and 43 for the other
four files. The driver resolves actions against the selected release,
using zero for the level and random sequence seeds. Using the 1.21.8
recordings as input on 1.21.4 does not verify that version's behavior.

**Constructed** workloads are written by `workloads.py` and are not committed
(about 4 MB). They use a small line format without the area limit:

| Line | Meaning |
| --- | --- |
| `# text` | Comment |
| `settle N` | Total setup ticks including loading, 2 through 10,000 (generated files use 60) |
| `ticket ID CX CZ RADIUS [forced\|player]` | A chunk ticket added at tick 1. `player` adds the two tickets a server gives a player: a loading ticket of that radius and a simulation ticket of the smaller of the radius and 10 |
| `presence ID X Y Z` | A player's position, from tick 1 |
| `floor Y [BLOCK]` | Seed one layer in all loaded columns before tick 2 (default stone, no block entities, requires fixture rules) |
| `rule NAME VALUE` | A game rule, set at tick 2 |
| `norules` | Do not apply the fixture runner's rules |
| `at T set X Y Z BLOCK` | Place a block at setup tick T |
| `at T use X Y Z` | Use a block at setup tick T |
| `at T insert X Y Z SLOT ITEM COUNT` | Put items into a container at setup tick T |
| `every PERIOD PHASE <set\|use\|insert> ...` | The same actions at every tick t with t % PERIOD == PHASE |

The constructed inputs derive level random state from the world seed.
At tick 1 all tickets and presences apply before the fixture rules.
The driver seeds terrain directly into that empty state while random
ticks are disabled. At tick 2 setup actions precede rule overrides.
An `at T` line runs at engine tick T + 2. Periodic actions start at
engine tick 3 and use the absolute engine tick. They follow fixed actions.
Within each group file order is preserved. Admission numbers are assigned
in execution order. Each run round-trips the complete command log before
advancing. Setup accepts up to 18,944 commands in one tick for the largest
hopper input. The window keeps the normal 4,096 limit. A run accepts up to
65,536 commands and 40,000 columns summed over loading tickets before
overlap. The driver requires a ticket and a settle line.

Unless a file says `norules`, the fixture runner's game rules apply as they do
to recorded workloads: `randomTickSpeed 0`, no daylight cycle and no weather
cycle. The server-like workloads (`idle_16_stone`, `*_grass`, `players_*`) set the
server's values with `rule` lines.

| Family | Contents |
| --- | --- |
| `iso_<kind>_<size>` | A square of chunks with one group of machines per chunk, every block at chunk-local 3 to 12 so that no rule touches a neighbouring column. `observer`, `dust` and `hopper` draw no random numbers; `piston`, `dropper` and `items` do |
| `idle_16_stone`, `idle_16_grass` | 441 loaded columns with a floor, the server's game rules and one player, and no machine |
| `idle_16_fixture_rules` | 441 loaded columns without a floor or a player, using the fixture rules |
| `players_N` | N idle players 640 blocks apart on a stone floor, each loading a view distance of 10 (625 loaded columns per player) |
