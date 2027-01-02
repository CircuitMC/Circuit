# Data packs

The [offline server](SERVER.md) can load an official jar and additional packs for gameplay, Anvil conversion and `--data-report`. Both fixture tools accept `--vanilla-jar` and repeated `--data-pack` options. The loader and compilers in `src/data` and `src/server` are tested by `data_tests` and `content_tests`.

Circuit ships no game data. An operator may give a server the official server jar of its version, whose built-in data pack then provides tags and the definitions of data-driven registries. Data-pack directories and archives may follow it.

## Configuration

| Key | Meaning |
| --- | --- |
| `vanilla-server-jar` | The official server jar of the server's version. Circuit refuses a jar whose SHA-1 is not the one the version bundle records (also listed in `compatibility/versions/`), or whose `version.json` names another version, protocol, save version or data pack format |
| `data-pack` | A data-pack directory or `.zip` archive; repeatable, lowest precedence first, after the built-in pack |

```bash
circuit-server --data-report --game-version java-1.21.8 --vanilla-jar /path/to/server.jar
```

`--data-report` loads the packs as a server would. It prints:
- each pack's digest and file count;
- the data fingerprint;
- tag and resource counts;
- what the server sends;
- where block tags disagree with the public registry data;
- how many loot tables and recipes the rules use, and why not the others.

`--import-anvil` and `--export-anvil` use the packs of the `--config` file.

## Inspecting a built-in experiment

For either supported version, `--data-report` can inspect any of `minecart_improvements`, `redstone_experiments` and `trade_rebalance` from the matching official jar. Repeat `--builtin-pack` for several. Their order is the order of the packs.

```bash
circuit-server --data-report --game-version java-1.21.4 --vanilla-jar /path/to/server.jar --builtin-pack trade_rebalance
```

The report loads vanilla first, then the named experiments, then any external packs in order. It checks each experiment's `pack.mcmeta` for the data pack format and the matching feature ID. An unknown name, a name given twice or a missing or mismatched jar fails the command.

The experiment's file count covers its JSON resources. Its SHA-256 also covers `pack.mcmeta`, so even the two experiments with only a feature declaration have distinct fingerprints. The trade experiment adds enchantment providers and tags and overrides loot tables.

A report is read-only. To select an experiment for a new world or an Anvil import, see [server settings](SERVER.md#built-in-experiments). The server requires an unmodified jar and also accepts external packs above the experiments. To check or record a fixture, use `--vanilla-jar` and one `--experiment <name>` for each pack of the recording.

## Loading

Circuit reads the bundled game jar under `META-INF/versions/` in memory. The default pack includes its `data/` JSON resources, excluding the nested experimental packs. Circuit also reads `assets/minecraft/lang/en_us.json` for item names used in anvil comparisons.

The added packs together may hold up to 262,144 other resource files and 256 MiB, besides 65,536 functions of 64 MiB, and separate limits for tags and structures, and `pack.mcmeta` in an archive may have up to 1 MiB. A function whose lines call a missing function still loads, and only those calls fail. A function with a line that is no command does not load, and a function tag that requires it is gone with it; an entry with `"required": false` leaves out that function alone. References between tags may be 512 deep, and 32 for dialogs and structures. Functions may call each other and themselves. A function has up to 65,536 commands, and all packs together 262,144. A pack beyond a limit is refused when it is loaded.

Other packs need a readable `pack.mcmeta`. Its `pack_format` or `supported_formats` range should include the target data pack format (81 for 1.21.8 and 61 for 1.21.4). As on the official servers, a pack of another format still loads, and the log names it. A pack whose `pack.mcmeta` cannot be read fails the start. On a reload it leaves the enabled packs, and the others stay.

### Overlays

For directories and ZIP archives, `overlays.entries` in `pack.mcmeta` can supply version-specific files.

```json
{
  "pack": {"pack_format": 61, "supported_formats": [61, 81], "description": "Two versions"},
  "overlays": {"entries": [
    {"formats": [61, 81], "directory": "common"},
    {"formats": 81, "directory": "newer"}
  ]}
}
```

A layer's `formats` may be one number, a pair of inclusive bounds or an object with `min_inclusive` and `max_inclusive`. Each `directory` names a single folder inside the pack. Use letters, digits, underscores, periods and hyphens. Circuit refuses path traversal and symlinks in active overlay directories.

For each path on 1.21.8 the example searches `newer/data/`, then `common/data/`, then `data/`. On 1.21.4 it skips `newer/`. Only the first file found contributes to the pack, even for tags. Tag merging and `replace` then apply across packs. The file count and directory digest reflect the selected JSON files. A ZIP digest covers the whole archive.

### Filtering earlier packs

A `filter.block` list in `pack.mcmeta` can hide resources from earlier packs, including vanilla and earlier packs' selected overlays. The filter leaves files in its own pack and in later packs visible. For example, this pack hides the block tag `example:ores` from earlier packs.

```json
{
  "pack": {"pack_format": 81, "description": "Hide an earlier tag"},
  "filter": {"block": [
    {"namespace": "^example$", "path": "^tags/block/ores\\.json$"}
  ]}
}
```

Each filtering pack tests the namespace and the path independently. A file is hidden when some namespace pattern matches and some path pattern matches, even if these patterns come from different entries. An omitted field matches every value, so mixing a namespace-only and a path-only rule in one pack can hide everything below it. An empty list hides nothing.

A path starts after `data/<namespace>/` and includes `.json`. Patterns search for substrings. Circuit supports ASCII letters and digits, `_`, `-`, `/`, the wildcard `.`, escaped punctuation, the anchors `^` and `$`, groups, alternatives and the quantifiers `?`, `*`, `+`, `{n}`, `{n,}` and `{n,m}`. Adding `?` to a quantifier changes nothing, since only a match matters.

- Character classes such as `[abc]`, `[a-z0-9_-]` and `[^/]` match one character. Range endpoints must be single characters. A leading or trailing hyphen is literal. Classes can be nested and intersected, as in `[a-z&&[^aeiou]]`.
- `\d`, `\w` and `\s` match an ASCII digit, word character (letter, digit or underscore) and whitespace, respectively. Uppercase `\D`, `\W` and `\S` match their complements. These escapes also work inside a class.
- Escapes include `\t`, `\r`, `\n`, `\f` and ASCII values written with two or four hex digits such as `\x2e` or `\u002e`. Double each backslash in JSON. For example, `"^tags/block/ores_\\d+\\.json$"` matches `tags/block/ores_17.json`.

Malformed ranges and unsupported Java syntax fail the load. Possessive quantifiers, lookarounds, inline flags and backreferences remain unsupported.

Circuit accepts up to 128 entries per pack and 256 bytes per pattern. A character class counts as one atom and a counted repetition writes its atom out as often. A pattern can have 4,096 steps. Each search costs (pattern steps) × (input bytes + 1) against a total budget of 67,108,864 for the stack. Exceeding a limit or filtering paths outside printable ASCII fails the load. A directory digest includes `pack.mcmeta` when its filter list is nonempty, even for a pack without JSON files.

### Resource and tag precedence

Precedence follows the target version:
- a later pack's file replaces an earlier one with the same path;
- tag files merge, unless a later one sets `"replace": true`.

Circuit checks the winning recipe, loot table, predicate or item modifier at startup and on reload. A malformed file leaves its id absent. For example, if the top pack's `data/demo/recipe/apple.json` is missing its ingredients, `demo:apple` disappears even if the base pack has a working recipe there. Repair the file to restore the override or remove it to expose the lower recipe. Other working files stay available. The pack fingerprint still covers the selected source files.

Each skipped file has a line in the server log and in `--data-report`, including the pack name, the path inside the directory or ZIP (including any overlay) and the reason. An unknown `minecraft` condition type makes the entry invalid. A valid loot function or condition that Circuit cannot implement can still prevent a load. The diagnostic names Circuit's limitation. A failed reload keeps the previous stack. The skip rule follows the reload recordings of [1.21.4](../tests/fixtures/commands/talk_broken-1.21.4.txt) and [1.21.8](../tests/fixtures/commands/talk_broken-1.21.8.txt). A malformed advancement and a function with an unknown command are left out in the same way. A function with a command that Circuit does not support yet fails the reload.

For example, malformed JSON in the winning `minecraft:blocks/white_wall_banner` file hides every lower file of that id. The wall block can then use the separate `minecraft:blocks/white_banner` table, including its nested rewards. A well-formed block table that names a missing table still owns its id. Circuit cannot run that program, so installing such an override fails on reload and leaves the previous packs active.

**Needs a recording on both versions.** Give the standing white banner a nested apple drop and the wall banner a bread drop. Override the wall table first with `{` and then with a well-formed reference to `t:absent`. For each, record startup, `/reload`, the enabled packs, `/loot give @s loot` for both ids and the drops from breaking each banner in survival. The binding check above is a Circuit restriction.

Tags are flattened: references to other tags resolve recursively. A tag of blocks, items, entity types, fluids, game events, points of interest or functions (and of cat variants on 1.21.4) is left out as a whole, with a note, when it contains:
- a cycle;
- a missing referenced tag;
- an unknown required entry.

Every tag that requires a missing one is left out too. A malformed file of these registries is skipped. This is what the official servers do at start and on a reload. The same faults in a tag of a registry that packs define, such as enchantments or structures, fail the load, as they stop an official server from starting.

Optional entries (`{"id": ..., "required": false}`) that do not exist are skipped.

Circuit numbers tags for blocks, items, entity types, fluids, game events, points of interest and the registries it synchronizes. Cat variants have static IDs in 1.21.4 and synchronized IDs in 1.21.8. Structure tags are resolved against the pack's structure registry. World preset tags are skipped.

## Configuration and registry IDs

By default, Circuit offers one known pack, `minecraft:core` for the selected release. A client receives registry entries by name only when its response contains exactly that one entry. The entries of added packs, dialogs included, always go with their data. An empty list, a different namespace, name or release, a duplicate entry or any extra pack selects the fallback with data. A malformed response or a second selection packet during configuration prevents admission.

When the operator supplies the matching verified official jar alone, Circuit prepares the complete definitions at data load, in the packet and entry order observed on the official servers. A client that selects the core pack receives entries by name. Other clients receive every entry with its definition. Both paths send the same tags and use the same entry IDs for play, including chunk biomes. The server refuses to load incomplete, reordered or unsupported core definitions.

| Version | Registries | Entries | Tags | Tag members |
| --- | ---: | ---: | ---: | ---: |
| 1.21.4 | 12 | 325 | 546 | 6,609 |
| 1.21.8 | 21 | 363 | 566 | 6,775 |

Circuit orders tag groups and names by key. Their order on the official servers can vary across restarts. Within each tag, the first occurrence of a member determines its position, including members expanded from a nested reference. This order is preserved when converting names to IDs.

The 1.21.8 `test_environment` and `test_instance` registries use only the built-in definitions that remain after pack filters and overrides. A definition must be byte-identical to its counterpart in the verified server jar. Extra names and changed JSON in these two registries fail the load because the client cannot reconstruct those definitions from its core pack. A filter can remove an entry.

On 1.21.8, packs can add or replace entries in `dialog`. If any definition is new or changed, Circuit sends the whole dialog registry with definitions even to clients that selected the core pack. A required reference to a missing dialog fails the load, and an optional reference in a tag is skipped.

With no data packs, a client selecting the core pack receives 11 or 17 named registries respectively and only the tags needed for that subset. With an external pack, the named path uses the configured registries and tags.

Without a verified official jar, a client that does not select the matching core pack receives definitions for overworld, plains and chat. On 1.21.8 it also receives any configured dialog definitions and their tags. This limited fallback has its own IDs and omits the other definitions and tags.

### Entries that packs add

Above the official jar, a pack can add enchantments, damage types, paintings, chat types, trim materials and patterns, banner patterns, jukebox songs, goat horns and wolf variants, and on 1.21.8 the other animal variants that the registry holds. A client that selects the core pack receives the definition of every entry that a pack adds or replaces, and the others by name. Any other client receives all definitions. The [recorded packets](../tests/fixtures/probes/packs/) cover both releases.

Circuit numbers added entries after the game's own, sorted by path and then by namespace. The official servers sort them in among the others, so the numbers differ and the names agree. A world [keeps the numbers](PERSISTENCE.md#entries-of-data-packs) when packs change.

An added entry takes effect on the next start. A `/reload` that would change these registries is refused.

- **Enchantments** work in `/enchant`, `/give`, loot tables and predicates. An effect component that Circuit cannot read has no effect, and the log names it.
  - Not implemented yet: what an enchantment does to ammunition, charge time, spread, the number of projectiles and their piercing, and the effects of an arrow when it appears or hits.
  - Effects each tick or after an attack can run functions, give potion effects, play sounds and show particles. Setting fire, wearing the item, explosions, changed blocks and summoned entities have no effect, and nothing happens at a change of place. Damage removed by chance (`remove_binomial`) stays, and an attack reduced to nothing neither pushes nor wears the weapon.
- **Damage types** work in `/damage`. The tags of a type decide whether it passes armor, counts as fire, ignores invulnerability and pushes its victim.
- **Paintings** hang from items, commands and saves. The `placeable` tag decides what the plain painting item chooses from. Sides may have 1 to 16 blocks.

### Experimental configuration for embedded listeners

The internal C++ entry point `load_experimental_server_data` prepares a listener with any of the three built-in experiments listed above. It requires the matching official jar. The result records the protocol, the experiment names and the pack fingerprint. A listener for another protocol rejects it. A report can inspect overlays independently. Neither a report nor an external pack with the same name activates a listener feature.

The listener offers `minecraft:core` followed by the experiments in their order, all at the selected release. Only a response matching the complete list in order selects the shared definitions. Empty, partial and reversed selections receive full definitions. Both responses have the standard registry IDs. In the feature flags packet, `minecraft:redstone_experiments` comes before `minecraft:vanilla`. The other two experiments follow vanilla. Only `trade_rebalance` changes the synchronized tags, adding 14 enchantment tags with 28 members on each release.

The server uses the same verified stack for the listener, gameplay data and saved identity. The listener checks all three gameplay flags against the prepared selection, even if an embedded host supplies replacement data with the same fingerprint. See [built-in experiments](SERVER.md#built-in-experiments) for the changes to minecarts, redstone dust and trade generation.

### Anvil metadata of experiments

The ordinary reader refuses an enabled built-in experiment, even when unsupported blocks may be substituted. Older ordinary levels without a pack list and worlds with ordinary external file packs remain readable. A repeated compound key in `level.dat` is an error.

The separate internal converter requires a matching, verified experimental server configuration without external packs. It checks the enabled pack order, disabled packs and enabled feature IDs against that selection. It reports the experiment name and the fingerprint of the local pack stack used for the conversion. The fingerprint comes from the selected jar. Anvil metadata itself does not authenticate a jar.

For the minecart experiment, a missing `minecartMaxSpeed` means 8. Both releases store the default as the string `"8"`. The converter preserves values from 1 to 1,000 and rejects malformed or out-of-range values even when block substitution is requested.

The server uses this converter for a selected experiment. A report alone cannot activate a server profile.

## Consumers

- **Tags for clients** let clients using the standard registry layout predict mining speeds from the same block tags as the server.
- **Enchantments:** with tags loaded, the enchantment registry is synchronized, because the client's enchantment definitions refer to item and enchantment tags. Item components with enchantments are then accepted, and enchantments convert to and from the Anvil save form.
  - Packs can add enchantments and replace vanilla ones. Packs that remove a vanilla one are refused. An effect of a pack enchantment that Circuit cannot act on is left out with a line in the log; the same effect in the official data refuses the packs.
  - `max_level` must be from 1 to 255, `weight` from 1 to 1,024 and `anvil_cost` at least 0. A pack with other numbers is refused. A `min_cost` or `max_cost` beyond 4,194,304 counts as that number, and a grindstone gives less than that many experience points at once.
  - Each enchantment's `slots` and its `minecraft:attributes` effects give players attribute modifiers in those slots; its `minecraft:damage_protection` effects (an added level-based value) protect them against the damage their requirements match, and its `minecraft:damage_immunity` effects keep it off; its `minecraft:damage` and `minecraft:knockback` effects (added values) add to their attacks; its `minecraft:item_damage` effects of every form change the wear that an attack costs, and its `minecraft:post_attack` effects of the entity effects `ignite`, `damage_entity` of the `thorns` damage type and `change_item_damage` (alone or in `all_of`, in order), from the attacker's, the damaging entity's (a melee attack's attacker) or the victim's enchantment onto either, act after an attack that hurt (fire aspect's fire; thorns' hurt and wear); its `minecraft:item_damage` effects of the form `remove_binomial` (a level-based chance) spare each point of a player's item's wear by that chance where their requirement holds (unbreaking), a requirement being `match_tool` with an item predicate on its `items` alone (an item, a list of items or an item tag the packs define) or such terms combined with `all_of`, `any_of` and `inverted`; its `minecraft:repair_with_xp` effects (value effects: `add`, `multiply`, `set` and `remove_binomial` of a level-based value, and `all_of` of them in order), each with such an item requirement or none, give the durability an experience orb's points repair on a player's item (mending: a factor 2), and an enchantment with any of them makes its item take part in the repair whatever their requirements; its `minecraft:prevent_armor_change` effect (binding) keeps a piece in its armor slot outside creative mode, and its `minecraft:prevent_equipment_drop` effect (vanishing) makes a stack in a player's inventory vanish at their death, both valueless (an object, its members unread) and acting wherever the item is, whatever the `slots`. A requirement may test the damage type against damage type tags (`damage_source_properties` with `tags`, and for attacks `is_direct`, alone), the type of the entity hurt (`this`), the attacker or the direct attacker (`entity_properties` with a `type` alone: an entity type, a list of them or an entity type tag), for post-attack effects a random chance (`random_chance` of a number, a constant or an `enchantment_level` value; Circuit draws from its own random), and combine such tests with `all_of`, `any_of` and `inverted`. A definition whose attribute effect names an attribute, operation, slot group or level-based value form Circuit does not know, or a modifier id outside the `minecraft` namespace, whose damage protection, damage or knockback effect is not an added value, whose post-attack effect of those types lacks its values or names another party, whose item damage effect has another form, whose repair effect has another type or lacks its value, whose `prevent_armor_change` or `prevent_equipment_drop` effect is not an object, or whose requirement has another form or names a tag no pack defines, refuses the packs. The damage type tags `bypasses_effects` and `bypasses_enchantments` give the damage no enchantment protects against. The `damage` and `knockback` effects of a pack's enchantment may also multiply, set or combine values. Its `tick` and `post_attack` effects run for the types `run_function`, `apply_mob_effect`, `damage_entity`, `summon_entity`, `replace_block`, `play_sound` and `spawn_particles`, alone or in `all_of`. The log names a part that does nothing, such as `explode` or `replace_disk`. Other post-attack effects of the official data (bane of arthropods' slowness, channeling, wind burst, `damage_entity` of other damage types, alone or among others; their requirements not read) and its other effects are not acted on yet.
  - Anvils use each enchantment's `anvil_cost`, `max_level`, `supported_items` and `exclusive_set`, and grindstones its `min_cost`; the item tags `*_tool_materials` and `repairs_*` give what repairs an item at an anvil.
  - Lecterns take the books of the item tag `lectern_books`.
  - Beacons count the blocks of the block tag `beacon_base_blocks` in their pyramids and take the items of the item tag `beacon_payment_items` as payments (without tags, the five blocks and five items minecraft.wiki names).
  - Enchanting tables offer the enchantments of the tag `in_enchanting_table`, in its order, by their `weight`, `max_level`, `min_cost`, `max_cost`, `primary_items` (else `supported_items`) and `exclusive_set`; the block tags `enchantment_power_provider` and `enchantment_power_transmitter` give the bookshelves that power them and the blocks that let the power through.
- **Block tools:** the `mineable/*` and `needs_*_tool` block tags give the effective tool and harvest tier of blocks without rules of their own. A block that needs a tool of another kind (a sword or shears) keeps that from the public data.
  - With the official packs, 44 blocks of 1.21.4 and 2 of 1.21.8 get another tool or tier than the public data gave. Most are plants, which the official tags put in `mineable/axe`; the crafter needs a stone pickaxe.
- **Block loot.** The live rules consult `data/<namespace>/loot_table/blocks/` for modeled blocks as well as registry states. A wall torch, sign, hanging sign, banner or head uses the standing block's table unless it has a table of its own. The block compiler in `gameplay/loot.hpp` supports
  - constant, uniform and binomial rolls, with bonus rolls scaled by luck;
  - weighted item and empty entries with optional quality, alternatives, groups and sequences;
  - the conditions `survives_explosion`, `block_state_property`, `match_tool` (items, item tags and enchantment levels), `random_chance`, `table_bonus` (a chance for each enchantment level), `location_check` (the block at an offset, as the other half of a tall plant), `entity_properties` of the block's breaker without a predicate (a player, or an explosion's primed TNT, broke it: snow and chorus flowers), `any_of`, `all_of` and `inverted`;
  - the functions `set_count` with constant, uniform and binomial numbers, `limit_count`, `explosion_decay`, and `apply_bonus` with the `ore_drops`, `uniform_bonus_count` and `binomial_with_bonus_count` formulas.

  A pool checks its conditions before evaluating rolls. Each roll expands the eligible entries in declaration order. The effective weight is `floor(weight + quality * luck)`. Only positive weights participate. One candidate wins without a draw. Several candidates share one bounded integer draw. Functions run on a selected stack in entry, pool and table order. With explosion decay enabled, `survives_explosion` tests once when reached and `explosion_decay` tests each unit.

  A named table draws from its saved Xoroshiro128++ sequence. Checkpoints and Anvil worlds keep these sequences. Unnamed tables draw from the level. An unresolved roll publishes no stacks or draws. A break can emit at most 4,096 stacks and each block pool can roll at most 1,024 times.

  To survey the official resources, run the debug `content_tests` with the two official jars configured. Set `CIRCUIT_TEST_FILTER='official loot inventory'`, `CIRCUIT_REQUIRE_JARS=1` and `CIRCUIT_LOOT_REPORT` to an output path. The test writes one tab-separated row per release and resource, including features and a reason. The totals count each feature once per table. A complete table compiled and ran in the sampled contexts. Partial includes special event rules, missing context and failed rolls. A refused table has no usable program. The survey measures coverage. Official observations are tracked separately in the compatibility ledger.

  The survey counts each resource once, including modeled blocks. The loader counts wall aliases separately. The earlier counts come from the Loot inventory commit. The live counts use the same two releases and sample contexts.

  | Release | Survey | Complete | Partial | Refused | Total |
  | --- | --- | ---: | ---: | ---: | ---: |
  | 1.21.4 | Before | 917 | 318 | 2 | 1,237 |
  | 1.21.4 | Live | 1,186 | 51 | 0 | 1,237 |
  | 1.21.8 | Before | 925 | 319 | 2 | 1,246 |
  | 1.21.8 | Live | 1,195 | 51 | 0 | 1,246 |

  Of 49 tables using `copy_components` per release, 46 use a reward program on block drops. This includes all 17 shulker boxes. Their slots travel in the container component. Other container slots spill on removal. The program applies the table's include and exclude lists before the old block entity goes away. The 16 banners, enchanting table and player head remain partial pending recordings of named and patterned items or profiles. Both bee blocks still use a special break rule for occupants and honey level. The decorated pot uses one for its dynamic sherds.

  The other 30 partial resources per release cover four special deaths (player, armor stand, dragon and endermite), 18 creature gifts or products, five trial spawner tables and three exploration maps requiring a world search. A successful sample does not establish parity for every branch or caller. See [loot recordings still needed](../tests/fixtures/loot/README.md#needs-a-recording), including the effect of player luck on block breaks. A live break currently supplies zero luck.

- **Other loot and item modifiers:** the tables that commands, containers, fishing, archaeology and similar rules roll accept the 40 functions of 1.21.4 and 1.21.8, the 19 conditions and the six number providers. A roll fails as a whole, without giving anything, when it needs something Circuit cannot supply. These cases remain:
  - command storage and raw block entity or entity data for `storage` numbers and `copy_custom_data` when a caller supplies no data query;
  - scores outside loot grants, advancement rewards and creature deaths;
  - a component predicate other than `damage`, `enchantments`, `stored_enchantments`, `potion_contents`, `custom_data`, `jukebox_playable` and `trim`.

  Live creature deaths roll the loaded entity table, keeping player credit separate from the attacker's Looting level. A sweep or group kill carries pending draws by sequence name within each dimension. Gear, cargo and experience remain separate. Shearing, piglin barter, sniffer digging and chicken laying use the loaded reward tables too. Nested tables draw from their parent's stream. The standalone rules retain the species pools for worlds without the tables.
- **Recipes:** every recipe is checked against the target version's format (minecraft.wiki "Recipe") and item registry:
  - crafting (shaped, shapeless, transmute and the special types);
  - smelting, blasting, smoking and campfire cooking;
  - stonecutting;
  - smithing.

  As in the target version, a recipe that fails is skipped; the report lists why. A `category`, `count`, `experience` or `cookingtime` that is none counts as absent. A smithing recipe without a base (valid on 1.21.4) and one with a trim pattern written inside it (valid on 1.21.8) load but make nothing. Transmute results are item ids in 1.21.4 and stack templates in 1.21.8, and 1.21.8 trims name their pattern. All 1,407 recipes of 1.21.8 and 1,370 of 1.21.4 are valid. The shaped, shapeless and transmute recipes are used by the player's 2x2 crafting grid (see [simulation](SIMULATION.md)): 1,000 in 1.21.8 and 964 in 1.21.4, the 16 suspicious stews included. The twelve special recipes are made too (repairing, armor dye, banner copying, shield decoration, firework stars, firework rockets, star fades, book and map cloning, map extending, tipped arrows and decorated pots). Components of a result go onto what it makes, in every kind of recipe. A smithed or transmuted item keeps its own damage and components under them.

An advancement whose title, description or icon carries text or a name that clients cannot read is skipped, and so is a recipe that names a malformed tag in the recipe book.

Both consumers were compared with the official servers of both versions. In a 48-step crafting scenario the windows were identical. Of 23 blocks broken with various tools, the 19 whose tables are deterministic dropped the same items. Three recorded traces break grasses, ferns, dead bushes, sweet berry bushes, wheat and other plants with random loot, and two more have a player break ores, amethyst clusters, glowstone, melons, sea lanterns, every kind of leaves, gravel and gilded blackstone with tools of fortune 0 to 3, silk touch, shears or a bare hand: with the official packs, every drop and every draw matches both versions, and the sequences the official servers saved equal Circuit's. The observations are kept as test fixtures in `tests/fixtures/crafting/` and `tests/fixtures/loot/`; `content_tests` replays them when the official jars are given (`CIRCUIT_VANILLA_JAR_1_21_8`, `CIRCUIT_VANILLA_JAR_1_21_4`).

## The world's data

The rules read the loaded data, so a world records the fingerprint of the data its log was written with:
- **A log to replay:** a server with other data refuses to open the world, and names both fingerprints.
- **No log:** the data may change, and the world takes the new fingerprint.

Without data packs the fingerprint is `none`.

### What the generator keeps

On both Java releases the dimension and world generation registries are fixed when the world opens. The documented reload reads recipes, loot tables, advancements, predicates, item modifiers, functions and tags again.

Circuit takes the dimension definitions and types, world presets, noise settings, noise and density functions, biome sources and parameters, biomes, carvers, configured and placed features, structure sets, structures, template pools, processors and templates from the opening stack. The bundle supplies the supported dimension shapes. The verified biome reports and the origin of built-in noise settings also matter. Circuit checks the effective files byte for byte after filters and overrides. A hidden change matters only when a later selection exposes it.

Some tags are inputs to generation. Examples include block tags for carvers, ores and feature predicates, `replaceable_by_trees`, `features_cannot_replace`, the ordered coral lists and biome tags used to select structures. The compiler records its actual lookups, including absent tags. A change to a nested tag matters if it changes a result, including order where the generator chooses by index. Other tags can change, including block and biome tags used only in play.

**Needs a recording on both versions.** The general tag reload rule does not settle a feature's use of a previously compiled tag. On a fixed seed, replace a block tag used by both a placed feature's block predicate and `execute if block`. Compare the command, `place feature`, and a fresh column against a control with the old tag and one opened with the new tag. Repeat with a biome tag selecting a structure, checking `execute if biome` and a start on each side of the reload. Include a start whose neighbouring piece is still pending. Until then Circuit refuses a changed generator input. A restart must be able to reproduce every omitted column from the selected stack.

### A change while the server runs

In a v15 world, including `player-rules=survival`, a level 2 operator can use `/reload` to read the selected files again. A helper reads and compiles one selection at a time. Play continues on the installed data. Circuit checks the saved items, builds a replacement engine from the last completed tick and prepares the client updates before switching. A failed check leaves the previous definitions in use. A storage failure during checkpoint publication is fatal, as for other saves. Built-in experiments stay as they were chosen for the world.

The simulation keeps the same terrain across all three dimensions. A column finishes on the generation program it started with. Pending starts, their references, residents and queued block and fluid turns travel with the world state. A compact flat structure source is bound again to the new fingerprint. A restart resolves the saved selection before reconstructing omitted columns.

The server retains command storage and scheduled calls. The calls resolve against the new functions. A nonempty `#minecraft:load` is due on the next turn through the scheduler. The functions of `#minecraft:load` also run when the server starts, and those of `#minecraft:tick` in every tick that is not frozen. They run first in the tick, each as a call of its own from the corner of the spawn block, and see the game time of the last tick. A tag with a missing function, or with one that does not load, runs nothing. Scheduled functions follow after the clock has stepped. Recorded on both official servers by `tools/probe/topics/commands/tick_tags`. Recipe and advancement progress follows names across the change. The server refuses a change while a selected recipe or loom pattern still depends on an old list position, or if synchronized registry IDs would change.

A save can run while the helper reads the files. Before preparing client updates, the server finishes the outstanding save, log sync and generation checks with the installed packs. Identical data with no load functions needs no new save. A second request while one is pending gets a busy reply. Shutdown discards an unapplied selection.

The log starts a new segment at the change. Both the checkpoint and its fallback use the new fingerprint before any more ticks run. Writing and verifying the two generations can delay the next tick on slow storage. A selection different from the launch order is stored as external pack names in `packs-data-<fingerprint>.txt` next to the manifest. Keep the configured paths and these lists with the world. The list does not contain the pack files. Keep a copy of the previous files while a change is pending. Generated worlds and worlds with input to replay require the files matching the saved fingerprint on restart.
