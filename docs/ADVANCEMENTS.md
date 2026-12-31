# Auditing player progress

Use a debug build of `progress_tests` with both official server jar variables set.
Run it from the repository root. Set `CIRCUIT_ADVANCEMENT_REPORT` to a writable
file outside the source tree to keep the tab-separated report.

```sh
CIRCUIT_REQUIRE_JARS=1 CIRCUIT_TEST_FILTER='official advancement' \
CIRCUIT_ADVANCEMENT_REPORT="$CIRCUIT_WORK/advancements.tsv" \
nice -n 10 build/linux/x86_64/debug/progress_tests
```

[The audit](../tests/progress/advancement_audit.cpp) visits the advancement
resources returned by the server's pack loader, including the recipe tree.
Each row gives the version, advancement ID, criterion name and trigger ID.

* `known` means there is a reviewed Circuit event source in the test's table.
  `impossible` is deliberately manual. The `event` column describes the source.
* `conditions_understood` checks that the criterion survived compilation and
  that its index or the event interpreter accepts a constructed example.
  The probes use the loaded tags and component predicates. They exercise each
  branch of the alternatives in these two packs and check duplicate grants.
  A failure includes the diagnostic in `error`. The trigger cases can also
  be selected individually, e.g. `official advancement trigger killed_by_arrow`.
* `missing_facts` flags gaps found by inspecting the corresponding gameplay
  producers and the session's event construction. These annotations need
  review when a producer changes. A match with supplied facts does not prove
  that gameplay can supply them. An empty field does not certify parity.

Counts group by **distinct advancement per version**. Several criteria can
share a missing fact, and an advancement can have another route to completion.
The generated report carries no official program code and is not a fixture.

| Version | Advancements | In the recipe tree | Criteria matched | Triggers | Criteria with known missing facts |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1.21.4 | 1,481 | 1,359 | 3,231 | 52 | 0 |
| 1.21.8 | 1,520 | 1,396 | 3,310 | 53 | 0 |

The recipe counts include the manual root. Only the newer pack uses
`player_sheared_equipment`.

## What the events carry

The scenes `progress/event_facts` and `progress/interaction_items` of the
[probe toolkit](../tools/probe/README.md) log every event of these acts on both
releases ([fixtures](../tests/fixtures/probes/progress)). The
[creature cases](../tests/view/advancement_creature_cases.cpp) play the official
advancements by them.

* A use of an entity counts when it does something. Its item is the stack
  before the use. Taking a lead off and telling an own pet to sit or stand
  count with an empty hand, whatever it holds. The conditions see the creature
  after the use, so a piece of wolf armor is whole when the last scute goes in.
* A spyglass finds the nearest box in the line of sight up to 101.7 blocks
  away. Glass, leaves and every other block with a shape stand in its way.
* The victims of an arrow are those it killed. A survivor in between is not
  one. Each kill of the same bolt repeats the event with one victim more.
* Turtles, frogs and sniffers fire `bred_animals` when they court. The event
  has both parents and no child. Every breeding goes to the player who fed the
  parent that courts first, which follows from the numbers of the entities.
* Honey is safe with a lit campfire of either kind up to five blocks below. A
  block between them stops the smoke, except a carpet, water and the block
  right on the fire.
* Whoever kills the prey of an axolotl within 20 blocks of it gets 100 more
  ticks of Regeneration, up to 2400, and loses Mining Fatigue in the next
  tick. A stronger Regeneration stays and fires no event with the axolotl.
* The first stroke of a brush draws the loot of a suspicious block and tells its
  table. A pot fires `recipe_crafted` with its four ingredients.
* A captain is a raider with the exact banner, name included, on its head.

## Statistics

The [gameplay cases](../tests/progress/statistic_event_cases.cpp) exercise
one or more producers in every category. These are the paths to inspect
when comparing an action with a new recording.

| Category | Circuit events | Gameplay files |
| --- | --- | --- |
| `mined` | Successful survival harvest with an appropriate tool | `commands.cpp` |
| `crafted` | Take the output of the player grid, crafting table or furnace | `menus.cpp` |
| `used` | Tool and weapon use, shots, consumed stacks, map filling and banner pins | `commands.cpp`, `combat.cpp`, `cartography.cpp` and item handlers |
| `broken` | Tool, weapon, rod or armor expends its last durability point on a supported path | `commands.cpp`, `player.cpp`, `bow.cpp`, `crossbow.cpp`, `fishing.cpp` |
| `picked_up` | Quantity taken from an item entity | `commands.cpp` |
| `dropped` | Quantity in an intentional throw | `drops.cpp` |
| `killed` | Credited creature death by type | `statistics.hpp`, `cow_breeding.cpp`, `damage_command.cpp` |
| `killed_by` | Lethal hit with a known source type | `player.cpp` |
| `custom` | Clocks, damage, movement, mounts, interactions, trades, sleep, raids, deaths and other named actions | `statistics.hpp`, `player.cpp` and individual actions |

The [registry and persistence cases](../tests/progress/recorded_progress_cases.cpp)
check all 75 custom IDs on protocol 769 and 76 on 772, including explicit
zero values. The player stores resource names. Only the statistics reply
uses the version's numeric IDs. An unchanged second request has zero entries.

## Needs a recording

Run the following scenes separately on **both** official versions, with a fresh
player or cleared progress between comparisons. Keep the input sequence, the
player and target data before and after, the tick of each award, the player's
advancement file, recipe book and statistics, and the packets sent to the
player and a second observer.

A piglin that picks up thrown gold is still open: in the recorded scene the
player took the ingot back first.

### Client and rewards

The saved Anvil worlds cover dates, completion, recipe names, highlights and
some statistics. The command conversations cover selected advancement chat.
For full wire comparisons, record a fresh join, acquisition of a crafting table,
an iron helmet, a single food criterion and a completed challenge. Repeat with
`announceAdvancements` off. Open and close the root tab, revoke, reacquire,
die and rejoin. Capture tree additions, removals, progress, recipe additions,
notification flags, chat and the visible toasts. In a second run, use a
two-criterion pack advancement paying XP, one loot stack, a recipe and a
function incrementing a score. Complete both criteria in one tick with a
full inventory, repeat, restart, remove and restore the pack, then revoke
and complete again. Save the score, inventory and drops after each step.

### Statistics

For each scene request statistics before the action, twice after it and
again on relog. Save the JSON and the replies, with the corresponding
scoreboard objective active. The registry round-trip test covers all nine
categories and every custom ID. It checks serialization independently of
which actions increment them.

* Mine stone with a correct and an incorrect tool. Take one craft and a
  shift-click batch of sticks, a furnace batch, a stonecutting result and
  a smithing result. Drop one item and a stack, then pick up part and all
  of each. Compare full inventory and canceled clicks.
* Use the last empty map, a stack of two and a creative map. Pin, remove
  and miss a banner. Compare full inventory, offhand and out-of-range use.
  The existing survival save has one use each of an empty and filled map.
* Cast a rod, throw a trident, fire a bow and crossbow, mine with a pickaxe
  and shear a sheep. Repeat each on the final durability point and with
  Unbreaking. Include a shield block and an armor break.
* Breed cows and cats, catch a fish, trade, begin and win a raid. Compare
  melee, projectile and indirect deaths for a player and a pig, including
  absorption, resistance, a blocked hit and a totem rescue.
* On Normal difficulty, deal 5 generic damage to a player. On successive
  ticks summon a stationary pig two blocks ahead, kill it with 50 player
  attack damage, summon a second pig three blocks ahead and run
  `damage @s 100 minecraft:mob_attack by @e[type=pig,sort=furthest,limit=1]`.
  Save command replies, target UUIDs, health and `killed_by`. Repeat with
  25 ticks before the last command.
* Walk, sprint, crouch, swim, climb, fall, glide and ride in straight runs
  of ten blocks, then in sub-block steps. Include a happy ghast on 772.
  Record a jump, bed entry, interrupted sleep, death screen, respawn,
  pause and disconnect with exact tick counts.
