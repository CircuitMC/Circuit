# Recordings of the probe toolkit

Each file holds what an official server did in one scene of [tools/probe](../../../tools/probe/README.md): a line with the probe, its revision and the version, then one JSON object per case. `tools/probe/recording_fixture.py` writes them. Conversations with the command parser are in [commands](../commands), and the loot scenes are described in [loot](../loot/README.md). A scene without a file for one release has not been recorded there yet.

The six replays listed in [probe_gaps.txt](../../view/probe_gaps.txt) compare one result per case. Each listed case differs or needs a setup the server cannot run yet. A new difference or a case that starts matching fails its test. The measurements listed below describe the fields compared.

| Recording | Releases | What it settles | Read by |
| --- | --- | --- | --- |
| `creatures/leads` | both | Which bodies a hand can tie, wild, young, sneaking, in creative mode or owned by another, and what the second click gives back. Hostile creatures, bats, pandas, turtles, tadpoles, fish, villagers, traders and angry wolves take no lead. | `tests/view/lead_cases.cpp` |
| `creatures/ways` | both | How often creatures reach a target over steps, gaps, doors, drops, climbs, water, lava and costly blocks. Each case lists its copies: arrived or not, the last place and the ticks. Copies differ by chance. | `tests/view/behavior_cases.cpp` compares route outcomes against the observed copies |
| `progress/event_facts` | both | Which players the advancement triggers of variants, ages, gear, victims, helpers and passengers name. | `tests/view/advancement_creature_cases.cpp` repeats its cases |
| `progress/interaction_items` | both | Which clicks with an item or an empty hand on a creature tell the interaction triggers, whether the event names the item and its count, and what is left in the hand. | `tests/view/probe_actions_cases.cpp` compares triggers, criteria and the hand after each click |
| `progress/statistics` | both | Which statistics grow by how much for breaking, using, crafting, damage, death, trade, containers and each way to move. | `tests/view/probe_actions_cases.cpp` compares action statistics, held items and movement |
| `progress/told` | both | What is sent when advancements, recipes and rewards arrive, are revoked and arrive again: tree, progress, flags, chat, items and the order, with announcements on and off. | `tests/view/probe_told_cases.cpp` checks packet order, announcement keys, batch sizes, tabs, slots and reward state |
| `villages/offers` | 1.21.4 | Which offers each profession has at each level, by village type: goods, costs, uses, experience and price multiplier, over many villagers. | `tests/view/probe_village_cases.cpp` checks the catalogue against observed goods, fixed prices, uses, experience and multipliers |
| `villages/hero_gifts` | both | When and what villagers throw to a hero of the village, by profession, age, level, time of day and what stands between. The delays are random, the tables and their order are not. | `tests/content/hero_gift_cases.cpp` |
| `villages/hero_breaks` | both | What stops the wait for a gift: a column that leaves and comes back starts it anew (three of six times on 1.21.4 the villager had not left the memory yet and went on), a nearer player without the effect or a hero 16 blocks away holds it, and a try ends 100 ticks after it began. | `tests/view/probe_village_cases.cpp` compares categories of gift delays and simulates the clock reset on return |

`commands/talk_broken-1.21.4.txt` is a conversation about `/reload` with broken files: a broken recipe, loot table, predicate or item modifier leaves the reload successful, and only the broken entry is missing. `commands/talk_debug-*.txt` holds the answers of `/debug` and `debug function`: how many commands are counted, and that a trace returns no result to a function around it. Its times and trace names differ in every run. `commands/talk_quiet-*.txt` shows `sendCommandFeedback` off: results are stored as ever, successes are silent, and failures, `random roll` and chat still speak.

`tests/view/recorded_talk_cases.cpp` replays `talk_debug`, `talk_quiet`, `talk_modify` and `talk_place` on both releases. It also replays `talk_packs` on both and `talk_broken` on 1.21.4. The latter two start from copies of `commands/talk_packs/{one,two}`. The placement test works on a copy of `commands/talk_place/lab` so that the new function can be loaded during the conversation. A `$` line changes a file in the temporary directory. A reload reads the selected files, rebinds the world, updates clients and runs load functions between commands. Each `-` still needs to differ. See [the exchange reader](../../view/command_exchange.hpp) for how it compares messages and stored scores. [The click replay](../../view/click_cases.cpp) tracks differences in newly readable block data in [click_data_gaps.txt](../../view/click_data_gaps.txt). Its other fields and the oracle comparison remain independent.

## Needs a recording

Run each scene on both releases. Record chat, stored success and result, and the state after each command.

* Start with a solid floor, replace the block at `0 -60 2` with air, then place each block below in turn. Run `data get block 0 -60 2`, then `data merge block 0 -60 2` with the given compound twice, reading the whole block after each merge. Check the occupied bit of the shelf and the record bit of the jukebox before and after a tick.

  | Block | Compound |
  | --- | --- |
  | Chest with a stick in slot 0, then a plain beacon | `{CustomName:'"Named"'}` on 1.21.4 and `{CustomName:"Named"}` on 1.21.8 |
  | Oak sign | `{front_text:{messages:['"a"','""','""','""']}}` on 1.21.4 and `{front_text:{messages:["a","","",""]}}` on 1.21.8 |
  | Decorated pot | `{item:{id:"minecraft:brick",count:3}}` |
  | Jukebox | `{RecordItem:{id:"minecraft:music_disc_cat",count:1}}` |
  | Chiseled bookshelf | `{Items:[{Slot:1b,id:"minecraft:book",count:1}]}` |

* With the `talk_modify` pack, put distinct stacks on the cursor and in all four player crafting slots. Test `execute if items entity @s horse.3 *`, run `item modify entity @s horse.3 t:five`, then inspect the five stacks. The existing empty-slot scene cannot identify which stack, if any, the player command addresses.
* Repeat the last draw sequence of `talk_modify` on fresh worlds with the same seed. Compare the stick count and the next two `random value 1..1000000` answers after `random reset * 5`, with and without the uniform-count modifier.
* Use the seed-zero flat world and pack from `talk_place`. In separate fresh copies place `jigsaw lab:wool lab:in` at depth 1 at `4 -60 4` and depth 20 at `36 -60 4`. Place structures `lab:frame` at `20 -60 7` and `40 -60 40`, and `lab:sandy` at `20 -60 40`. Repeat the commands without coordinates from the recorded player positions. Capture the bounding box, every changed block including wool colors and jigsaw data, and changes after a second placement in the same chunk. The pack has no structure set for either structure.
* With `sendCommandFeedback false`, query `data get entity @s`, then query `Nope`, `Motion` and `active_effects` with both stores initialized to -99. Repeat with an active effect. The replay currently cannot distinguish a missing player field from an unsupported projection.
