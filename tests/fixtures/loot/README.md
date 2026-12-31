# Loot observations and inputs

`block-drops.tsv` records survival breaks. The four random scenes per release have no recorded starting stream. The two `modifiers-*.tsv` files record item modifiers. Keep these observations separate from generated samples.

`weighted-block.json` is an authored pack input. The test in `tests/content/weighted_loot.cpp` installs it as the dirt table and uses an unnamed copy for gravel. The weighted choice follows the reward pool rule. The recording below gives its combined draw order. With a bare hand, half of the rolls admit the stick. The apple, stick and empty probabilities are 1/4, 1/4 and 1/2. A selected stick can also roll zero units. The test checks the distribution over 16,384 rolls per tool or explosion context and compares each cursor to a separate calculation.

## Recordings

The [probe toolkit](../../../tools/probe/README.md) recorded these scenes on both releases. The [fixtures](../probes/loot) hold every case.

* `loot/weighted_block` breaks dirt with the weighted input as its table, from 64 set states of `lab:weighted`, and wheat from 24 states of its own sequence. Every row ends with the number that the sequence yields next. Both releases agree on all breaks. Luck and Bad Luck change nothing for a broken block. The TNT cases also contain cobblestone from the floor.
* `loot/kept_data` breaks blocks with contents, names or bees. An enchanting table, a banner and a player head keep their name, patterns, profile and sound. A creeper head loses its sound. A nest or hive keeps its bees and honey with Silk Touch, and also in creative mode when it holds either. For a nest without honey 1.21.4 writes the level 0 into the stack and 1.21.8 omits it. A pot breaks into its four sherds under a pickaxe or a sword and stays whole for an empty hand, Silk Touch, `/setblock ... destroy` and TNT. Its contents fall first when a player breaks it.
* `loot/creature_deaths` kills each creature by hand, with Looting III and without a player, from eight set states of its sequence.

The recorded sequences are set without the world seed and the table's name. Streams that start from a world seed are not covered, nor is the weighted table without `random_sequence`.

## Needs a recording

Use both official releases. Keep the ordered stacks, counts, components, zero-result breaks, level draw counts and saved named sequence states before and after each action.

1. Repeat the hand breaks with Luck IV and no other effects to separate bonus rolls from changes to the stick's weight. For the binomial Fortune formula, harvest fully grown wheat at Fortune levels 0, 1, 2 and 3, resetting the wheat sequence to the same salt before each tool.
2. Put four distinct sherds on a decorated pot, insert three bricks and compare a bare hand, a normal pickaxe, a Silk Touch I pickaxe and TNT. Record the order of pot, contents and sherd drops separately from their positions.
3. Name a barrel and a white shulker box. Put three diamonds in slot 0 and a named apple in slot 26 of each. Break in survival and creative, push with a piston and detonate TNT with decay off and on. Repeat with a sealed box. The stock shulker tables use `copy_components`. For the separate dynamic case, replace the box table with one `minecraft:dynamic` entry named `minecraft:contents` and repeat. Keep the ordering of any loose stacks and the component bytes on the box.
4. Sleep through a night with an owned standing cat by the bed, then with it sitting. Observe a baby panda through a sneeze and an adult armadillo with its scute timer at one through a shed. For each compare mob loot on and off, including no-item outcomes. Reset the respective gift sequence with salts 0 through 127 as in scene 1. Check the next value, renewal timer and launch draws.
5. Replace the player, armor stand, ender dragon and endermite death tables one at a time with a single apple on a named stream. Compare a survival kill and `/kill` with mob loot on and off. For the player also toggle keepInventory. Record any equipment and XP independently of the apple.
6. Compare the three named-table destinations of `/loot` with `replace entity` and `replace block` starting at slot 1 of a player and a chest, with one slot and then two. Use `mine` at the filled box from scene 5 with a diamond pickaxe, `kill` on a red sheep and `fish` in open water with a plain rod. Repeat with a full destination. Capture the command result and success, untouched source, slots and random cursors. The present replay input carries only the table names, source player, give recipients or spawn/insert position. Additional forms need the source kind, coordinates or victim identity, tool or hand, destination slots and count.
