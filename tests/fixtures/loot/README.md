# Loot observations and inputs

`block-drops.tsv` records survival breaks. The four random scenes per release have no recorded starting stream. The two `modifiers-*.tsv` files record item modifiers. Keep these observations separate from generated samples.

`weighted-block.json` is an authored pack input. The test in `tests/content/weighted_loot.cpp` installs it as the dirt table and uses an unnamed copy for gravel. The weighted choice follows the reward pool rule. The recording below gives its combined draw order. With a bare hand, half of the rolls admit the stick. The apple, stick and empty probabilities are 1/4, 1/4 and 1/2. A selected stick can also roll zero units. The test checks the distribution over 16,384 rolls per tool or explosion context and compares each cursor to a separate calculation.

## Recordings

The [probe toolkit](../../../tools/probe/README.md) recorded these scenes on both releases. The [fixtures](../probes/loot) hold every case.

* `loot/weighted_block` breaks dirt with the weighted input as its table, from 64 set states of `lab:weighted`, and wheat from 24 states of its own sequence. Every row ends with the number that the sequence yields next. Both releases agree on all breaks. Luck and Bad Luck change nothing for a broken block. The TNT cases also contain cobblestone from the floor.
* `loot/kept_data` breaks blocks with contents, names or bees. An enchanting table, a banner and a player head keep their name, patterns, profile and sound. A creeper head loses its sound. A nest or hive keeps its bees and honey with Silk Touch, and also in creative mode when it holds either. For a nest without honey 1.21.4 writes the level 0 into the stack and 1.21.8 omits it. A pot breaks into its four sherds under a pickaxe or a sword and stays whole for an empty hand, Silk Touch, `/setblock ... destroy` and TNT. Its contents fall first when a player breaks it.
* `loot/creature_deaths` kills each creature by hand, with Looting III and without a player, from eight set states of its sequence.

* `loot/block_tables` mines every block with each tool that matters, 1,090 blocks on 1.21.4 and 1,100 on 1.21.8, each from a set state of the block's own sequence, and keeps the drops and the next state of the sequence. `tests/content/recorded_block_loot.cpp` rolls the same tables from the same states. Three rows repeat the stacks of the draw before them, because soul fire and the stems of both vines cannot stand on the floor of the scene.
* `loot/mornings` sleeps through nights beside an owned cat. A standing cat leaves a gift in 166 of 256 mornings, with mob loot on or off. A sitting cat leaves none. Every gift moves the sequence of `gameplay/cat_morning_gift`.
* `loot/shedding` waits for armadillos and baby pandas. An armadillo sheds with mob loot on or off. A panda leaves its slime ball only with mob loot on. Both draw from the named sequence of their table.
* `loot/brown` kills a brown mooshroom twice from each of eight set states, in a world without slimes. Both rounds agree and give only leather and beef, so the further drop in one earlier row did not come from the mooshroom.

The recorded sequences are set without the world seed and the table's name. Streams that start from a world seed are not covered, nor is the weighted table without `random_sequence`.

## Needs a recording

Use both official releases. Keep the ordered stacks, counts, components, zero-result breaks, level draw counts and saved named sequence states before and after each action.

1. Repeat the hand breaks with Luck IV and no other effects to separate bonus rolls from changes to the stick's weight. For the binomial Fortune formula, harvest fully grown wheat at Fortune levels 0, 1, 2 and 3, resetting the wheat sequence to the same salt before each tool.
2. Put four distinct sherds on a decorated pot, insert three bricks and compare a bare hand, a normal pickaxe, a Silk Touch I pickaxe and TNT. Record the order of pot, contents and sherd drops separately from their positions.
3. Name a barrel and a white shulker box. Put three diamonds in slot 0 and a named apple in slot 26 of each. Break in survival and creative, push with a piston and detonate TNT with decay off and on. Repeat with a sealed box. The stock shulker tables use `copy_components`. For the separate dynamic case, replace the box table with one `minecraft:dynamic` entry named `minecraft:contents` and repeat. Keep the ordering of any loose stacks and the component bytes on the box.
4. Replace the tables of the morning gift, the shed and the sneeze with one that gives two named stacks. Read the launch of each stack.
5. Replace the player, armor stand, ender dragon and endermite death tables one at a time with a single apple on a named stream. Compare a survival kill and `/kill` with mob loot on and off. For the player also toggle keepInventory. Record any equipment and XP independently of the apple.
6. In both `irep` scenes, repeat the zombie weapon and chest minecart replacements. Read every affected slot before and after each command. Start the cart again with distinct items in slots 0 through 4. Compare `replace entity` on a player (hotbar slot 1) and `replace block` on a chest (container slot 1) with counts omitted, 0, 1, 2 and 5. Repeat at the last slot and on a full inventory, and select two entities together. Use tables that return nothing, a single stack of three sticks and two distinct stacks in order. Check invalid targets, missing slots and unloaded blocks.
7. Compare `give`, `spawn`, `insert` and both replacement destinations with each source below. Capture the full reply, separate `execute store success` and `execute store result`, source and destination identities and contents before and after, item components, level draws and the next named sequence value. Run directly and in a positioned frame with a different executor. Repeat the named-table control with the same starting cursors. The current `kept_data` cases record the items for `loot spawn 0 -58 0 mine 0 -60 2 diamond_pickaxe`. The `irep` cases record replies and a later hand readback. Neither records these command stores.

   - Mine the filled and sealed boxes from scene 3 and the empty-drop spawner from `kept_data`. Compare omitted tool, main hand, offhand and explicit tool with a plain diamond pickaxe, Silk Touch I and Fortune III. Repeat with tile drops disabled.
   - Use `kill` on one tagged, unsheared red sheep. Repeat sheared and burning, with a player holding a plain sword and Looting III, then from a command block without a player. Record the sheep's health, colour and equipment too. The `creature_deaths` probe observes actual deaths.
   - Use `fish minecraft:gameplay/fishing` in the centre of a 5 by 5 pool of still water two blocks deep with clear air above it. Repeat next to a wall and on dry land. Compare a plain fishing rod in each hand, an explicit rod and no tool. Record the table and tool suggestions separately from execution.
