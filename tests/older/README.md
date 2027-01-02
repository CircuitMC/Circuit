<!-- SPDX-License-Identifier: AGPL-3.0-only -->
# Older rule sets against the released program

Worlds and logs made under a rule set before v15 go on under it, and must go on
byte for byte as in the released source (commit `681aa646`). New behavior
belongs to v15 alone. This tool looks for places where that was forgotten.

`play.cpp` makes random worlds of a seed and plays them: commands of every kind
that the older rule sets take, drawn from the state of the world, with saves
written and opened in the middle. It is built twice, once inside a copy of the
released source and once here. `tools/older_rules.py` runs both and compares
the input, the state, the trace and the refusals of every tick.

```bash
# once: a copy of the released source beside this one
python3 tools/older_rules.py prepare ../released
(cd ../released && xmake f -m debug && xmake build older_play)

# before a merge
xmake build older_play
python3 tools/older_rules.py compare ../released/<build folder>/older_play \
    <build folder>/older_play /tmp/older --worlds 1024 --ticks 80 --jobs 12
```

The official jars must be set as for the other tests (`docs/DEVELOPMENT.md`);
worlds with data packs cannot be made without them. 1024 worlds of 80 ticks
take about four minutes on twelve cores. `--first` moves on to other worlds,
`--scene` plays one scene in all of them (16: beds, anchors, carts that meet,
boats among animals).
The program exits with 1 when anything differs, names the first tick that does,
the commands before it and the difference, and ends with the commands, blocks
and entities that the worlds reached.

After a change of `world.hpp`, copy it into the released source, build both
programs again, and take the numbers of `tests/sim/older_world_cases.cpp` from
the released source, never from this one.

Not reached: fixed saves of real servers, more than two players, items with
attribute components, generated terrain, and the network protocol.

Two differences are wanted. Under the older rule sets without data packs the
released program never returns from throwing a whole stack (Ctrl and the drop
key) out of the result slot of a crafting grid that a save had filled. Here the
preview is dropped, as in v15. No log can hold that click, for the program that
would have written it did not come back. The worlds leave that click out.

Another is that carts of an older rule set which pushed each other beyond 64
blocks a tick are saved and opened again. The released program saved them, too,
but could not open the file (`shoved_cart`). The comparison of such a world ends
there, and it is named as one that the released program did not finish.
