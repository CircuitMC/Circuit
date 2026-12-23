# Running an offline server

Circuit can run a local, single-threaded simulation for Java Edition 1.21.4 or 1.21.8. Each process serves one version. Offline login accepts unverified identities. Keep the server on loopback or an isolated test network.

## Start and stop

Follow the [build instructions](DEVELOPMENT.md#build) from the repository root. For a first run, choose a new directory for your test world.

```bash
server="$PWD/build/linux/x86_64/debug/circuit-server"
"$server" --serve --offline --game-version java-1.21.8 --world "$PWD/worlds/trial"
```

The startup line prints the bound address, port and recovered tick. The default address is `127.0.0.1` and the default port is `25565`. Pass `--port 0` to choose an available port. Ctrl+C or SIGTERM stops the listeners, drains any remaining disconnects and saves the world. Run the same command again to reopen it. Without a world directory the simulation lives in memory until shutdown.

Use `--game-version java-1.21.4` and a separate world directory for 1.21.4. Circuit rejects a world with a different bundle, rule set or persistent entity namespace.

## Local console

`--serve --console` reads commands from standard input. A terminal or pipe works. This option is independent of the network setting `allow-local-commands`. The default server leaves standard input alone.

| Command | Effect |
| --- | --- |
| `seed` | Print the active world seed. |
| `scoreboard` | Read or manage [dummy objectives and scores](#scoreboards) with `player-rules=v15`. |
| `tick query` | Print the current tick and admitted player count. After a clock control, also show state, pending advances, target rate, sample count and elapsed work in milliseconds. |
| `time query gametime` | Print the simulation tick modulo 2,147,483,647. |
| `tick freeze`, `tick unfreeze` | Pause or resume simulation and cancel pending steps or sprints. |
| `tick step [duration]`, `tick step stop` | While frozen, advance one tick or the requested count at the configured rate. A second request replaces the remaining count. Stop cancels the remainder. |
| `tick sprint duration`, `tick sprint stop` | Run without pacing, then return to the state at the start of the request. Stop ends the sprint early. The command tick adds one advance, so `tick sprint 39t` advances 40 ticks. |
| `tick rate number` | Set a target of 1 to 10,000 ticks per second. The initial value is 20. |
| `save-all`, `save-all flush` | Write a synchronous checkpoint for a persistent world and report the saved tick. An open tick delays the save until it completes. A server running without a world directory reports that saving is unavailable. |
| `stop` | Close the listeners, drain outstanding session input and perform the normal shutdown save. |

Durations accept positive decimal numbers in ticks (no suffix or `t`), seconds (`s`, 20 ticks) or days (`d`, 24,000 ticks). Scaling uses single precision. The result rounds to the nearest tick, with ties upward. Counts below one are rejected and large counts saturate at 2,147,483,647. Rate changes affect pacing only. Explicit steps and sprints also run on an otherwise idle server. A completion message follows the final advance, scheduled save and publication. Wait for it before issuing a dependent command.

The timing sample covers simulation-thread work from input processing through output submission. Queries summarize up to 100 completed advances using the mean and nearest-rank P50, P95 and P99. Sprint completion reports the mean over that sprint. These measurements exclude pacing and client delivery time.

Freeze and rate controls are local to the running process. On joining or respawning in the same world, clients receive the target rate, freeze state and remaining step count. A sprint temporarily clears the freeze flag and restores it on completion or cancellation. Clients receive the new state after a successful clock command.

Networking continues during a freeze. Under the [persistent player rules](#persistent-player-trial), a player can milk or feed a supported animal in the overworld without stepping the clock. The server applies the pending actions in order if they include an animal interaction and contain only supported animal uses, movement, sneaking or player resumption. It sends the player the resulting changes to visible inventory slots once per group. Other players see the final equipment when the tick completes.

Under `player-rules=v15`, [scoreboard writes](#scoreboards) can also open or join a frozen group. Any other queued world command, including a container click, holds the whole pending group and all later actions until the next advance. Earlier groups stay committed. A large backlog pauses input consumption until a step or resume, so clients can time out.

A save normally writes the last completed tick. Once an interaction has opened the next tick, the console reports that the save is deferred. Use `tick step` or `tick unfreeze` to finish that tick and wait for the saved tick number. Persistent worlds log each committed group before sending the inventory updates. Shutdown drains pending commands and disconnects and can advance the clock.

Before the next batch of player input, the console can process up to 16 clock commands from one buffered read. Other commands have their own turn. Commands may start with a slash. Send one line per command, with at most 4,096 bytes before the newline. An oversized line is discarded in full. At end of input the server reads any final unterminated line once and detaches the console. The server keeps running until a stop request.

## Scoreboards

With `player-rules=v15`, the attached [console](#local-console) can manage a world scoreboard on both game versions. Players need `allow-local-commands=true` on a private offline loopback server. Enabling the console grants no player permissions. Players can see displayed scores regardless of command access.

For example, run these commands on the console or prefix each command with `/` in the game.

```text
scoreboard objectives add wins dummy {"text":"Wins"}
scoreboard objectives setdisplay sidebar wins
scoreboard players set Alice wins 3
scoreboard players add Alice wins 1
scoreboard players get Alice wins
```

The query reports 4. Clear the sidebar with `scoreboard objectives setdisplay sidebar`. To delete the objective and its scores, use `scoreboard objectives remove wins`.

Only `dummy` objectives are supported. Use `objectives list` to see their names or `objectives modify wins rendertype hearts` to change rendering. A display name for `add` or `modify … displayname` can be a JSON string or an object containing only a string field named `text`. The `players` branch supports `list`, `get`, `set`, `add`, `remove`, `reset` and `operation`. Use a literal score holder or an online player name. No teams, wildcard targets or automatic criteria are available. Command suggestions cover only a subset of this syntax.

Use a single player selector such as `@s` or `@a[name=Bob,limit=1]` to read a score. For `set`, `add`, `remove`, `reset` and most operations, you can target up to 4,096 connected players with `@a` or a filtered group such as `@a[gamemode=survival]`. The attached console can select players by name and mode but has no position or self. Division and remainder require one target and one source.

With the current scoreboard enabled, `@a[scores={wins=1..3,loss=..0}]` selects players who have both records and meet both inclusive tests. A missing score fails a test even when the range includes zero. Use one nonempty score map per selector, and each objective only once. A selector in a function sees earlier score writes in that call. Wait for pending score changes from other commands to be published before using a score filter.

Other operations can use a group on either side. For example, `scoreboard players operation Total wins += @a wins` adds each online player's score to the total. The product of the two group sizes must not exceed 4,096. For each target, the server applies each source in selector order. If names overlap, later pairs read the results of earlier writes. The reply sums each target's final value with signed 32-bit wraparound.

Group writes run in selector order and produce one reply after all targets commit. A selector with no match, insufficient queue space or insufficient space for the new scores rejects the entire request. Near the score limit, wait for earlier writes to commit before retrying.

A scoreboard command can contain up to 1,024 bytes. The world holds up to 128 objectives and 65,536 scores. A list reply may abbreviate a long result and retains the full count. Missing scores read by an arithmetic operation start at zero. Division or remainder by zero fails but newly created entries persist.

While frozen, the server can commit scoreboard changes in the same groups as supported animal interactions. A query waits behind earlier scoreboard writes. A different pending action such as a container click holds the group until the next tick. Committed groups survive a restart. Native worlds retain the board across saves. Anvil conversion does not support transferring a nonempty scoreboard.

### Conditions in local commands and functions

With local commands and v15 enabled, a player can test the contents of personal slots. For example, `/execute as @a if items entity @s hotbar.* minecraft:stick[count=4] run scoreboard players add @s wins 1` adds one win per player carrying a stack of exactly four sticks in their hotbar. Use `unless` to require no match. A single terminal test counts matching items across all selected players. A selector that finds no players cannot pass either condition. Use `execute as @a` to test each player separately and receive counts for successful branches.

Use a hotbar, inventory, armor, hand or ender chest slot, or `hotbar.*`, `inventory.*`, `weapon.*`, `armor.*` or `enderchest.*`. The range `container.*` covers the hotbar and main inventory. Slots `container.36` through `container.53` and `armor.body` are empty on players. Filters support the identifiers, tags, `*`, exact stack counts and component tests used by `/clear`. The server checks a published inventory and refuses an unresolved write, unknown tag or open container before admitting any branch. A chain can check at most 131,072 roster entries, slots and pending inventory operations in total. Non-player entities are unavailable.

Use `execute if items block 11 -60 6 container.* apple` to count apples in a loaded container. A paired chest counts only the addressed half. The aliases `hotbar.*` and `inventory.*` cover slots 0–8 and 9–35 respectively. Slots outside the block's inventory contribute nothing. A missing container, an unloaded column or a pending block change is an error even with `unless`. Local coordinates, item tags, stack counts and nested functions use the same conditions.

Use `execute if score` or `execute unless score` with the same names and objectives. For example, with the `wins` objective above, a player can run the following commands.

```text
/execute if score @s wins matches 3..
/execute if score @s wins > Bob wins run scoreboard players add @s wins 1
```

Ranges include both ends. You can use a single integer, a range such as `-3..4`, or a range with one endpoint such as `..0`. Score comparisons accept `=`, `<`, `<=`, `>` and `>=`. A missing score fails the test without creating a record. An unknown objective is an error, including under `unless`.

In a configured data pack, save this example as `data/demo/function/award.mcfunction`. Call it as a player with `/function demo:award`. Function files use one command per line without leading slashes.

```text
scoreboard players add @s wins 1
execute if score @s wins matches 5 run setblock ~ ~1 ~ stone
```

An authorized player on v15 can use `execute if entity` and `execute unless entity` to check for online players. The `as` modifier changes who `@s` identifies. The `at` modifier changes the origin for relative block coordinates and distances. Neither changes who receives feedback or grants another player's permissions.

```text
/execute if entity @a[name=Bob] run scoreboard players add @s wins 1
/execute as Bob at @s run setblock ~ ~1 ~ glass
```

With v15, use `execute positioned 8 -60 6` for the center of a block at foot height or `execute positioned ~.5 ~ ~` for a half-block offset. Horizontal integers are centered. Decimal coordinates are exact. `align xz` rounds both horizontal axes down, including negative coordinates. Specify any nonempty combination of `x`, `y` and `z` without repetition.

Use `execute positioned as Bob` to borrow Bob's coordinates while keeping the current actor and dimension. `at Bob` also changes the dimension. `in the_nether` and `in overworld` scale horizontal coordinates when crossing the Nether boundary. For example, `execute in the_nether positioned -1 63 1 in overworld run setblock ~ ~ ~ glass` targets (−4, 63, 12). Insert `align xz` before `in overworld` to target (−8, 63, 8).

With v15, use `rotated <yaw> <pitch>` (absolute angles or relative offsets) or `rotated as Bob` to change direction. `at Bob` also copies his rotation. Use `facing <x> <y> <z>` or `facing entity Bob eyes` to turn toward a point. A player selector in either rotation source or facing target runs one branch per selected player.

Positions after `positioned` and `facing` accept three local axes in left, up and forward order. For example, `execute anchored eyes positioned ^ ^ ^3 run setblock ~ ~ ~ glass` places glass three blocks ahead at eye level when looking horizontally. Choose `eyes` or `feet` for the source anchor or facing target. Explicit `positioned` coordinates reset the anchor to feet. `positioned as` keeps it. The same local axes work for `if block`, `if loaded`, their `unless` forms, and the block positions in `setblock`, `fill` and `place template`. Use three local coordinates together. Each corner of a fill has its own coordinate triple. Positions round down after applying the rotation and anchor. For example, `execute rotated 90 0 run setblock ^ ^1 ^3 glass` places glass one block up and three blocks west.

A valid empty selector skips its branch. An unknown literal name, invalid selector or pending location needed by the command causes an error. Non-player targets are unavailable. Within a function, each line inherits the calling context. A line's changes to the actor and origin do not affect its siblings.

Use `execute as @a at @s run setblock ~ ~1 ~ glass` to place glass one block above each player. The server evaluates each modifier for the whole group before planning the actions. For example, `as @a at @a` creates one branch per ordered pair, including a player's own location. A terminal test succeeds if any surviving branch passes it. A command that runs in multiple branches reports a summary to the original caller. Individual outcomes can still differ at execution.

Circuit limits each expanded group to the smaller of `maxCommandForkCount` and 4,096. The whole invocation shares the existing command chain, score and block limits. Additional branches consume command steps and the server permits at most 131,072 modifier evaluations per invocation. The server rejects the entire plan if any limit is exceeded.

Both sides of a score test accept a single player selector. An empty selector is an error, even under `unless`. A position-dependent selector requires a settled origin and confirmed target positions. Absolute coordinates can supply a new origin even during a pending move. Name and game mode filters work in either context.

Functions and tags resolve targets when called. Each call may enqueue at most 4,096 score writes across its entire nested chain. A selector failure or an exceeded limit rejects the whole plan before any writes enter the queue. For example, use `execute if score @s wins matches 5 run scoreboard players add @a wins 1` to award every connected player one point.

The condition sees the new value in this call, including changes in nested functions and explicit function tags. If an earlier call has pending score writes, wait for their publication before testing scores in another call. A function can change scores and test them through `execute`. Use `execute run scoreboard players get @s wins` to read a score with ordinary ordered feedback. A function may also call `scoreboard players get`, `scoreboard players list` or `scoreboard objectives list`. Nested reads use the same in-call state as conditions. Only the function summary is shown. A missing record does not create a score or stop the next instruction. Reads never enter the world log.

A queue confirmation counts admitted changes. Individual operations may still fail during execution. If the call cannot be planned or the whole group cannot fit, the server queues none of it.

## What to expect

By default, new overworld columns have one stone layer. For a layered surface, configure a [flat overworld](#layered-flat-overworld). Protocol clients can join, confirm their initial position, receive chunks and light, see nearby entities, use basic inventory actions and place or break supported blocks. Local tests with two simultaneous connections cover block updates, prediction acknowledgements and restart with saved changes on both versions.

Under the [persistent player rules](#persistent-player-trial), a position report that runs into a block or too far is answered with one teleport to the last accepted position. Later reports, including those that arrived together with it, are ignored until the client confirms that teleport.

Under the [persistent player rules](#persistent-player-trial), when a player tries to use an item on a block, the server confirms the states of the clicked block and its neighbor on the selected face in columns the player already sees. Other players receive the usual shared updates. When the clock is frozen, the server can acknowledge the input before the next step applies the action and sends the corrections.

The default rules check basic movement distance and world boundaries. Players keep their inventory across a saved restart and return to the world spawn on each login. The default mode is survival. Set `game-mode=creative` in a configuration file for creative inventory actions. Players can use their inventory, recipe book and workstations. Full survival gameplay remains under development.

The server list shows the configured player limit and the number of admitted players. The count updates after processing each batch of input and player updates. Pending logins, status queries and refused connections do not occupy player slots.

By default, the server list also shows a shuffled sample of up to 12 players. Only players who allow server listings on their current connection share their name and UUID. Everyone else in the sample appears as `Anonymous Player` with a zero UUID. If the server is empty or `hide-online-players=true`, the response omits the sample and still includes the player count.

A join or departure refreshes the sample at the end of the batch. Otherwise the server refreshes it about every five seconds. If you turn off listings in the client, your previous entry can remain visible until the next refresh.

The server limits what one connection can ask of it. Item data in creative actions may be up to 1 MiB per stack and nest up to a fixed depth, and very large or complex item data is accepted at a limited rate that all connections share. Beyond these limits the change is refused and the client's inventory is corrected. A broken shulker box keeps its contents at any size, unless they are nested too deeply for an item; then they drop beside the empty box. Items with large data reach the owner's inventory over several ticks. Other players see worn or dropped items with more than 64 KiB of data without that data. If too many actions are waiting for the next tick, for example during a long freeze, the server ignores further ones or closes the connection that sent them. A connection that reads too slowly, or that would need a packet larger than the protocol allows, is closed as well.

When the published count reaches the limit, the server sends a translated full-server message during login, before negotiating compression. This applies even when reconnecting with the same name. If multiple players finish joining together, the simulation checks capacity again before admitting each player.

To test locally, enable `allow-local-commands=true` in a private offline configuration. Anyone who can reach that listener may use `/tp <x> <y> <z>`, `/tp @s <x> <y> <z> <yaw> <pitch>`, `/gamemode creative`, `/gamemode survival`, `/difficulty <name>` and `/gamerule <name> [value]`. To target another connected player, supply their name after `/tp` or after the mode in `/gamemode`. With player rules enabled, `/gamemode spectator` lets the player observe other players and inspect chests. `/recipe give` and `/recipe take` require the recipe book from the configured data packs. `/time` and `/weather` change the world for everyone, as do difficulty and rule changes. Keep this option disabled when forwarding connections.

With player rules and local commands enabled, `/tp`, `/teleport` and `/rotate` accept a single player on the same level. Use a player name, `@s` for yourself, `@p` for the nearest player or `@a[limit=1]`. Direct names ignore ASCII letter case. When names differ only by case, the earliest connected player wins. The selector `name` filter is case-sensitive. A selector can filter by `name`, `gamemode` or three-dimensional `distance`. Use `!` with a name or mode to exclude a value. For example, `@p[name=!Alice,distance=2..8]` selects the nearest player other than Alice within the inclusive range. Repeat a name or mode filter only for multiple exclusions. Use every other filter at most once and omit spaces inside brackets. The modes are survival, creative and spectator.

With local commands and player rules enabled, `/clear` empties your personal inventory, armor and hands. Use `/clear @a minecraft:stick 2` to remove up to two sticks **per player**, or `/clear @s * 0` to count all items without removing them. A filter may be an item ID, `*` or a loaded item tag such as `#minecraft:planks`. Append `[count=2]` to match only stacks of exactly two. Open containers are unsupported. Empty the crafting grid and cursor first. If a previous change is still pending, the entire command fails before changing anyone.

On a live v15 server with local commands disabled, offline players receive an unknown command response for supported operator roots such as `/clear` and `/function`. The server does not resolve their targets or run their functions.

In v15 the same filter works with `/clear` and `execute if items` or `execute unless items`, including conditions in functions. For example, `/clear @s stick[custom_data={stamp:9}] 0` counts sticks with exactly that custom data. Use `custom_data~{stamp:9}` to allow additional fields, or `execute if items block 11 -60 6 container.* *[!custom_data] run setblock 1 2 3 stone` to test for an unmarked stack. Filter by component presence, exact value or negation for `custom_data`, `damage`, `potion_contents`, `suspicious_stew_effects`, `enchantments`, `unbreakable`, `intangible_projectile`, `trim`, `dyed_color`, `banner_patterns`, `base_color`, `instrument`, `use_cooldown`, `container`, `bundle_contents`, `charged_projectiles` and `use_remainder`. Exact values use the version's item argument syntax. Combine up to 16 comma-separated conditions, all of which must match. An exact stack count counts as one condition. A partial match accepts nested compounds and scalar values, excluding lists and arrays. Alternatives, ranges and other component types are unsupported.

With local commands and player rules enabled, use `/item replace entity Bob hotbar.0 with minecraft:stick 3` or `/item replace entity @a weapon.offhand from entity Bob hotbar.0`. Target online players by name or player selector. Slots include `hotbar.0` to `hotbar.8`, `inventory.0` to `inventory.26`, `container.0` to `container.35`, both hands and the four armor slots. Use `air` to empty a slot. The count defaults to one and cannot exceed the item's stack limit. Player copies read one player's committed stack. The source may also be `enderchest.0` to `enderchest.26`. Close any open container first. Earlier rule sets accept plain items only. Loot modifiers, cursor and ender chest writes, and non-player entity targets are unsupported.

With v15, use `/item replace entity @a hotbar.1 from block 11 -60 6 container.0` to copy one slot from a loaded container to every online player. The source retains its stack. Copying an empty slot clears the destination. An index outside the addressed block's inventory fails. A double chest uses the selected half and accepts slots 0–26. Local and relative coordinates work here too.

In v15 you can write to loaded chests and barrels with `/item replace block 11 -60 6 container.0 with apple 4`. Use `with air` to empty the slot, `from entity Bob hotbar.2` to copy from a player or `from block 12 -60 6 container.3` to copy from another block. A write replaces the old stack. The command reads settled data and can refuse a request while earlier changes await a tick. Other block types cannot be destinations.

Use `/data get entity Bob Inventory` to inspect one online player's published inventory with v15 and local commands. Include an explicit path. For example, `/data get entity @s Inventory[{Slot:0b}].count` reads the first hotbar slot. You can also read `EnderItems`, `SelectedItem` or `SelectedItemSlot`. The selected item is absent when the main hand is empty. On 1.21.4, armor occupies slots 100–103 and the off hand occupies slot −106 in the saved inventory. On 1.21.8, use `equipment` for the armor and off hand. You can address `equipment.feet`, `equipment.legs`, `equipment.chest`, `equipment.head` or `equipment.offhand` individually. The compound is absent when all five slots are empty. Both players must use the local offline session. Close the target's container menu and wait for any changes to commit. Whole player records and non-player targets are unavailable.

A query can follow nested item lists. For instance, `/data get entity Bob SelectedItem.components."minecraft:container"[0].item.count` reads the first stored child's count. Supported item fields retain fractional values and typed arrays. Queries that exceed the reply budget fail without returning a partial list.

After the target's movement and pending commands settle, you can also inspect `Pos`, `Rotation`, `Dimension`, `playerGameType`, `OnGround`, `PortalCooldown` and `seenCredits`. For example, `/data get entity Bob Pos[1]` reads the Y coordinate. Use `FallDistance` on 1.21.4 and `fall_distance` on 1.21.8. Other supported fields include `Health`, `AbsorptionAmount`, `Air`, `Fire`, `SleepTimer`, `foodLevel`, `foodSaturationLevel`, `foodExhaustionLevel`, `foodTickTimer`, `XpLevel`, `XpTotal` and `XpP`. The last is the fraction of the next level already earned. A scale multiplies a numeric value before rounding down.

`LastDeathLocation` records the most recent death, including its dimension and block position. For example, `/data get entity Bob LastDeathLocation.pos[1]` reads the Y coordinate. The path is missing before the first death. A personal spawn point uses `SpawnX`, `SpawnY`, `SpawnZ`, `SpawnDimension`, `SpawnForced` and `SpawnAngle` in 1.21.4. In 1.21.8 read `respawn.pos` and the optional `respawn.dimension`, `respawn.forced` and `respawn.angle`. The compact record omits the default Overworld dimension, a false forced flag and a zero angle.

With v15 and local commands, use `/data merge storage demo:sample {count:3,label:"apple",items:[1,2]}` to save a named compound. An unqualified storage id uses the `minecraft` namespace. Storage is global across dimensions. The following commands read and update that entry.

```text
/data get storage demo:sample count 1.5
/data modify storage demo:sample items append value 5
/data modify storage demo:sample name set string storage demo:sample label 1 -1
/data modify storage demo:sample position set from entity @s Pos
/data remove storage demo:sample count
```

Use field paths, list indices (including negative indices), `[]` or simple compound filters such as `[{Slot:0b}]`. Modification supports `set`, `merge`, `insert`, `prepend` and `append` with a literal, a copied value or a string. Source records are named storage, the published player fields above and the container records below. A player source requires a path. A substring uses UTF-16 indices and excludes the end. An index inside a surrogate pair is unsupported. Lists can mix types on 1.21.8. On 1.21.4 their elements must share one type. Byte, integer and long arrays retain their widths.

These direct commands use a bounded SNBT subset. Deep nesting, large wildcard expansions, unsupported quoting and oversized replies may be refused. Writes and dependent reads wait for the simulation result, including during a freeze. Removing the last field removes the entry. The global limit is 4,096 entries and 8 MiB of NBT, with at most 256 KiB per entry. Entity and block records are read-only sources.

Use `/data get block 11 -60 6 Items` to inspect a loaded chest or barrel in the same mode. Each chest half has its own list. This list skips empty slots, so `Items[0]` means the first occupied slot and `Items[-1]` means the last. To read the count in a specific physical slot, use `Items[{Slot:26b}].count`. A numeric path accepts an optional scale. Omitting the path shows the supported block record. This command reads only a settled snapshot. It rejects unsupported paths, custom container metadata and components it cannot represent. Large or deeply nested replies may be refused.

With v15 and local commands enabled, use `/give Bob arrow 32` or `/give @a tipped_arrow[potion_contents=swiftness] 4`. Counts default to one and are limited to 100 stacks per target. Close open menus and clear the cursor first. A selected inventory that is unavailable or awaiting a change prevents admission of the group. Each recipient gets as many items as fit. Remaining items drop by that player with no pickup delay. Only the recipient can pick them up, even after a restart. A fully inserted portion produces a short-lived visual item and a pickup sound.

For `/give` and `/item replace … with`, a stack can include `custom_data`, durability `damage`, `unbreakable`, `enchantments`, arrow `intangible_projectile` and `potion_contents` on potion bottles and tipped arrows. Copies preserve supported components. Use the matching data pack for enchantments. Both releases accept `bow[enchantments={power:3}]`. The 1.21.4 form `bow[enchantments={levels:{power:3},show_in_tooltip:false}]` also permits hiding the tooltip. Potion contents accept a preset or a compound with `potion`, `custom_color`, `custom_effects` and a translation suffix `custom_name`. A custom effect needs an id and a positive duration in ticks. The command parser accepts compounds, homogeneous lists, supported text lists, quoted or simple strings, booleans and signed integers. Within `custom_data`, a repeated key keeps the last value. This component also accepts finite floating-point values and explicit Byte, Int and Long arrays. A plain homogeneous list of those integer types becomes an array in 1.21.4 and stays a list in 1.21.8. Fixed sound ranges and the 1.21.8 splash potion duration scale accept fractional numbers. For example, `/give Bob splash_potion[potion_contents=swiftness,potion_duration_scale=0.5f]` applies a nonnegative multiplier to effect durations. Damage must fit the item’s durability. Giving plain air acknowledges up to 100 units without changing inventory.

For a named stack, use `/give Bob stone[custom_name='{"text":"Title","color":"blue"}',lore=['"one"','{"text":"two","bold":true}']]` on 1.21.4. On 1.21.8, use `/give Bob stone[custom_name={text:Title,color:blue},lore=[one,{text:two,bold:true}]]`. The same text forms work for `item_name`. Supported text includes literals, translation keys, key bindings, colors, style flags and nested extras. Events, selectors, scores and NBT lookups in text are unsupported. Lore accepts up to 256 lines.

Both versions accept `item_model`, `tooltip_style`, `rarity`, `repair_cost`, `enchantment_glint_override` and `glider` as item data. Exact `/clear` filters can match inherited values. For example, `stone[rarity=common]` matches ordinary stone. Use `stone[!rarity]` to test for an absent component. The glider flag is stored as metadata.

Use `/give Bob diamond_pickaxe[!max_damage,max_stack_size=8] 8` for stackable tools without a wear limit. Stack sizes range from 1 to 99. Removing `max_stack_size` leaves a limit of one. A positive `max_damage` requires a stack limit of one. For example, `diamond_pickaxe[damage=1800,max_damage=1840]` supplies both values. Commands reject damage above the effective limit or 65,535, damage without a wear limit and explicit zero damage on an item that lacks durability by default.

For suspicious stew, use `/give Bob suspicious_stew[suspicious_stew_effects=[{id:night_vision,duration:100}]]`. Effects keep their order. An omitted duration means 160 ticks. Armor and banner arguments accept `trim`, `dyed_color`, `banner_patterns` and `base_color`. Named patterns and materials use the active registries. A compiled filter stops matching if a referenced name resolves to a different entry after a reload.

For a filled box, try `/give Bob shulker_box[container=[{slot:2,item:{id:stone,count:7}}]]`. The `container` component uses zero-based slots from 0 through 255. Each entry must be valid. If a slot appears twice in a command, the last entry wins. Placing a shulker box requires all occupied slots to fit its 27 slots and all contents to be readable. The `bundle_contents` and `charged_projectiles` components take ordered lists of stacks. The `use_remainder` component takes one stack, for example `stone[use_remainder={id:bowl}]`.

Child stacks use `id`, optional `count` and optional `components`. Missing counts and counts outside 1 through 99 default to one in these arguments. Indexed slots also enforce the child's stack limit. Supported child fields include durability, `max_stack_size`, custom data and names, named trims, banner patterns, base colors, potion contents, stew effects, instruments, use cooldowns and further nested stacks. Commands can remove a default with `!`, as in `chest[!container]`. An explicit empty list and a removal have different effects on filters. Copying or querying an item requires a supported representation for each component. These command forms do not establish gameplay support for every component.

An item argument is limited to 32,767 bytes. The parser accepts up to 1,024 values and 16 levels of compound or list nesting. A resulting stack can carry up to six added or removed components in addition to durability. Nested stack lists share a budget of 4,096 slots including gaps.

For a named goat horn, try `/give Bob goat_horn[instrument=sing_goat_horn]`. Names resolve against the synchronized instrument registry. An inline value supplies a sound, duration in seconds, range and description. For example, use `/item replace entity Bob weapon.mainhand with goat_horn[instrument={sound_event:"minecraft:block.bell.use",use_duration:1.99f,range:19.5f,description:"Bell"}]`. The sound can also be an inline event such as `{sound_id:"example:call",range:8f}`. The instrument duration and range must be finite and positive. On both releases, a plain description is a string. The command also accepts a single `text` or `translate` field.

In 1.21.8, a plain horn matches `*[instrument]`. In 1.21.4 it does not. On both versions, `*[instrument=ponder_goat_horn]` matches an explicitly assigned Ponder holder. To count those stacks without removing any, use `/clear Bob *[instrument=ponder_goat_horn] 0`.

Use `use_cooldown={seconds:2.5f,cooldown_group:"example:tools"}` to set a positive finite duration and an optional group. The group defaults to the item's own key. Ender pearls and chorus fruit default to one second and wind charges to half a second. A stack such as `ender_pearl[!use_cooldown]` removes the default. Exact filters compare both the duration and any explicit group.

To set an equipment slot, try `/give Bob stone[equippable={slot:head,equip_sound:"minecraft:block.bell.use"}] 3`. The same component works with `/item replace`. You can specify a registered sound or an inline sound such as `equip_sound:{sound_id:"example:wear",range:3f}`. The component accepts `asset_id`, `camera_overlay`, `allowed_entities`, `dispensable`, `swappable` and `damage_on_hurt`. An entity list can be empty, a single name, a list of names or a tag such as `"#demo:players"`. Version 1.21.8 also accepts the saddle slot, `equip_on_interact`, `can_be_sheared` and `shearing_sound`. Use `iron_helmet[!minecraft:equippable]` to remove this component. The commands preserve these fields when copying a stack. Other component removals are unsupported.

With local commands and player rules enabled, query one online player with `/attribute Bob minecraft:movement_speed get`. Use `base get` to ignore modifiers, or `modifier value get minecraft:effect.speed` to read an active modifier. A trailing finite decimal scale leaves the chat value unchanged. These queries cover the 21 player attributes modeled by the server. They do not set attributes or feed an integer result to another command. Wait for earlier equipment, effect or game mode changes to commit before querying the player.

With local commands enabled, use `/spectate Bob` in spectator mode to watch Bob, or `/spectate Bob Alice` to switch Alice's view if she is a spectator. A target on the same level must be a different player already tracked by the spectator. Use `/spectate` to restore your own camera. Both arguments accept a single player name or selector. Use `/spectate @e[type=cow,sort=nearest,limit=1]` to follow the nearest tracked cow. This form accepts cows, chickens, pigs and sheep visible to the sender. The spectator must also be tracking the selected animal. With v15, a player target can be on another level. The view changes after the spectator arrives and the target is visible. During a transfer, the spectator can send exactly `/spectate` to cancel the pending camera. The transfer itself continues. Selecting an animal on another level is unavailable.

Use `/gamemode survival`, `/gamemode creative` or `/gamemode spectator` with no target for yourself, or name one player or a player group. For example, `/gamemode survival @a[gamemode=creative]` changes only the creative players. The whole set of changes must fit in the queue. Players already in the requested mode receive no update. Confirmations follow the simulation result for each changed player. When the clock is frozen the mode and abilities can appear immediately, but confirmations wait for a step. With v15, `/gamemode adventure` also works for yourself or a selected group. For example, `/gamemode survival @a[gamemode=adventure]` returns only adventurers to survival. Earlier rule sets cannot switch to adventure or use either form of the adventure filter.

With v15 and local commands enabled, use `/defaultgamemode survival`, `creative`, `adventure` or `spectator` to set the mode for new players. The command requires a mode even when repeating the current setting. By default, connected and returning players keep their individual modes. With `force-game-mode=true`, each login uses the current default and each successful command also resets online players to that mode. A dead player still has to request respawn. Ordinary respawn preserves the player's current mode. When a required change would affect a player outside the local offline roster or in a pending transfer, the server refuses the group before queuing it. Confirmation waits for the simulation to apply the changes.

In a v15 world, set `game-mode=adventure` to start new players in adventure mode. A returning player's saved mode takes precedence unless you enable `force-game-mode`. Adventurers still take damage, use food and tools, and can operate switches and open containers. Ordinary placement and mining require a matching `minecraft:can_place_on` or `minecraft:can_break` component on the held item. The server checks the actual hand and block again when the action runs. Supported tests include direct block lists, tags resolved by the active packs, wildcard predicates, exact properties and nonnegative integer ranges.

Use `/give Bob diamond_pickaxe[can_break={blocks:stone}]` to grant a pickaxe that can mine stone in adventure mode. Use `/give Bob stone[can_place_on={blocks:"#logs"}]` to allow placement against a member of the active logs tag. An absent block set matches any block. An empty list matches none. Quote property values, including numeric bounds such as `state:{level:{min:"3",max:"5"}}`.

For alternatives on 1.21.4, use `can_break={predicates:[{blocks:stone},{blocks:dirt}],show_in_tooltip:false}`. On 1.21.8, use `can_break=[{blocks:stone},{blocks:dirt}]`. The same forms work for `can_place_on` and for exact item filters in `/clear` and `execute if items`.

On 1.21.8, an empty NBT compound matches a block type that carries a block entity. This check uses the registered block type and cannot detect a missing record in a damaged world. A single exact damage condition in a block predicate does not restrict the target or check tool wear. Other tests in the same clause still apply. Nonempty NBT, NBT conditions on 1.21.4 and other component tests do not grant permission.

An empty bucket needs placement permission on the source. A filled bucket needs permission on the block you aim at. You can use a glass bottle to collect water from a source or honey from a full hive without a placement predicate.

Use `level` to select players by experience level. For example, `/experience add @a[level=1..3] 2 levels` awards two levels to each player currently at level 1 through 3. An exact value or an open range such as `..3` or `5..` also works. Bounds must be nonnegative integers. Wait for an updated level after joining, changing experience, using a menu or starting a frozen command batch. A selector that requires an unresolved level fails.

With player rules enabled, `/experience` and its alias `/xp` accept `add` and `set`, one player or a group, an integer amount and optionally `points` (the default) or `levels`. Only `add` accepts a negative amount. The entire group must fit in the command queue. For `set` with points, a player's balance must fit within their current level. A rejected amount for one player does not stop another player from receiving it. The command sender gets a single reply after the group runs. If any member succeeds, the reply counts the players originally selected. An assignment that fails for everyone reports an error.

Use `/xp query <player> levels` or `/experience query <player> points` to read one player's level or whole points within it. Wait for pending experience and inventory changes to finish before querying. The query keeps the two protocols' signed 32-bit result for extreme levels. Circuit declines point changes and positive orb pickups when the level requirement would overflow, including a carry past level 238609311. Setting the level to a lower value restores normal point changes.

With player rules enabled, `/kill` targets the sender. `/kill <players>` accepts names and player selectors, including groups. The entire group must fit in the command queue. The count describes selected players, including players already on the death screen. The existing `/kill @e[type=item]` removes item entities in the overworld. Other entity selectors are unsupported.

Use `x`, `y` and `z` to replace individual coordinates of the selector origin. Coordinates are absolute decimals. For example, `@p[x=-3.5,z=4,distance=..6]` uses the current origin's height. The inclusive `x_rotation` (pitch) and `y_rotation` (yaw) filters accept one angle or a range in degrees. An omitted lower endpoint defaults to 0°. An omitted upper endpoint defaults to 359°, equivalent to −1°. A yaw range such as `170..-170` crosses north. A selector that needs an unconfirmed position for an origin override or a pending rotation fails.

Add `dx`, `dy` or `dz` to select players whose bodies overlap a box. The origin block and the block at the offset both count. Each omitted axis spans one block. For example, `@a[x=10,y=64,z=0,dx=-3,dy=1]` covers four blocks westward including the origin and two blocks upward. Merely touching a face does not count. These selectors require a confirmed pose.

Use `@e[type=player]` to select online players or `@n[type=minecraft:player]` for the nearest player. Both require an explicit player type. Use `sort=nearest`, `sort=furthest` or `sort=arbitrary` and a positive `limit` with `@p`, `@a` or either typed selector. For example, `/tellraw @p[limit=2] "Ready"` addresses at most two nearby players. Groups without a limit or distance ordering retain admission order. For limited arbitrary selections and equal-distance ties, Circuit uses ascending profile UUIDs. Bare `@p` still selects the sender.

With player rules and local commands enabled, `/list` shows the current roster in join order. Use `/list uuids` to include player IDs. These are private replies to the caller. Hiding the server-list sample does not restrict a local operator. A list larger than 1 MiB returns a size error.

With a loaded recipe book, use `/recipe give <players> <id>` or `/recipe take <players> <id>`. An unqualified key uses the `minecraft` namespace. For example, `/recipe give @a oak_planks` grants the recipe to every connected player who lacks it. Use `*` for every recipe in the selected data packs. The reported wildcard count includes special recipes without a book entry. A valid recipe with no display cannot be unlocked. A request that would exceed the crafting command queue fails before changing any player's book.

Use `/spawnpoint [players] [x y z] [angle]` under player rules v15 to set a forced personal respawn point. Omit the target for yourself. An omitted position uses the block at the command source's feet, and the default angle is zero. Absolute coordinates are integers. Relative (`~`) and local (`^`) coordinates can include fractions. For example, `/spawnpoint @a ~ ~ ~ ~90` assigns your block and heading plus 90° to everyone. The source dimension determines the destination, even when a selected player is elsewhere. `/execute in minecraft:the_nether run spawnpoint @s ~ 64 ~` uses the scaled horizontal source coordinates in the Nether.

The selected group must fit the command queue before any request is admitted. A successful reply follows all player updates. The operation leaves the shared world spawn unchanged. Locations beyond build height can be saved. They do not guarantee a safe landing.

Use `/playsound <id> [source] [players] [x y z] [volume] [pitch] [minimumVolume]` to send a named sound. The defaults are master, yourself, your position, 1, 1 and 0. Arguments are positional. A listener within 16 blocks, extended proportionally by volume above 1, receives the ordinary sound. A positive minimum sends out-of-range listeners a sound two blocks toward the source at that minimum volume. Pitch ranges from 0 to 2, minimum volume from 0 to 1. `/stopsound <players> [source] [id]` stops matching sounds. Use `*` as the source before an ID to match all sources. Sources are master, music, record, weather, block, hostile, neutral, player, ambient, voice and, in 1.21.8, ui. The client needs the sound in its own resources.

Use `/particle <name> [x y z] [dx dy dz speed count] [normal|force] [viewers]` for particle types that require no additional data. For example, `/particle flame ~ ~1 ~ 0.1 0.2 0.1 0 8 force @a` sends eight flame particles above you. Relative and local axes work for the position and offset. Offsets have no horizontal centering. Speed and count are nonnegative. Normal delivery requires less than 32 blocks from the center of each viewer's block. Force increases this to 512. Both modes keep the client's particle settings and only reach the current dimension. Empty options `{}` are accepted. Block, item, color and other parameterized particles are unsupported.

These effects require the same authorized offline command path as `/list` and use the supported player selectors. They operate on the current audience and have no persistence. A successful reply confirms server dispatch, without indicating what was rendered or heard.

Use `/say <message>` to announce a message, `/me <action>` to describe an action, or `/msg <players> <message>` for a private message. The aliases `/tell` and `/w` work like `/msg`. For example, `/tell Bob Meet me here` replies only to you and Bob. The sender receives an echo for each recipient, including a recipient with chat hidden. Sending to yourself produces an echo and an incoming message.

These commands use the same local offline permissions and player rules as `/list`. They deliver only to connections displaying full chat. A player using the commands-only setting can still send. Supported player selectors in the message expand to display names. To address a group, use a player selector such as `@a[name=!Bob]`. Random or unrestricted entity selectors are unsupported. Each command is limited to 1,024 input bytes. The sum of encoded name components in an expansion must fit half the maximum frame and the sender's private echoes must fit 8 MiB in total. Clients with only the minimal chat registry receive a translated system component. These messages have no signature or signed history.

Use `/help` for a summary of the command branches advertised by this server. For example, `/help weather` lists the weather choices and `/help time query` lists the time queries. Help follows literals and simple player, mode and name arguments. It does not execute the command, validate selectors or resolve complex arguments. A complete leaf has no further usage lines.

Teleport and rotation commands require a single target. An `@a` or typed `@e` argument needs `limit=1` even when only one player is online. Unsupported filters, random sorting and non-player targets are unavailable. Without player rules, teleports accept absolute coordinates and optional absolute angles.

- `/tp ~1 ~ ~-2` moves you one block east and two north. Only absolute integer X and Z coordinates are centered.
- `/tp Bob ^ ^ ^3 ~90 ~` moves Bob three blocks forward from your position and turns him 90 degrees from your heading. Local coordinates use left, up and forward. Use three local coordinates together.
- `/tp Alice 1 65 2 facing entity Bob eyes` faces Bob's eyes from the destination. Use `feet` for the player's position, or supply three coordinates after `facing`. The facing target must be another player or a position.
- `/tp Bob` moves you to Bob's position and orientation. `/tp Alice Bob` moves Alice to Bob. A player cannot be their own destination.

With player rules and local commands enabled, use `/title @s title "Two words"` to display a title. Use `subtitle` or `actionbar` in place of the second `title` to change where the text appears. To address everyone on your level, use `@a`. You can also use a single target or apply filters such as `@a[name=!Alice]`. The confirmation names a single recipient or gives the count for a group. Both versions accept a double-quoted string or a literal component such as `{"text":"Start","color":"red","bold":true}`. Java 1.21.8 also accepts single-quoted strings and simple SNBT literals such as `{text:Start,color:red}`. The server supports literal text, color, basic styles and homogeneous lists of extra text. Dynamic text, interactive actions and general SNBT are outside this command's scope.

Set the fade-in, stay and fade-out durations with `/title @s times 5t 2s 5t`. The units are ticks, seconds or days, with ticks as the default. Each duration rounds to whole ticks and must yield a nonnegative value. `/title @s clear` hides the title and keeps the durations. `/title @s reset` also restores the client's default durations.

Use `/tellraw @s {"text":"Ready","color":"green"}` for a system message to yourself, or use `/tellraw @a "Ready"` to address the group. This command supports the same recipients, literal text and styles as titles. It sends no success message to the operator. Players who hide chat still see titles but do not receive these messages.

At 20 ticks per second, a settled player using local commands and player rules can receive a position confirmation between ticks. This applies to a batch consisting entirely of eligible same-world self teleports to coordinates without a change of facing. With several players online the server allows up to one millisecond to group incoming requests. It applies the whole batch on the simulation thread and, for a saved world, synchronizes the command log before confirming the new positions. A mixed batch waits for the regular tick. The simulation clock and chunk updates keep their normal schedule. See [the save format](PERSISTENCE.md#optional-wal-for-input-prefixes) before opening an existing player world.

Use `/bossbar add minecraft:timer "Race"` to create a bar. Give it an audience with `/bossbar set minecraft:timer players @a[distance=..16]`. The command replaces the previous membership with the matching online players at that moment. Players keep membership when they move or disconnect. A selector with no matches clears the audience, as does omitting the target. Unsupported selectors and unavailable scores, levels or positions leave membership unchanged. The confirmation follows selector order.

Use `/bossbar list` to see all bars, including hidden ones. To check a bar, use `/bossbar get minecraft:timer value` or replace `value` with `max`, `visible` or `players`. The player list includes online members even when the bar is hidden. A query following a change waits for its result and returns only to the sender.

With local commands enabled, the client receives the command syntax for `/difficulty`, `/forceload` and `/gamerule` on login and respawn. When player rules are active, the client also receives `/gamemode`, `/rotate`, `/teleport`, its `/tp` alias, `/title` and `/tellraw`. Current worlds also advertise `/bossbar add`, `/bossbar list`, `/bossbar get`, `/bossbar set` and `/bossbar remove`. Tab suggests existing IDs for `get`, `set` and `remove`. After `/bossbar set minecraft:timer players `, it offers online names and selector syntax with localized help. A prefix like `timer` also matches a path in the default `minecraft` namespace. The client may suggest a broader range of entities and selectors than the modes and filters above. Use `/difficulty` to check the current setting. The choices are `peaceful`, `easy`, `normal` and `hard`. A change updates every connected client. The next server start applies the configured difficulty again.

Use `/gamerule <name>` to read a world rule and `/gamerule <name> <value>` to change it. For example, `/gamerule doDaylightCycle false` stops the daylight cycle. A query includes earlier changes in the same input batch, and saved worlds retain the settings. Use the exact rule name for the selected version. Boolean values accept lowercase `true` or `false`, optionally in single or double quotes. Integer values are signed 32-bit numbers, with `spawnChunkRadius` limited to 0–32. Experimental rules are unavailable. Circuit rejects a `spawnChunkRadius` that would load chunks outside the world border, even if the player is elsewhere. Set it to 0 to disable the spawn ticket. A border or queue failure leaves the previous setting intact and returns a local error. Some rules only store a value. For example, changing `sendCommandFeedback` does not suppress local command replies.

With local commands enabled, use `/forceload add <x> <z> [<x2> <z2>]` to keep chunks loaded in the operator's current dimension. The Overworld, Nether and End have independent lists. Use block coordinates, including negative integers or offsets such as `~` and `~-16`. The two positions select an inclusive rectangle of up to 256 chunks. For example, `/forceload add -16 0 15 15` marks the two chunks on either side of X = 0. Use `/forceload query` to list marked chunks or `/forceload query <x> <z>` to check one. Replies show chunk coordinates. Use `/forceload remove` with the same coordinates or `/forceload remove all` to clear the marks. A query sees earlier changes in the same batch. Large lists can exceed the message limit, in which case use single-column queries.

Circuit rejects an entire change if it cannot queue all tickets or the required two-chunk loading ring would cross the world border. Anvil import and export preserve permanent Overworld marks in both supported versions, even when the marked terrain has yet to generate. In worlds with dimension conversion enabled, each dimension has its own list. The first tick loads the marked columns. Conversion works with local commands disabled. See [forced chunks in saved worlds](PERSISTENCE.md#anvil-import-and-export) for the file formats and limits.

On **1.21.4**, a repeated command can affect which marks survive a clean stop. The last chunk visited by a valid addition or removal decides whether to save that dimension's entire list. It does not change the decision for other dimensions. If that chunk was already in the requested state, a clean restart restores the previously saved list. For example, run `/forceload add 0 0` twice in a fresh world before the first autosave. The chunk stays loaded during play, but the mark is absent after a clean restart. A rectangle visits its maximum X and Z corner last. A subsequent change can make the list eligible for saving again. Queries have no effect on this decision.

On **1.21.8**, a clean stop saves the current marks even after a duplicate request. On both versions Circuit uses the live tickets in its recovery checkpoints and replays the durable log after an interruption.

Use `/rotate <player> <yaw> <pitch>` to send angles to a connected player. Angles can be absolute or relative (`~`). Use `facing <x> <y> <z>` in place of the two angles for a point in world, relative or local coordinates, or `facing entity <player> [feet|eyes]` for a player. Use the single-player selectors described above. Without player rules, use exact names, `@s` or `@p` for the sender. General selectors, non-player targets and full error feedback are not supported.

Direct angles only send a packet. A `facing` turn also sets the direction for subsequent relative angles and local coordinates in the same input batch. Positions still use the last accepted movement. Eye height accounts for sneaking, flight and low ceilings. Small angle differences can affect local coordinates after a turn. Switching to spectator mode while crawling can also give a different eye height.

The v15 overworld accepts a single passive species in an explicit `setblock` command. For example, place a cow spawner with the following command.

```text
/setblock 14 -59 6 spawner{SpawnData:{entity:{id:"minecraft:cow"}},Delay:1s,MinSpawnDelay:200s,MaxSpawnDelay:200s,SpawnCount:4s,SpawnRange:4s,RequiredPlayerRange:16s,MaxNearbyEntities:6s}
```

Use `cow`, `pig`, `sheep` or `chicken` with the quoted `minecraft:` prefix. Provide all eight fields without spaces, in any order. End each decimal number with `s`. Delay accepts -1 through 32767. Use a positive minimum and maximum up to 32767 with the maximum at least the minimum. The other four fields permit 1–16 spawns, a spawn range of 1–8, an activation range of 1–32 and a nearby limit of 1–64. The command rejects alternatives, custom entity data and `fill` with spawner data. A plain block placement has no configured species.

The local command handler accepts integer absolute and relative coordinates, plus local coordinates under v15, for `setblock` and `fill` (up to 32,768 positions), supported `summon` inputs, `xp` and `experience` additions and assignments, and player-rule `effect` and `kill` actions. Block arguments use the fixture block-state notation. Effects accept an online player's name or a player selector. For example, use `/effect give @a[level=5..] speed 30` and `/effect clear @p[name=Bob] speed`. With no effect name, `clear` removes all of each selected player's effects, including those queued earlier in the same tick. If the group does not fit in the command queue, the server queues none of it. For compatibility, the bare `@e` in an effect command still means online players. These test-world controls do not implement a complete operator console or general selector language.

Under the v15 rules with local commands and the current chunk projection, use `/summon minecraft:cow 4 0 4 {NoAI:0b,NoGravity:0b,PersistenceRequired:1b}` on an open, loaded stone, glass, dirt or snow-free grass block floor at Y −1. The feet must be at an integer height. Use absolute coordinates and keep both zero flags explicit. The optional integer fields `Age` and `InLove` must be nonnegative and at most one can be positive. The only accepted explicit `ForcedAge` is zero.

To try courtship, summon another adult two blocks away and feed both wheat. A calf born here can join a walking pair after it matures and eats wheat on a supported floor. Growing up or loading a saved world alone does not start a walk. An isolated pair can approach on level ground and produce a calf. You can also set `InLove:600` on both summons. An adult following a single stationary mate on these dry surfaces can climb one block or drop up to three. Both adults must be at the same height to produce a calf. Walking pairs still require level ground. This profile excludes general wandering, steering through unknown terrain and arbitrary herd behavior. A changed or unsupported floor can prevent a spawn. Circuit reports an invalid cow command or failed placement to its sender.

Under the same v15 rules, try a pair of white sheep or temperate chickens with AI enabled, gravity disabled and movement speed set to zero. Run either command twice, changing X from 4 to 6 for the second adult.

```text
/summon sheep 4 0 4 {NoAI:0b,NoGravity:1b,PersistenceRequired:1b,Color:0b,Sheared:0b,attributes:[{id:"minecraft:movement_speed",base:0d}]}
/summon chicken 4 0 4 {NoAI:0b,NoGravity:1b,PersistenceRequired:1b,EggLayTime:6800,attributes:[{id:"minecraft:movement_speed",base:0d}]}
```

Use an open, loaded floor at Y −1. Give wheat to both sheep or wheat seeds to both chickens. These adults can breed in place. For sheep, keep `Sheared:0b` and choose a fleece color from `Color:0b` (white) through `Color:15b` (black). The same colors work for stationary sheep with `NoAI:1b,NoGravity:1b`. Chickens require an explicit signed egg timer. Adults count down their own egg timers during courtship. A chick starts with its own timer, which pauses until adulthood. These commands do not accept a shorn sheep or enable free roaming.

To let the adults walk toward a mate, use normal gravity and leave the movement speed unchanged. Place each animal over a loaded floor with room for its body. For a pair, repeat one of these commands with X set to 6.

```text
/summon sheep 4 0 4 {NoAI:0b,NoGravity:0b,PersistenceRequired:1b,Color:0b,Sheared:0b}
/summon chicken 4 0 4 {NoAI:0b,NoGravity:0b,PersistenceRequired:1b,EggLayTime:6800}
```

The walking forms require the same fleece or egg timer fields. Both accept adult cooldowns and love timers. A positive cooldown and a positive love timer cannot be set together. These local commands cover mating and short approaches. General flock AI and natural spawning remain outside their scope.

The same local v15 command path can summon unsaddled pigs in the Overworld. On a suitable loaded floor use `/summon pig 4 0 4 {NoAI:0b,NoGravity:0b,PersistenceRequired:1b}`. The zero-speed form uses the same explicit movement attribute and gravity flag as the sheep. The stationary form uses `NoAI:1b,NoGravity:1b` without an attribute. Keep `PersistenceRequired:1b` in all three forms. Only 1.21.4 accepts an explicit `Saddle:0b`. Clients receive the pig’s current age category, health and movement speed when it enters view. The default speed is 0.25. Saddles and riding remain unsupported.

In Java 1.21.8 you can add `variant:"minecraft:cold"`, `variant:"minecraft:warm"` or `variant:"minecraft:temperate"` to the cow, pig and chicken commands above. For example, use `/summon pig 4 0 4 {NoAI:1b,NoGravity:1b,PersistenceRequired:1b,variant:"minecraft:cold"}` to summon a stationary cold pig. Omitting the field in these commands gives the temperate form, even in a desert or snowy plains. Players see the chosen variant when they join a saved world. Leave the field out in Java 1.21.4.

Use `/place template demo:hut ~ ~ ~ clockwise_90 left_right` with local commands enabled to place `data/demo/structure/hut.nbt` from a configured data pack. Without coordinates the origin is the sender's block position. After the coordinates, choose `none`, `clockwise_90`, `180` or `counterclockwise_90`, then optionally `none`, `left_right` or `front_back`. Placement mirrors before rotating about the origin. Only full integrity is supported.

Supply a gzip-compressed NBT structure for the world's data version with one palette, no entities and no block entity data. The supported set includes stone, cobblestone, planks, wool and logs with an explicit axis. Omitted cells and `structure_void` preserve existing blocks. Explicit air clears them. Circuit checks the entire transformed footprint before queuing writes, so even a gap that extends into an unreadable column can prevent placement. A queue confirmation reports the number of writes requested.

Each side may span up to 48 blocks. The template decoder accepts at most 32,768 block entries, 2 MiB compressed and 4 MiB expanded. At startup Circuit examines up to 64 templates in resource name order and retains at most 131,072 writes across the index. An individual placement must fit `commandModificationBlockLimit`. A single function chain may queue up to 32,768 block writes in total.

## Configuration

Pass a UTF-8 text file with `--config <path>`. Use one `key=value` per line. Blank lines and lines starting with `#` are ignored. Command-line values override the file. Additional `--data-pack` entries follow any packs in the file.

```properties
game-version=java-1.21.4
bind-address=127.0.0.1
port=25566
online-mode=false
world-directory=worlds/trial-1.21.4
game-mode=creative
view-distance=3
simulation-distance=2
game-rule.spawnChunkRadius=1
```

```bash
"$server" --serve --config trial.properties
```

| Setting | Default | Meaning |
| --- | --- | --- |
| `game-version` | `java-1.21.8` | Either bundle listed by `--list-versions` |
| `bind-address`, `port` | `127.0.0.1`, `25565` | Listening address and port |
| `online-mode` | `true` | Startup requires `--offline` or `online-mode=false` |
| `motd` | `A Circuit server` | Server-list text sent again on entry to play. An empty value stays empty. |
| `hide-online-players` | `false` | Omit the player sample from server-list responses |
| `max-players`, `max-connections` | 20, 256 | Players in play and total open sockets including login and status |
| `compression-threshold` | 256 | Bytes before compression, or `-1` to disable |
| `max-queued-bytes` | 16777216 | Output limit per connection |
| `login-timeout`, `keep-alive-timeout` | 30, 30 | Seconds for login through configuration and for a keep-alive reply |
| `view-distance`, `simulation-distance` | 6, 4 | Sent radius of 2–32 chunks and simulated radius of 1–8 |
| `pause-when-empty-seconds` | 60 | Delay until simulation pauses without players. Zero or less disables pausing |
| `game-mode` | `survival` | Initial `survival` or `creative` mode, or `adventure` or `spectator` with v15 |
| `force-game-mode` | false | With v15, apply the default mode to every login and to all connected players when the default is set |
| `allow-local-commands` | `false` | Give every connected player access to the local testing commands. Requires offline login and a literal `127.0.0.1` or `::1` bind address |
| `difficulty` | `easy` | `peaceful`, `easy`, `normal` or `hard` |
| `level-seed` | Unset | A signed integer or text for the new world. See the seed rules below. |
| `seed`, `floor-y` | 1, −61 | New worlds retain these values across restarts. The seed is a signed 64-bit decimal integer. |
| `level-type`, `generator-settings` | Unset | Set both for a [layered flat overworld](#layered-flat-overworld) or use only a [custom preset ID](#custom-terrain-profiles) |
| `game-rule.<name>` | Bundle defaults | Initial boolean or integer rule value for a new world |
| `world-directory` | Unset | Save directory, equivalent to `--world` |
| `autosave-ticks`, `log-sync-ticks` | 6000, 20 | Checkpoint and input-log synchronization intervals |
| `experimental-passive-spawning` | false | Enable [experimental plains animals](#experimental-plains-animals) at world creation |
| `omit-pristine-columns` | false | Omit exact matches for supported terrain and, with v15, empty Nether and End columns |
| `entity-namespace` | Unset | Persistent identity UUID, equivalent to `--entity-namespace` |
| `player-rules` | `false` | Set to `true` (v14) or `v15` to save player state and validate movement. Requires `entity-namespace` |
| `resource-pack` | Empty | Client resource pack URL offered at login |
| `resource-pack-id` | Derived | Nonzero lowercase UUID in dashed form |
| `resource-pack-sha1` | Empty | Optional 40-character hexadecimal digest |
| `resource-pack-prompt` | Empty | Optional JSON string or object with a single string field named `text` |
| `require-resource-pack` | `false` | Disconnect a client that explicitly declines the offer |
| `builtin-pack` | Unset | One [built-in experiment](#built-in-experiments) from the matching official jar |
| `vanilla-server-jar`, `data-pack` | Unset | Matching official jar followed by optional pack directories or zip files |

### Joining a world

On entry, Circuit sends the server description without an icon. A description that exceeds the 65,535-byte modified UTF-8 limit for a single NBT string travels as two adjacent literal text components. The entire server-list response, including JSON escapes and server metadata, must still fit in 32,767 UTF-16 units. Formatting across the split has not been verified in the graphical client.

Current offline player sessions on 1.21.8 show players on the locator bar when the `locatorBar` game rule is on. Rule set 15 shows nearby players by block, more distant players by chunk, and the most distant players by direction. Changing the view distance or crossing a column edge can change the marker type. Circuit never broadcasts a new exact position outside its local range, even when the observed server continued sending exact positions after small moves. Bearings are computed in radians and may differ slightly from the observed floating-point values.

Sneaking, invisibility, a carved pumpkin, a skeleton skull or a player head hides a marker. Only spectators can see other spectators. Circuit removes spectator markers immediately when the viewer returns to creative mode. The observed 1.21.8 server kept the markers through this transition. A returning player keeps their profile identity.

The display uses the default icon. Team colors, waypoint commands, custom range attributes and movement within a tick remain outside this scope. Changing the server list privacy settings does not hide players in the world.

The server announces a fixed world border at entry and again after a same-world respawn. The announcement does not enforce collisions or support border movement. Respawn refreshes the clock without resending the server description.

### Client resource pack

To offer one pack during connection setup, give clients a URL they can reach. Set each property once in the configuration file. The server sends the URL, identifier, optional SHA-1, prompt and requirement flag. The client downloads the pack. The operator supplies and hosts the content.

```properties
resource-pack=https://example.org/server-resources.zip
resource-pack-prompt={"text":"Use the server resources?"}
require-resource-pack=false
```

Omitting the identifier derives a version 3 UUID from the exact UTF-8 URL. With no URL, omit the other values or leave them empty and keep the requirement disabled. This setting leaves the gameplay data pack stack unchanged.

An offer waits for a terminal response before play. Accepting the offer or reporting a completed download is an intermediate step. An explicit decline disconnects the client if the pack is required. A client that reports a failed download, invalid URL, failed reload or discarded pack can still reach play on either release. The response does not prove what the client loaded.

### Experimental plains animals

For a new native world with `player-rules=v15`, set `experimental-passive-spawning=true`. Use a fixed plains surface with grass blocks, ordinary sky or block light of at least nine, and no custom data packs. The default stone floor does not grow grass. Omit the option on subsequent starts to keep the saved choice. A conflicting launch option is rejected. To pause new groups, set `doMobSpawning` to false in the running world.

Once per 400 game ticks the server samples the active overworld around non-spectator players. It can place groups of up to four adult cattle, white sheep, chickens or pigs. The last group can take the population beyond its nominal cap. Horse and donkey choices are skipped. Positions, species draws and headings use Circuit's saved level random stream and can differ from the official servers. This experiment excludes world generation herds, hostile mobs, custom biome tables and Anvil conversion.

### Layered flat overworld

The login and respawn packets carry the hash derived from the saved seed. Changing the configured seed affects only new worlds.

Choose one of `seed` and `level-seed`. The former accepts signed decimal integers in the 64-bit range. The latter reads a single UTF-8 line, decodes Java property escapes such as `\u4e16` and strips leading and trailing characters through U+0020. A signed 64-bit decimal value supplies the seed directly. All other nonempty text, including an overflowing decimal value, uses the signed 32-bit [Java string hash](https://docs.oracle.com/en/java/javase/21/docs/api/java.base/java/lang/String.html#hashCode()). An explicitly blank `level-seed` selects a random value. Omitting both properties retains the default of `1`. Circuit does not read multiline property continuations.

Use `seed` in the console to check the saved value. With player rules and local commands enabled, `/seed` sends the value to the requesting player. A saved world keeps its original seed even when the configured value changes.

For either supported version, add these lines to a new world's Circuit configuration. Keep the JSON on one line. This example places bedrock at Y −64, dirt at −63 and −62, and a grass block at −61.

```properties
level-type=minecraft:flat
generator-settings={"biome":"minecraft:plains","lakes":false,"features":false,"structure_overrides":[],"layers":[{"block":"minecraft:bedrock","height":1},{"block":"minecraft:dirt","height":2},{"block":"minecraft:grass_block","height":1}]}
```

Provide each setting once and omit `floor-y`. A nonempty stack requires the five fields shown, with one fully qualified biome name from the selected version, disabled features and lakes, and an empty structure list. JSON object fields can appear in any order. The value is limited to 128 KiB. Noise terrain and structure generation are outside this option.

For example, use `"biome":"minecraft:desert"` for a desert in every overworld section, including the air above the surface. This setting controls the biome stored in Anvil and advertised to clients. It does not enable biome-specific features or mob spawning. Other dimensions keep their existing selection. Non-plains worlds require a client with the standard registry layout. Supply the matching unmodified `--vanilla-jar` to serve clients that do not share core. A connection using the minimal layout is refused before creating a player or issuing tickets.

List layers from bottom to top. Each layer needs a positive integer `height` written in decimal digits and a `block` with the `minecraft:` prefix. Blocks use their default states. An `air` layer can create a gap. The top layer must be solid, with at least two blocks of space above it. On both versions the total height limit is 382 blocks.

Both releases accept `stone`, `glass`, `obsidian` and `grass_block` and 206 ordinary solid blocks, including `bedrock`, `dirt`, `sandstone`, `cobblestone`, planks, wool, concrete and many ores. Ordinary layers use single-state opaque cubes with full collision, no block entity, no light emission, no gravity or random ticks, and no special block encoding. Only dead coral blocks qualify in the coral family. For example, `minecraft:waxed_cut_copper` is accepted and `minecraft:cut_copper` is rejected. This covers initial terrain. Later block interactions and drops have their own support limits.

### Empty overworld

To start at (8.5, −64, 8.5) with no generated blocks, use the following settings.

```properties
level-type=minecraft:flat
generator-settings={"biome":"minecraft:the_void","lakes":false,"features":false,"layers":[]}
```

The example has no platform under the spawn position. Set `"features":true` in that same zero-layer preset to start on a 33 × 33 stone platform with a cobblestone center at (8, −61, 8). The spawn position is (0, −60, 0). Each new column generates only its own portion. Removing part of the platform and revisiting the column preserves the edit. The platform uses server metadata version 9 and requires a reader supporting that version. A completely empty preset keeps version 8. Switching features on an existing world is rejected.

The [Anvil conversion API](VOID_PRESET.md) preserves this generator. The optional `"structure_overrides":[]` is preserved when supplied. A positive layer list in the same biome continues to generate blocks. Leave out `floor-y` and use the standard client registry layout as for other non-plains worlds. Existing columns retain their edits. Reopening without generator settings restores the saved choice. Supplying a different layer list or changing the presence of the structure list conflicts with that choice.

### Trees on a flat surface

A layered preset with `"features":true` requires an explicit data pack, an empty structure list and a top layer of dirt. The selected biome must have exactly one vegetation feature and no other decorations. Use a single `minecraft:heightmap` placement with `WORLD_SURFACE_WG` to root each tree at its column origin. To scatter the roots, put `{"type":"minecraft:in_square"}` immediately before the heightmap. The seed and the coordinates of the root column determine the offset, even when a neighboring column loads first. Circuit accepts straight trunks of fixed or seed-dependent height, fancy or blob foliage, simple providers for upright oak or birch logs and unmodified oak or birch leaves, and no decorators. For `minecraft:blob_foliage_placer` set `radius` to 2, `height` to 3 and `offset` to 0. Corner placement uses the tree's seed, including for fixed-height trunks. Other placement or feature combinations fail at startup.

For several attempts per column, use the following placement list. For a fixed count, use an integer from 0 through 256. Zero leaves the surface bare. One has the same effect and save format as omitting the count. Each attempt continues the column's random sequence, even if two roots coincide. Overlapping foliage uses the nearest connected log. The count requires `minecraft:in_square` and cannot be combined with a rarity filter. Fixed counts other than one use server metadata prefix 20 and grove algorithm 6. Keep the same count when reopening the world.

```json
[
  {"type":"minecraft:count","count":4},
  {"type":"minecraft:in_square"},
  {"type":"minecraft:heightmap","heightmap":"WORLD_SURFACE_WG"}
]
```

To draw a count once per column, replace the first placement entry with either of these objects.

```json
{"type":"minecraft:count","count":{"type":"minecraft:uniform","min_inclusive":0,"max_inclusive":6}}
```

```json
{"type":"minecraft:count","count":{"type":"minecraft:weighted_list","distribution":[{"data":0,"weight":2},{"data":5,"weight":3},{"data":1,"weight":7}]}}
```

The first example gives each count from zero to six the same chance. In the second example two of twelve draws on average leave the column without roots. Neighbouring crowns can still reach it. Use integer counts from 0 through 256, at most 257 entries and positive integer weights totalling at most 2,147,483,647. The server draws before horizontal offsets even with one entry. Keep the provider and list order unchanged when reopening a world. The server checks the original pack fingerprint before restoring the world.

To grow fewer trees, start the placement list with `{"type":"minecraft:rarity_filter","chance":3}`. Each candidate column gets a one-in-three chance of a tree before any horizontal offset. Use a positive integer up to 2,147,483,647. Even a chance of 1 draws a random value, so adding this filter can move trees. Place any `minecraft:in_square` modifier after the filter and before the heightmap. Changing the chance or the order changes the saved generator.

Each column receives its part of every touching crown, including the leaves of trees rooted in columns that have never loaded. The initial spawn is one block above the highest block at (0, 0), including leaves from a nearby tree. The saved placement policy protects existing worlds from a change in root positions. Leaves start with their final distance from a log. This omits the transient decay distances and scheduled leaf updates seen during initial generation on the reference servers. Generator data stays separate from edits. Use the same data pack stack on every open. The minimum trunk height is three blocks for fancy foliage and four for blob foliage. The maximum height, including both optional increments, is 16. Set the two nonnegative integer bounds on the straight trunk placer with `height_rand_a` and `height_rand_b`. A tree has the same height whichever side of the border loads first. For fancy foliage, native saves use server metadata version 10 for fixed trees at the column origin, 11 for varying heights and 12 for scattered roots. Flat blob trees add a version 18 prefix to the seeded tree record. For [Anvil conversion](PERSISTENCE.md), select a single directory pack containing exactly the dry plains biome, placed feature and configured tree. Use the same pack, flat layers and enabled features for import. Keep the original native and Anvil worlds until you have checked the result.

### Custom terrain profiles

A data pack can define a vertical or seeded spatial profile for the overworld. Set `data-pack` to the directory or ZIP and use its world preset ID as `level-type`. For example, a pack defining `data/lab/worldgen/world_preset/hollow.json` can use

```properties
data-pack=packs/shelves
level-type=lab:hollow
generate-structures=false
omit-pristine-columns=true
```

The preset must use a named noise settings file. A fixed plains biome works with both kinds of profile. The density expression may use height gradients, arithmetic and references to other supported functions. Surface rules can change the original solid layers above and below cavities. The [test pack](../tests/support/density_pack.hpp) shows the supported fields. A vertical profile repeats at every X and Z.

For these new worlds, `minecraft:blend_density` passes its `argument` through unchanged, `minecraft:blend_alpha` is one and `minecraft:blend_offset` and `minecraft:beardifier` are zero. Conversion with a custom generator refuses saved legacy blending, below-zero retrogen and structure records, including records in incomplete chunks. Keep those worlds with their original generator.

A spatial profile uses named noise resources under `worldgen/noise`. The seed and absolute coordinates determine the density, including across chunk borders. The `minecraft:flat_cache` function evaluates its argument at Y=0, once at the minimum X and Z of each 4 × 4 area aligned to the global grid. This also applies below Y=0 and across negative chunk boundaries. The `minecraft:cache_once` and `minecraft:cache_all_in_cell` wrappers preserve the input value. Use `minecraft:cache_2d` only for a height-independent field.

Use `minecraft:above_preliminary_surface` to restrict a material to the upper part of a spatial profile. Supply the initial density in `noise_router.initial_density_without_jaggedness` and a `minecraft:surface` noise. At each shared corner, the sampler descends in vertical cell steps to the first density above 0.390625. A missing crossing makes the condition fail wherever the corner contributes to the interpolated height. The local threshold is that height rounded down, plus the signed surface thickness minus eight.

Use `minecraft:hole` with a pack-defined `minecraft:surface` noise to target columns with zero or negative surface thickness. This condition selects a column independently of solid runs, water and the current Y coordinate.

Use `minecraft:steep` to test a north- or east-facing drop of at least four blocks between opposite neighbours. The test uses the surface heights before material replacement. At a chunk edge the missing side uses the edge height, even if an adjacent chunk is already loaded.

To vary surface thickness, supply explicit `minecraft:surface` and `minecraft:surface_secondary` noise definitions in the pack. The first is required for `add_surface_depth` or a nonzero `surface_depth_multiplier` in height and water tests. The second is needed only when `secondary_depth_range` is nonzero. Samples use absolute X and Z and are shared by all solid runs in that vertical stack.

A spatial surface can use `minecraft:vertical_gradient` between two increasing anchors. At or below the lower anchor the condition succeeds. At or above the upper anchor it fails. Between them, the world seed, random name and absolute block coordinates determine the transition. The same name and coordinates reuse the same draw across rules, chunk visits and restarts.

Use `minecraft:old_blended_noise` for terrain that blends two relief fields with a third, lower-frequency selector. Set `xz_scale`, `y_scale`, `xz_factor` and `y_factor` between 0.001 and 1000, and `smear_scale_multiplier` between 1 and 8. The bounds are inclusive. This field uses the saved seed and needs no named noise resource. Place it inside `minecraft:interpolated` to sample the configured cell grid. The preset still requires `legacy_random_source` to be false.

With `weird_scaled_sampler`, the density at `input` selects a scale in `type_1` or `type_2`. The sampler divides all three block coordinates by this scale, takes the absolute value of the named noise there, and multiplies the result by the same scale. A constant input still produces a three-dimensional field.

A spatial graph can use `minecraft:spline` with a constant or a coordinate and ordered points. Each point specifies a location, a derivative and a number or another curve. Locations must increase after rounding to single precision. The first and last slopes also determine the values outside the control points. See `terrace()` in the test pack for nested curves of a height gradient and two named noises. Positive samples become the specified solid block, and other samples become air. Select a modern random source and a sea level at the bottom of the world. For dry terrain the surface sequence can use stone depth on either side of a cavity, vertical anchors, the current biome, inversion and inclusive noise thresholds. Both threshold bounds must be present, and the pack must supply the named noise. Each branch sees the original stone depths. If a branch selects no material, processing continues at the next rule. The origin must have a surface with two free blocks above it. The `spatial()` example in the test pack creates ridges with `level-seed=835017`. The `strata()` example uses `level-seed=-1840961412` for arches with different ceiling and surface materials. A spatial surface also works with a uniform vertical shape. These profiles exclude carvers and structures. The built-in overworld preset is not supported.

A spatial profile can place one configured tree feature on suitable ground. See `forest()` in the test pack. Choose `WORLD_SURFACE_WG` for the top of the original surface, including water, or `OCEAN_FLOOR_WG` for the ground beneath it. A submerged trunk replaces source water. Leaves keep the water they occupy. An optional `minecraft:surface_water_depth_filter` immediately before the heightmap accepts depths up to and including `max_water_depth`.

Circuit evaluates attempts in seed order within each source chunk. An earlier crown can satisfy the depth filter for a later tree without changing its rooting height. Every destination chunk receives the part of each nearby tree that falls inside it. The result is independent of which neighbour loaded first, including after eviction. On a Java server a crown from another chunk can affect a later depth check, so approaches from opposite directions can produce different trees. Circuit makes one repeatable choice and keeps differing imported trunks on disk. The generated leaf distances use the settled canopy. Imported distances and pending updates can differ.

Set `ore_veins_enabled` to `true` in a spatial profile to generate iron and copper veins. Supply the three density expressions `vein_toggle`, `vein_ridged` and `vein_gap` in the noise router. Positive toggle values select copper between Y 0 and 50, negative values select iron between Y −60 and −8. A vein may contain granite or tuff, ore, and raw metal blocks. Veins preserve holes and fluids. The material at each position depends on the seed, including when the column is regenerated after unloading. This setting controls large veins separately from placed ore features.

For smaller deposits, put a common ordered list of named placed features at index 6 of every selected biome's `features` array. Each feature refers to a named `minecraft:ore` or `minecraft:scattered_ore` configuration. Use a `block_match` target or a resolved `tag_match` target and an opaque single-state result. Placement supports a fixed count, rarity filter, horizontal `in_square` spread, a required height range, and a biome filter in that order. Heights can be fixed, uniform or trapezoidal within the dimension. The reader checks size, placement cost, target conflicts and resource references before opening the world.

A partially exposed deposit can consume different random draws when another source has already replaced some of its host rock. Circuit uses a fixed neighbourhood of earlier placements relative to each source. Reversing exploration order therefore leaves the generated layout unchanged. Imported Java worlds can have a different layout. With `omit-pristine-columns=true`, Circuit stores columns whose block contents differ from its reconstruction. The same setting applies to deposits under tree cover.

With `aquifers_enabled` set to `false`, a spatial preset can fill empty cells below `sea_level` with source water or lava. The default fluid must have level 0. The first dry Y may range from −64 to 320. Below the lower of −54 and sea level, empty cells contain lava even in a water preset. A `minecraft:water` surface condition can test the original fluid line with an offset and optional stone depth. Use a surface depth multiplier of zero. These settings do not implement local aquifers. Water and lava remain unavailable as flat layers. Changes and scheduled fluid ticks are saved even with `omit-pristine-columns=true`.

For a spatial world, `biome_source` can instead select a different fixed biome, `minecraft:checkerboard` or an explicit `minecraft:multi_noise` list. Supply each selected biome under `data/minecraft/worldgen/biome` using a registered name, a dry definition, empty spawners and eleven feature lists. Leave all lists empty for bare terrain. Use the standard client registry. For example, this source alternates one-chunk squares across the origin.

```json
{"type":"minecraft:checkerboard","scale":0,"biomes":["minecraft:plains","minecraft:desert"]}
```

For a forest boundary, add the same named placed tree feature to the vegetation list (index 9) in each wooded biome. Keep the other lists empty. End its placement sequence with a biome check after the heightmap.

```json
[
  {"type":"minecraft:count","count":5},
  {"type":"minecraft:in_square"},
  {"type":"minecraft:heightmap","heightmap":"WORLD_SURFACE_WG"},
  {"type":"minecraft:biome"}
]
```

The biome check samples the first free position on the chosen heightmap. A crown can extend into a neighbouring biome that has no trees of its own. Without the final check, a feature present in a nearby biome can also plant outside it. Each wooded biome must use the same placement. Keep the original pack when using `omit-pristine-columns`. Recovery checks both the regenerated canopy and the biome cells before applying saved edits.

For a multi-noise list, define temperature, humidity, continentalness, erosion, depth and weirdness as points or closed intervals. The corresponding router channels are `temperature`, `vegetation`, `continents`, `erosion`, `depth` and `ridges`. Matching compares squared distances to the intervals plus the squared offset. New worlds retain the previous winner on a tie within a chunk. The first choice in each chunk uses declaration order, as do all ties in older version 16 worlds. Raw biome cells cover 4 × 4 × 4 blocks. Built-in parameter presets remain unsupported.

A `minecraft:biome` surface condition can choose a different material on each side of a boundary. To resolve an individual block, Circuit uses the world seed and the eight neighbouring cell centres. It samples a one-cell margin directly from the preset, so a boundary can cross a chunk edge even when the adjacent chunk has never loaded. The stored and transmitted biome cells retain their original four-block resolution.

Leave out `floor-y`, `generator-settings` and built-in experiments. On restart, keep the same pack contents and order. You can omit the preset ID once the world is saved. Circuit checks the pack fingerprint, the generator type and the spawn height before replaying any edits. Native saves can omit matching untouched columns for both profiles. For Anvil interchange see [custom generator packs](#custom-generator-packs).

## Saves and entity IDs

Set `omit-pristine-columns=true` to skip individual terrain files for overworld columns that match the selected generator exactly and have no additional column data to save. The server keeps the information needed to reconstruct each column, including its position and load state, and stores one copy of any shared flat rows. For spatial terrain, it keeps a SHA-256 digest for each omitted column and checks it against the regenerated blocks at startup. Reopening requires the same data pack even if you turn this option off. A changed column normally retains its own file. For supported tree presets with pending species-specific leaf updates, the server can instead save the exact queue, changed distances and positions of missing leaves in the index. Under v15, leaf distances and explicit removals can stay in this index after the final scheduled update. A leaf removed near a border stays absent even if its tree's trunk loads later. The server keeps the observed differences regardless of whether they came from a player or from generation order. Cutting a log or changing the ground still requires a full column. If a column later matches the generator again and has no other state, it can share the terrain again. This works with the stone floor, layered and empty presets, and supported custom density profiles. A size limit bounds the work during recovery. Extra columns use regular files. It does not change Anvil export.

For a v15 spatial world, pending updates to generated water or lava sources can share the index with leaf updates. A waterlogged leaf can carry both updates. When a tree displaces a water source, the server checks the original water and the generated log or soil before saving the pending water update in the index. Both queues keep their timing and order. A flowing block, an unexplained target or an altered surface keeps its column file. Recovery needs the original data pack.

Trees in supported spatial presets use the seed and the original ground on both sides of a boundary. Loading a neighbour later cannot replace an existing tree. Circuit preserves observed differences in imported worlds, including missing leaves. An imported trunk that differs from the generator keeps its full column.

With `player-rules=v15`, generation 12 can also keep empty Nether and End columns in the index. These records explicitly store empty space. Any block, biome override, local entity or scheduled update still requires a column file in those dimensions.

**Back up your stopped world before enabling this option.** A compact generation uses a [new index version](PERSISTENCE.md#column-generations) that older servers cannot read. You can reopen it with the current server regardless of the setting. Turning the option off writes full columns at the next checkpoint. The server retains the previous generation for recovery, so a change in disk use can take more than one save to appear.

When columns change, the server can write immutable files before an automatic save. It starts up to 400 ticks early, or halfway through a shorter interval. The simulation stays on one thread. A preparation warning leaves the scheduled save in place. That save checks the current contents and can still fail if the directory cannot be written. The manifest and input log determine the recovery point. An individual column file outside the manifest does not establish a save.

The server takes exclusive ownership of the world directory. Start with an empty or missing directory. A nonempty directory must contain a Circuit manifest. Keep unrelated files, links, subdirectories and Java world data elsewhere. It writes inputs before advancing each tick. A [column generation](PERSISTENCE.md#column-generations) reuses unchanged columns and records a consistent index of all saved columns. Opening a first-generation world for play upgrades the directory layout in place. Back up the entire directory before the first open. After an interruption it restores the latest usable checkpoint and replays the durable log. For a shorter window of potential data loss, set `log-sync-ticks=1`. Reopening a world with pending log entries requires the data packs used to record them.

If the first save is interrupted before the server publishes a manifest, it can leave files in a new directory. The server refuses to adopt that directory. Keep it intact, check the configured path, then use a fresh empty directory for a new world. For an existing world with a missing manifest, restore a complete backup.

The default rule set is v12 with checkpoint format 53. For persistent entity UUIDs, choose a distinct nonzero, lower-case namespace UUID for a new world and pass it with `--entity-namespace`. This selects v13 and format 54. Keep the UUID with the world's backup records and provide it on every open, including exports. This option cannot convert an existing v12 world. Back up the original before testing any different server build.

## Persistent player trial

For a **new** player world, select the rule set with either the configuration file or the command line. `player-rules=true` and `--player-rules` keep v14. Use `player-rules=v15` or `--player-rules=v15` for v15. Both need a stable `entity-namespace`. The world directory records the choice at creation. Keep the same rule set and namespace on each open. There is no in-place switch between these histories.

With v15 on either version, use a tool in either hand on the block you want to change.

- Use an axe to strip logs, wood, stems, hyphae and bamboo blocks. It keeps the original axis. On copper, an axe removes wax first and scrapes off one stage of oxidation per subsequent use. Apply honeycomb to wax the block. If a shield in your off hand gets in the way of a main-hand axe, sneak while using the axe.
- Use a hoe on dirt, a grass block or a dirt path to make farmland. Coarse dirt takes two uses, one to turn it into dirt and another to till it. A hoe also turns rooted dirt into dirt from any side, even under a solid block. It drops hanging roots when `doTileDrops` is enabled.
- Use a shovel to make paths on dirt, grass blocks, coarse dirt, rooted dirt, podzol or mycelium. You can also extinguish a lit campfire or soul campfire with a shovel.

For ordinary tilling and path making, leave air above the block and click its top or side. In survival, a successful use wears the tool or consumes one honeycomb.

Right-click a piece of armor, a turtle shell or elytra in either hand to wear it. A single piece swaps with the one you have on. In creative mode an empty equipment slot receives a copy. With the matching server data loaded, Curse of Binding prevents a survival player from removing the worn piece this way.

The `equippable` command example above gives a stack of three stone blocks. Using the stack equips one block as a helmet. In survival it takes one from your hand and returns any previous helmet to your inventory. The helmet drops if your inventory is full. In creative mode the stack stays intact and an old helmet with no room in your inventory disappears. In Java 1.21.8 an explicit `allowed_entities` list must include the player for this action. Java 1.21.4 ignores that list when a player equips an item by hand.

With v15, a player can draw a bow in either hand and release it at a player or a supported farm animal. The bow uses arrows in the other hand first, then the hotbar and inventory. The server checks the active hand, game mode and arrows again when you release. A raised shield can deflect an incoming shot from the front. A missed arrow can stick in a block. Walk up to it after it stops shaking to pick it up if there is room.

Load the matching server data pack for spectral arrows, tipped arrows, marked stacks or bow enchantments. Infinity still requires an arrow outside creative mode. It preserves ordinary arrows but consumes spectral and tipped arrows. A creative shot or an arrow with the intangible projectile marker cannot supply a free item to a survival player. An unsupported component on the preferred stack prevents a shot even if another slot contains ordinary arrows.

A colored tipped arrow loses its potion and other components after 600 consecutive ticks embedded in a loaded block. A restart resets that timer while the arrow still expires after a total of 1,200 embedded ticks. A spectral arrow keeps its identity. The bow trial does not cover crossbows, dispenser shots, every enchantment combination, all status effects or all entity types.

Under v15, dropped items can cross ordinary End portals in either direction. An item moves on its next eligible turn. A crash and log replay preserve a pending transfer. A normal stop cancels a pending transfer and keeps an active cooldown. Returning items use the saved world spawn. This feature does not implement player portal travel, gateways or natural End terrain.

Under v15 a player can bind a bed in the overworld during the day or at night. Both halves select the pillow. A daytime interaction also gives the sleep warning. At night a sleeper occupies both halves of the bed until leaving, losing the bed, dying or disconnecting. The sleep count excludes spectators. Once enough players have completed 100 ticks of sleep, they wake together. The `playersSleepingPercentage` rule sets the threshold. A frozen daylight cycle preserves the current time. Weather clearing follows `doWeatherCycle`.

In the Nether, use glowstone to add up to four charges to a respawn anchor. Use the charged anchor without adding fuel to bind it. A successful death respawn consumes one charge. Returning from the End can use the point without spending a charge. If the point is missing, empty or blocked, the player loses the binding and falls back to the world spawn. Forced points may be in midair. Circuit requires the destination and its loading margin to fit the world border and the player's height to fit the movement limits.

Using a bed outside the Overworld or triggering a charged anchor outside the Nether causes an explosion. It can injure players and start fires. A wall can stop the push while leaving some damage. Water directly above the anchor or a neighboring water source can protect the surrounding blocks. Side flows also protect them when they contain at least two units of water and the block below that flow contains no water. Players in range can still take damage.

Bed safety does not yet account for nearby hostile mobs. Exact ignition patterns, flying-player impulses and the full range of possible stand-up collisions still need verification. Keep a backup before trying v15 in an existing world.

For a new v14 world, pass **both** `--player-rules` and `--entity-namespace` to select v14 and checkpoint format 55. Generate a namespace once for each world. In this example, replace the sample UUID with your own. Keep both options unchanged on every restart. The three rule sets use distinct save histories, so changing these flags cannot upgrade a save.

```bash
"$server" --serve --offline --game-version java-1.21.8 --world "$PWD/worlds/player-trial" \
  --player-rules --entity-namespace 63f9ab5a-38ea-4024-b27d-e4754881f540
```

The server restores a living overworld player's position, rotation, selected hotbar slot, game mode, inventory, health and hunger. The configured game mode applies to new players. A saved creative player keeps creative mode even if you later change the configuration to survival. Offline identities can be impersonated, so use only trusted connections.

Movement goes through the simulation's distance, loaded-column and collision checks. A rejected position sends the player back to the last accepted location. A block action submitted together with a position change may need a retry after the move resolves. If a player reconnects before the last movement has been checked, the new session waits for confirmation of the final position before accepting movement or block interactions. The chosen hotbar slot survives disconnects even when a move is rejected.

The death screen persists across disconnects. New players and respawns use the world's `spawnRadius` rule, initially 10. The server checks up to 16 loaded columns within a radius capped at 64 and falls back to the world spawn. Set `game-rule.spawnRadius=0` in a new world's configuration to use the center. Inventory and experience follow the world's death rules. The server supports spectator sessions in the overworld and refuses players saved in another dimension. Keep a backup of your trial world.

### Bottles, buckets and cauldrons

With v15 on either release, use a glass bottle on a water source to fill it without removing the source. A full hive or bee nest gives a honey bottle and resets its honey level. Collecting honey costs one glass bottle even in creative mode. Shears collect three honeycombs instead when block drops are enabled. This trial covers harvesting a full block. It does not simulate the bees inside it.

Use a bucket to collect or place water, lava or powder snow. Water poured in the Nether evaporates. To use a cauldron, release the sneak key first.

- A filled bucket replaces the contents of a cauldron. An empty bucket can take lava or a full measure of water or powder snow. Water directly above the rim prevents pouring lava or powder snow into the cauldron.
- An ordinary water bottle adds one level to an empty or partly filled water cauldron. A glass bottle takes one level. Load the matching server data to use bottled water.
- One level of water washes dye from a supported item, removes the last pattern from a banner or clears the color of a shulker box. The box keeps its contents.
- Use a water bottle on the top or side of dirt, coarse dirt or rooted dirt to make mud. In adventure mode the bottle needs placement permission for the dirt. Filling or emptying a cauldron does not need that permission.

A burning player, dropped item, supported farm animal or endermite can use up a level of water or powder snow by touching it. Any remaining powder snow turns to water. In Java 1.21.4 the body must reach the liquid. In Java 1.21.8 touching the wall can count, and players nearby can hear the fire go out. A lava cauldron can burn a player or destroy a dropped item without lifting it like flowing lava.

### Spawn eggs

With v15 and the current chunk projection, use a cow, pig, sheep or chicken spawn egg in either hand in the Overworld. Click the top of a block to place an adult on it, or use the egg directly on a water or lava source to place the animal in that cell. The source stays in place. Endermite eggs also work in the Nether and the End. Peaceful difficulty removes endermites on their next turn.

Use the matching egg on an adult or young farm animal to create a baby at its feet. A lamb inherits the parent's wool color. In Java 1.21.8 a calf, piglet or chick inherits its parent's variant. Adults placed in the world use the local climate on this version. Sheep colors are sampled from an estimate based on observations in plains, desert and snowy plains.

Use one of the four farm animal eggs on a configured Overworld spawner to change its species. Both releases keep its current delay and other settings. Java 1.21.4 still requires a block change when replacing the configuration by command. A plain spawner with no supported configuration cannot be changed this way.

Survival players spend one egg per successful use. Creative players keep the stack. Adventure players can still use matching eggs on farm animals. Plain eggs, inert custom data and use cooldowns are supported. A custom cooldown starts on direct liquid use. Entity data overrides and custom names are outside this trial.

### Spyglasses, goat horns and cooldowns

With v15 and the current chunk projection, hold a spyglass in either hand. Nearby players hear you raise and lower it. Switching away from the main hand ends the view silently. A full use lasts 1,200 player ticks.

With the matching server data loaded, blow a goat horn to play its instrument for nearby listeners. A plain horn plays Ponder for seven seconds. Removing the instrument leaves this sound in Java 1.21.4 and silences the horn in Java 1.21.8. The horn starts its cooldown when the sound begins. Putting it away early leaves the rest of that cooldown in place.

The two hands share cooldowns. For example, give both a snowball and an egg the component `use_cooldown={seconds:2.5f,cooldown_group:"example:throws"}`. Throwing either blocks the other for 50 player ticks. A world freeze lets these timers keep counting. Changing dimensions preserves them. Respawning after death or reconnecting clears them.

A custom cooldown starts when you throw an item, fire a bow, put on equipment, finish eating or drinking, or lower a spyglass. A horn applies the custom duration again if you finish playing it. Each timer counts its first tick immediately. Releasing a bow without shooting or interrupting a meal costs no cooldown.

### Throwing items

Use v15 and the current chunk projection on either release. Throw with either hand. Survival and adventure players spend one item per accepted throw. Creative players keep the stack.

- Snowballs and eggs can hit players and the supported animals. Eggs sometimes hatch one or four chicks. In Java 1.21.8 a blue egg produces cold chicks and a brown egg produces warm chicks.
- A bottle o’ enchanting breaks into 3 to 11 experience points, even with `doMobLoot` disabled. In Java 1.21.8 the orbs appear a quarter block away from the point of impact.
- An ender pearl takes you to the last position it occupied before impact. By default, both hands share a 20-tick cooldown. Landing can cost five health points and can spawn an endermite. The `fallDamage` rule controls the landing damage. Endermites can chase and bite players and disappear in peaceful difficulty.
- A pearl in flight can bring you back from another dimension. If you disconnect, a saved flight can resume when you return. With `enderPearlsVanishOnDeath` enabled, death can end the flight. A dead or sleeping player cannot land a pearl.

For splash potions, load the matching server data. With local commands enabled, try `/give @s splash_potion[potion_contents=swiftness]`. A direct hit gives full strength. Other nearby players, cows, sheep, pigs, chickens and endermites may receive a weaker effect. Java 1.21.4 measures distance from the impact to the target’s feet. Java 1.21.8 uses the gap between the potion and the target’s hitboxes. A timed effect with 20 ticks or less left after scaling does not apply.

Splash water can put out nearby fires, candles and campfires. It also puts out burning players, farm animals and endermites whose feet are less than four blocks from the impact. The trial covers splash potions and the supported effects. It does not cover lingering clouds, all creatures or every combination of effects and enchantments.

## Data and world tools

Use your own official server jar for the selected release. See [data packs](DATA_PACKS.md) for precedence and supported resources. Repeat the same data options for a server, import or export that uses these packs.

```bash
"$server" --data-report --game-version java-1.21.8 --vanilla-jar /path/to/server.jar
"$server" --compatibility --game-version java-1.21.4
```

Select `--game-version java-1.21.4` for DataVersion 4189 or `--game-version java-1.21.8` for 4440. Interchange covers the [supported overworld subset](PERSISTENCE.md#anvil-import-and-export) of the matching version. Stop both servers before conversion. Use a copy of the Java world and separate, non-overlapping destinations. Import accepts an empty or missing directory. Export requires a missing destination and an unused sibling path ending in `.partial`.

```bash
"$server" --import-anvil /path/to/java-copy --world "$PWD/worlds/imported"
"$server" --export-anvil /path/to/new-java-world --world "$PWD/worlds/imported"
```

With `--player-rules=v15` and a world namespace, add `--activate-passive-spawners` to `--import-anvil` to run simple overworld cages for cows, white sheep, chickens and pigs. The option accepts complete records with a single unmodified species, one matching alternative of weight one and no extra components. It rejects incomplete or unsupported cage data even if substitution is requested. The default keeps the original data without ticking the cage. Turning on ambient spawns is unnecessary. A configured cage retains its delay on export. Finish pending block actions first. Export of live animals is still unsupported.

With v15, Anvil import and export preserve the world default mode in `level.dat` (`Data.GameType`, an integer from 0 through 3). If no mode has been set, the server exports the configured `game-mode`. Starting play reapplies the server configuration. Recovering or exporting a stopped world does not start play. Personal modes belong to player records and are separate from this field.

The importer reports unsupported content. Opting into `--substitute-unsupported` can replace blocks and discard unsupported entities or items. Review the report. Export covers a subset of saved state and leaves lighting and heightmaps for the game to compute. Anvil conversion does not transfer player profiles. Keep the original world.

### Custom generator packs

A vertical or spatial density preset can travel with a world. Use a single, self-contained directory pack with standard `pack.mcmeta` and JSON worldgen resources. Set `data-pack` and `level-type` in the configuration file. For example, with the `lab:hollow` preset above, run these commands on stopped worlds.

```bash
"$server" --config shelves.properties --world worlds/shelves --export-anvil worlds/java-copy
"$server" --config shelves.properties --world worlds/returned --import-anvil worlds/java-copy
```

Export includes the external worldgen JSON under `datapacks/`. It keeps the original `pack.mcmeta` bytes for a plain pack with just the matching `pack_format` and a string description. For other supported metadata it writes a fresh description for the selected release. Keep the pack directory name and resources unchanged. Import checks them against your configured pack and restores the seed from the Java world before generating new columns. A changed spawn or heading, an experiment, a mismatch in the generator or a different fixed biome stops conversion. Archive packs, overlays, filters, links and packs with additional resource kinds are outside this conversion path.

### Built-in experiments

For either supported release, select one of `minecart_improvements`, `redstone_experiments` and `trade_rebalance` when creating a world or importing an experimental Anvil world. Use the unmodified server jar of the same release. Set the name once, either in the file or with `--builtin-pack`. Server and conversion commands refuse external packs with this option.

```bash
"$server" --serve --offline --vanilla-jar /path/to/server.jar --builtin-pack trade_rebalance --world "$PWD/worlds/trade"
"$server" --export-anvil "$PWD/worlds/trade-copy" --world "$PWD/worlds/trade" --vanilla-jar /path/to/server.jar
"$server" --import-anvil "$PWD/worlds/trade-copy" --world "$PWD/worlds/trade-imported" --vanilla-jar /path/to/server.jar --builtin-pack trade_rebalance
```

Stop the server before exporting. When you restart or export a Circuit world, supply the same jar. Circuit restores the selection from the save. It refuses a different experiment, a change from a regular save to an experiment, or an import without a matching selection. Checking `--data-report` has no effect on the world.

The selection controls the [data stack, feature flags, client registries and Anvil identity](DATA_PACKS.md#inspecting-a-built-in-experiment). Experimental gameplay is incomplete. In particular the minecart speed rule cannot be changed and experimental redstone behavior is unavailable. Use a copy of your world.

## Trace fixtures

The server's fixture commands exercise the strict runtime. The separate `circuit-fixture` program uses the sequential oracle. A recording made by either tool describes Circuit's own behavior. Only independently observed traces can establish compatibility. Choose one fixture command per invocation. You may repeat `--check-fixture` to test several files. For `--diff-fixtures`, the optional `--tolerance` accepts a finite value from 0 through 1 block.

```bash
"$server" --check-fixture tests/fixtures/harness-1.21.4/lever_attachment.ctrace
"$server" --record-fixture tests/fixtures/skeletons/hopper_chain.ctrace --output /tmp/hopper.ctrace
"$server" --diff-fixtures /tmp/hopper.ctrace tests/fixtures/reference/hopper_chain.ctrace
```
