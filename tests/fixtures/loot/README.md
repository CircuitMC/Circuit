# Loot observations and inputs

`block-drops.tsv` records survival breaks. The four random scenes per release have no recorded starting stream. The two `modifiers-*.tsv` files record item modifiers. Keep these observations separate from generated samples.

`weighted-block.json` is an authored pack input. The test in `tests/content/weighted_loot.cpp` installs it as the dirt table and uses an unnamed copy for gravel. The weighted choice follows the reward pool rule. The recording below gives its combined draw order. With a bare hand, half of the rolls admit the stick. The apple, stick and empty probabilities are 1/4, 1/4 and 1/2. A selected stick can also roll zero units. The test checks the distribution over 16,384 rolls per tool or explosion context and compares each cursor to a separate calculation.

## Recordings

The [probe toolkit](../../../tools/probe/README.md) recorded these scenes on both releases. The [fixtures](../probes/loot) hold every case.

* `loot/weighted_block` breaks dirt with the weighted input as its table, from 64 set states of `lab:weighted`, and wheat from 24 states of its own sequence. Every row ends with the number that the sequence yields next. Both releases agree on all breaks. Luck and Bad Luck change nothing for a broken block. The TNT cases also contain cobblestone from the floor.
* `loot/kept_data` breaks blocks with contents, names or bees. An enchanting table, a banner and a player head keep their name, patterns, profile and sound. A creeper head loses its sound. A nest or hive keeps its bees and honey with Silk Touch, and also in creative mode when it holds either. For a nest without honey 1.21.4 writes the level 0 into the stack and 1.21.8 omits it. A pot breaks into its four sherds under a pickaxe or a sword and stays whole for an empty hand, Silk Touch, `/setblock ... destroy` and TNT. Its contents fall first when a player breaks it.
* `loot/creature_deaths` kills each creature by hand, with Looting III and without a player, from eight set states of its sequence.

The recorded sequences are set without the world seed and the table's name. Streams that start from a world seed are not covered, nor is the weighted table without `random_sequence`.
