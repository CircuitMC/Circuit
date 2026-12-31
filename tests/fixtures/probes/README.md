# Recordings of the probe toolkit

Each file holds what an official server did in one scene of [tools/probe](../../../tools/probe/README.md): a line with the probe, its revision and the version, then one JSON object per case. `tools/probe/recording_fixture.py` writes them. Conversations with the command parser are in [commands](../commands), and the loot scenes are described in [loot](../loot/README.md). A scene without a file for one release has not been recorded there yet.

| Recording | Releases | What it settles | Read by |
| --- | --- | --- | --- |
| `creatures/leads` | both | Which bodies a hand can tie, wild, young, sneaking, in creative mode or owned by another, and what the second click gives back. Hostile creatures, bats, pandas, turtles, tadpoles, fish, villagers, traders and angry wolves take no lead. | `tests/view/lead_cases.cpp` |
| `creatures/ways` | both | How often creatures reach a target over steps, gaps, doors, drops, climbs, water, lava and costly blocks. Each case lists its copies: arrived or not, the last place and the ticks. Copies differ by chance. | nothing yet |
| `progress/event_facts` | both | Which players the advancement triggers of variants, ages, gear, victims, helpers and passengers name. | `tests/view/advancement_creature_cases.cpp` repeats its cases |
| `progress/interaction_items` | both | Which clicks with an item or an empty hand on a creature tell the interaction triggers, whether the event names the item and its count, and what is left in the hand. | nothing yet |
| `progress/statistics` | both | Which statistics grow by how much for breaking, using, crafting, damage, death, trade, containers and each way to move. | nothing yet |
| `progress/told` | both | What is sent when advancements, recipes and rewards arrive, are revoked and arrive again: tree, progress, flags, chat, items and the order, with announcements on and off. | nothing yet |
| `villages/offers` | 1.21.4 | Which offers each profession has at each level, by village type: goods, costs, uses, experience and price multiplier, over many villagers. | nothing yet |
| `villages/hero_gifts` | both | When and what villagers throw to a hero of the village, by profession, age, level, time of day and what stands between. The delays are random, the tables and their order are not. | `tests/content/hero_gift_cases.cpp` |
| `villages/hero_breaks` | both | What stops the wait for a gift: a column that leaves and comes back starts it anew (three of six times on 1.21.4 the villager had not left the memory yet and went on), a nearer player without the effect or a hero 16 blocks away holds it, and a try ends 100 ticks after it began. | nothing yet |

`commands/talk_broken-1.21.4.txt` is a conversation about `/reload` with broken files: a broken recipe, loot table, predicate or item modifier leaves the reload successful, and only the broken entry is missing. `commands/talk_debug-*.txt` holds the answers of `/debug` and `debug function`: how many commands are counted, and that a trace returns no result to a function around it. Its times and trace names differ in every run. `commands/talk_quiet-*.txt` shows `sendCommandFeedback` off: results are stored as ever, successes are silent, and failures, `random roll` and chat still speak.
