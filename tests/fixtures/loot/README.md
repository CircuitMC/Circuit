# Loot observations and inputs

`block-drops.tsv` records survival breaks. The four random scenes per release have no recorded starting stream. The two `modifiers-*.tsv` files record item modifiers. Keep these observations separate from generated samples.

`weighted-block.json` is an authored pack input. The test in `tests/content/weighted_loot.cpp` installs it as the dirt table and uses an unnamed copy for gravel. The weighted choice follows the reward pool rule. Its combined draw order still needs a recording. With a bare hand, half of the rolls admit the stick. The apple, stick and empty probabilities are 1/4, 1/4 and 1/2. A selected stick can also roll zero units. The test checks the distribution over 16,384 rolls per tool or explosion context and compares each cursor to a separate calculation.

## Needs a recording

Use both official releases. Keep the ordered stacks, counts, components, zero-result breaks, level draw counts and saved named sequence states before and after each action.

1. Install the input as `data/minecraft/loot_table/blocks/dirt.json`. Use a flat world with seed 57, random tick speed zero and tile drops on. For each salt from 0 through 127 reset `lab:weighted` with both seed and id inclusion disabled. Break separate dirt blocks in survival with an empty hand, a Silk Touch I iron shovel, a Fortune III iron shovel and shears. Keep drops apart to prevent merging. Then detonate primed TNT next to one dirt block with TNT drop decay off and repeat with it on. Repeat the series without `random_sequence` and with the harness level seed set to zero.
2. Repeat the hand breaks with Luck IV and no other effects to separate bonus rolls from changes to the stick's weight. For the binomial Fortune formula, harvest fully grown wheat at Fortune levels 0, 1, 2 and 3, resetting the wheat sequence to the same salt before each tool.
3. Break a named enchanting table with a diamond pickaxe, a player head with a profile and note block sound in both standing and wall form, and a patterned named banner. Compare with plain instances. Record the block entity before removal and the exact component patch of each drop. Repeat with Silk Touch I on a bee nest and beehive, each empty and occupied at honey levels 0 and 5.
4. Put four distinct sherds on a decorated pot, insert three bricks and compare a bare hand, a normal pickaxe, a Silk Touch I pickaxe and TNT. Record the order of pot, contents and sherd drops separately from their positions.
