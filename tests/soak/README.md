# Random play

`soak_tests` lets a few synthetic players do random things in a small saved
world and checks after the ticks that the world is one a server can keep. It
looks for states that ordinary play reaches and a save, a restart, a reconnect
or a replay then refuses.

The world is `app::World` with `view::Sessions` and in-memory clients, driven
through the calls of the server's loop ([`rig.cpp`](rig.cpp)). Next to it run

- the oracle, with the same commands from the first tick on, and
- a twin: a world opened from what the checkpoint codec returned, which gets
  the same commands for the next 60 ticks before a younger one replaces it.

The checks:

| Kind | What failed |
| --- | --- |
| `input`, `prepare`, `publish` | the sessions threw while they read clients, prepared a tick or presented one |
| `shown` | the sessions reported a mismatch and went on, as they do in a server; the run goes on as well |
| `advance`, `prefix` | the runtime threw in a tick, or in a group of commands before it |
| `oracle`, `twin` | that engine threw where the runtime did not, or a twin holds another state |
| `events`, `differ` | the runtime and the oracle disagree in the events or in the state of a tick |
| `encode`, `decode`, `restore` | the state cannot be saved, read back or opened |
| `save` | the world directory refused a save |
| `open`, `reopened` | the world does not open again from its directory, or not in the state it had |

States are compared every `every` ticks and in each of the ticks after somebody
joined, left or died. Every run ends with a crash (the world opens from its last
checkpoint and the log) and a clean restart.

## Scripts

What happens is written down as a script, one action per line. The same script
always does the same. A line that does not apply, such as a hit on a creature
that is not there, does nothing, so a script stays valid when lines are taken
out of it.

```text
version java-1.21.8
seed 17
every 1
Alice join
wait 2
Alice op summon horse 8.5 -60 10.5 {Tame:1b}
Alice touch horse 0 0 0
wait 3
Alice leave
wait 2
Alice join
```

`version`, `seed` (of the world) and `every` come first, and `oracle no` for a
run without the oracle, which takes more than half of the time. Two of six seeds
run with it. The host's actions are
`wait [ticks]`, `save`, `crash`, `restart`, `freeze`, `thaw` and `step [ticks]`.
Everything else is done by Alice, Bob or Cleo:

| Action | Meaning |
| --- | --- |
| `join`, `leave`, `respawn`, `wake` | |
| `op <command>` | a command; every player is an operator |
| `hit <kind> <n>` | attacks the `n`th nearest creature of that kind (`any` for all), after stepping up to it |
| `touch <kind> <n> <hand> <sneaking>` | uses the hand on it |
| `use <hand> <yaw> <pitch>`, `release` | uses the item in the hand |
| `useon <x> <y> <z> <face> <hand>` | uses it on a block |
| `dig <x> <y> <z>`, `dug <x> <y> <z>` | begins and finishes breaking a block |
| `move <dx> <dy> <dz>`, `look <yaw> <pitch>`, `jump`, `sneak 0/1`, `sprint 0/1`, `fly 0/1`, `glide`, `swing <hand>` | |
| `steer <bits>`, `drive <dx> <dy> <dz> <yaw>`, `paddle <left> <right>`, `leap <strength>`, `land`, `stable` | on a vehicle; bit 5 of `steer` is the shift key |
| `hold <slot>`, `drop 0/1`, `swap` | |
| `click <slot> <button> <mode>`, `close`, `button <n>`, `trade <n>`, `rename <name>`, `recipe <n> <all>`, `beacon <a> <b>`, `bundle <slot> <n>`, `crafter <slot> 0/1` | in the open window; a negative slot counts from the end |
| `sign <x> <y> <z> <text>`, `book <slot> [title]`, `pick <kind>`, `watch <kind>` | |

## Test cases

A program run without arguments plays a few fixed seeds, hurts every creature by
every cause and by the blocks that hurt it on the official server, tries these
blocks on a player and on items and a few blasts on things
([`wounds.cpp`](wounds.cpp)), tries the wither rose ([`roses.cpp`](roses.cpp)),
and plays every script in [`cases`](cases). A script with an `expect <text>` line shows a defect that is
known and not repaired: its failure has to contain the text. When it no longer
fails the test says so, and the line has to go; from then on the script guards
the repair. A fixed seed that ends in one of these defects does not fail the
test.

## Searching

```bash
xmake build soak_tests
build/linux/x86_64/debug/soak_tests run --seeds 1000..2000 --seconds 1800 --out <directory>
build/linux/x86_64/debug/soak_tests play <directory>/seed-1234.soak
```

`run` groups the failures by their message without its numbers, shortens the
first ones of each group and writes them as scripts, and keeps `summary.txt` in
the directory: the seeds of each group, and what the players did and met.
`--ticks` sets the length of a run (600), `--shrink` the seconds for shortening
one script (120), `--samples` how many scripts of a group are shortened (2), and
`--step n` takes every `n`th seed, for several processes side by side.

A release build searches faster. The other builds have line numbers and name
the functions that threw. The worlds are kept in `TMPDIR` while they run. The
jar variables must be set as for the other [tests](../README.md).
