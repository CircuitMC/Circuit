# Running a server

Circuit can run a local, single-threaded simulation for Java Edition 1.21.4 or 1.21.8. Each process serves one version. Offline login accepts unverified identities. Keep the server on loopback or an isolated test network.

The default login mode checks player sessions with the official session service over HTTPS. The server also reads the official player certificate directory over HTTPS after successful verification, sharing the result across logins for one hour. Connected players may renew their chat keys later than that: the last directory a login read stays in force until the next one replaces it. The server needs working DNS, trusted system certificates and outbound HTTPS for this mode. A failed lookup denies login. Use `--online` to override an offline configuration file. Account verification does not establish a signed chat session.

The examples below use `--offline` for isolated tests. Keep verified and offline saves separate because the same name can correspond to different player UUIDs.

### Access lists

The console accepts `op`, `deop`, `kick`, `ban`, `ban-ip`, `banlist`, `pardon`, `pardon-ip`, `whitelist` and `setidletimeout`. Its replies are the English texts of the official server log. Operators in play read what the console changed, here as well as with the `tick` and `save` commands and at the end of a sprint, unless `broadcast-console-to-ops=false` or the `sendCommandFeedback` game rule is off.

`ops.json`, `whitelist.json`, `banned-players.json`, `banned-ips.json` and `usercache.json` have the official format, so they can be copied from and to an official server. They are in the server directory when Circuit runs with [`--properties`](#official-serverproperties) and in the Circuit world directory otherwise. The first start creates the missing ones. A server without either directory keeps its lists in memory. A server that moves to `--properties` does not read the lists in its world directory any more. It names those that still have entries at the start, so that you can move them. Edit the files only while the server is stopped. `whitelist.json` is the exception: `whitelist reload` reads it again.

- Entries without a usable `uuid` (with dashes) or name are dropped at the next start. A missing operator `level` counts as 0, one above 4 as 4.
- A broken `ops.json` or `whitelist.json` is reported and starts as an empty list. A broken operator file is replaced by an empty one. A broken ban list stops the start, because an empty one would admit the banned.
- `whitelist reload` with a broken file reports the error in the log and leaves the whitelist empty.
- `usercache.json` remembers the last 1,000 names for a month each, so that commands find players who are offline. Circuit requests a background write with each save and at every autosave interval, also after `save-off`. A write already in progress leaves later changes for the next request or shutdown. After a crash, a player who first joined since the last completed write is unknown until the next login. In offline mode a command takes an unknown name in lower case, as on the official server, so `ban Bob` then bans `bob` and not Bob. With verified logins a name that is neither there nor on a list is unknown: Circuit does not ask the account service for it.

With `enforce-whitelist`, everyone in play who is not on the whitelist leaves after `whitelist on`, `whitelist reload`, a successful `whitelist remove` or a successful `deop`. As on the official server, this includes operators, and the last three do it even while the whitelist is off. At login an operator does pass without an entry.

Player names are 1 to 16 letters, digits or underscores. An official server in offline mode also lets in names with other visible characters, which Circuit's commands and saves cannot hold.

A refused login shows the same translated text as the official server. A ban counts before the whitelist, then come address bans and the player limit. Only operators with `bypassesPlayerLimit` in `ops.json` may join a full server.

Without `--properties`, console changes to the whitelist switch and the idle timeout are saved in `circuit-access.json`. Explicit settings take precedence at the next start.

Operator privileges use the verified player UUID. Offline UUIDs can receive operator privileges on loopback listeners only. In offline mode a name does not prove account ownership. Keep offline servers isolated.

## Start and stop

Follow the [build instructions](DEVELOPMENT.md#build) from the repository root. For a first run, choose a new directory for your test world.

```bash
server="$PWD/build/linux/x86_64/debug/circuit-server"
"$server" --serve --offline --game-version java-1.21.8 --world "$PWD/worlds/trial"
```

The startup line prints the bound address, port and recovered tick. The default address is `127.0.0.1` and the default port is `25565`. Pass `--port 0` to choose an available port. Ctrl+C or SIGTERM stops the listeners, drains any remaining disconnects and saves the world. Run the same command again to reopen it. Without a world directory the simulation lives in memory until shutdown.

Use `--game-version java-1.21.4` and a separate world directory for 1.21.4. Circuit rejects a world with a different bundle, rule set or persistent entity namespace.

### Fresh survival world

Use `player-rules=survival` in a Circuit configuration file to create a generated world with persistent players on either release. The bare command above keeps the stone floor because it needs no external files or persistent identity.

Use the official server jar for the release you intend to play. In an empty directory outside the world, generate that release's biome reports once.

```bash
java -DbundlerMainClass=net.minecraft.data.Main -jar /path/to/server.jar --reports
```

Save the following as `survival.properties` outside the world. Replace the example UUID with a new lower-case UUID for this world and set the two data paths. The reports path ends at `generated/reports`. The world directory must be empty or absent.

```properties
game-version=java-1.21.8
world-directory=worlds/survival-1.21.8
entity-namespace=63f9ab5a-38ea-4024-b27d-e4754881f540
vanilla-server-jar=/path/to/server.jar
biome-reports=/path/to/generated/reports
player-rules=survival
```

```bash
"$server" --serve --config survival.properties
```

For 1.21.4, use `game-version=java-1.21.4`, its own jar and reports, a different world directory and a new UUID. For an isolated loopback test you can add `--offline`. Keep the same login mode, UUID, release and data files on restart. Circuit checks the jar, both biome reports and any named `data-pack` paths before writing the first save. If a required file is missing, correct the path and repeat the command. No extra pack is needed for this example.

The shortcut selects the existing [v15 player rules](#persistent-player-trial). Players keep their positions, inventory, health, hunger and progress between logins. Death and respawn follow the world's rules. The jar supplies recipes, loot tables and advancements. Try breaking an oak log by hand, picking it up and crafting planks. Only supported drops, recipes and advancement triggers run. Daylight, weather, natural healing and drops use the regular game rules.

For a new world the shortcut supplies `level-type=minecraft:normal`, `generate-structures=true`, `spawn-monsters=true`, `spawn-water-ambient=true` and `experimental-passive-spawning=true`. Explicit settings take precedence, including the world settings read from [server.properties](#official-serverproperties). You can choose `minecraft:large_biomes` or `minecraft:amplified`, change the seed, or disable individual spawning categories. A [bonus chest](#starting-chest) disables the structure default. If you set both explicitly, choose one. For flat or custom terrain use `player-rules=v15` and select the generator separately.

On restart the saved world supplies the generator and spawning choices you omitted. The shortcut cannot upgrade another rule set or change a saved generator. Keep the configuration with the world's backups.

### The first few days

On both releases the first-day test starts a fresh world at seed `20261223` and sets the shared spawn beside a recorded swamp oak. The player cuts the tree by hand, unlocks planks, makes a wooden axe and stores the spare planks in a chest. The test supplies a chicken, hunger, damage, dusk and rain. A monster has to spawn naturally and reach the client. After death, respawn and a server restart the player can open the same chest.

The later checks start from separate small saves with the materials, creatures or workstations for that activity. They cover mining and smelting, armor and a shield, buckets, sleep, wheat and bread, breeding, fishing, a zombie spawner, enchanting, repairs, a Nether crossing, a trade, riding and recovery of dropped tools. Each uses survival client packets and checks the inventory again after reloading. This leaves some gaps for a player starting empty-handed.

- The farm uses bone meal. The checks do not time a crop grown by random ticks alone. Fishing still lacks the full approach trail before a bite.
- Monsters near a bed keep players out of it, through walls and floors too. Light up the caves below a bedroom.
- The spawner, farmer with a trade, obsidian frame, boat and tame saddled horse are already present in their respective saves. Finding all of them in one generated world remains untested. The periodic passive spawning pass skips horses and donkeys.
- The death check follows the dropped items to recover them. Their precise landing spots after a fatal fall have not been verified against either release.

## Local console

`--serve --console` reads commands from standard input. A terminal or pipe works. This option is independent of the network setting `allow-local-commands`. The default server leaves standard input alone.

| Command | Effect |
| --- | --- |
| `seed` | Print the active world seed. |
| `scoreboard` | Read or manage [objectives and scores](#scoreboards) with `player-rules=v15`. |
| `tick query` | Print the current tick and admitted player count. After a clock control, also show state, pending advances, target rate, sample count and elapsed work in milliseconds. |
| `time query gametime` | Print the simulation tick modulo 2,147,483,647. |
| `tick freeze`, `tick unfreeze` | Pause or resume simulation and cancel pending steps or sprints. |
| `tick step [duration]`, `tick step stop` | While frozen, advance one tick or the requested count at the configured rate. A second request replaces the remaining count. Stop cancels the remainder. |
| `tick sprint duration`, `tick sprint stop` | Run without pacing, then return to the state at the start of the request. Stop ends the sprint early. The command tick adds one advance, so `tick sprint 39t` advances 40 ticks. |
| `tick rate number` | Set a target of 1 to 10,000 ticks per second. The initial value is 20. |
| `save-off`, `save-on` | Pause or resume automatic checkpoints. Manual saves, recovery logging and the final shutdown checkpoint remain active. |
| `save-all`, `save-all flush` | Request a checkpoint and report the saved tick after durable publication. Ticks continue during the write. An open tick or a running save defers the request. A server running without a world directory reports that saving is unavailable. |
| `stop` | Close the listeners, drain outstanding session input and perform the normal shutdown save. |

Durations accept positive decimal numbers in ticks (no suffix or `t`), seconds (`s`, 20 ticks) or days (`d`, 24,000 ticks). Scaling uses single precision. The result rounds to the nearest tick, with ties upward. Counts below one are rejected and large counts saturate at 2,147,483,647. Rate changes affect pacing only. Explicit steps and sprints also run on an otherwise idle server. A completion message follows the final advance and publication of the tick to clients. A scheduled save can still be running. Wait for the saved tick from `save-all` before relying on a new checkpoint.

The timing sample covers simulation-thread work from input processing through output submission. Queries summarize up to 100 completed advances using the mean and nearest-rank P50, P95 and P99. Sprint completion reports the mean over that sprint. These measurements exclude pacing and client delivery time.

Freeze and rate controls are local to the running process. On joining or respawning in the same world, clients receive the target rate, freeze state and remaining step count. A sprint temporarily clears the freeze flag and restores it on completion or cancellation. Clients receive the new state after a successful clock command.

Networking continues during a freeze. Under the [persistent player rules](#persistent-player-trial), a player can milk or feed a supported animal in the overworld without stepping the clock. The server applies the pending actions in order if they include an animal interaction and contain only supported animal uses, movement, sneaking or player resumption. It sends the player the resulting changes to visible inventory slots once per group. Other players see the final equipment when the tick completes.

Under `player-rules=v15`, [scoreboard writes](#scoreboards) can also open or join a frozen group. With the current client view, online players in all three dimensions continue to spend air, tick down effects, recover from hits and take damage while the world clock stays still. Nearby inflated pufferfish can sting, and a lethal hit can use a totem. A player waiting for a dimension transfer, the credits or respawn does not take these turns.

An existing player can unlock crafting recipes from the active data packs during a freeze. The server keeps these unlocks when the world resumes. Removing recipes waits for a world step.

These player turns require enough queue space for the entire group. An unsupported world command such as a container click holds the pending group and all later actions until the next advance. Earlier groups stay committed. A frozen world with half of its queue full refuses every further action of a player until a step or resume. Keepalives, logouts and the `tick`, `save-*` and `stop` commands of operators still work.

A save normally writes the last completed tick. Once an interaction has opened the next tick, the console reports that the save is deferred. Use `tick step` or `tick unfreeze` to finish that tick and wait for the saved tick number. Persistent worlds log each committed group before sending the inventory updates. Shutdown drains pending commands and disconnects and can advance the clock. It waits for a running save and writes the final state. A shutdown exceeding 60 seconds exits with an error.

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

Use `scoreboard objectives list` to see objectives. Use `scoreboard objectives modify wins rendertype hearts` to change rendering. Objectives accept literal display names and the supported text styles. The `players` branch includes `list`, `get`, `set`, `add`, `remove`, `reset`, `operation`, `enable` and `display`. The wildcard `*` expands the stable list of known holders on operations that admit a group.

A player can use a trigger once after each successful enable. For example, the first two commands below set up the trigger. Alice can then issue the third one.

```text
/scoreboard objectives add ready trigger
/scoreboard players enable Alice ready
/trigger ready set 1
```

The `health`, `food`, `air`, `armor`, `xp` and `level` criteria follow changes to player state. Commands cannot assign these values directly. Death, kill and team color criteria count the corresponding connected gameplay events. Statistic criteria such as `minecraft.custom:minecraft.jump` depend on the server recording that statistic. A recognized criterion does not guarantee that all actions producing it are present.

Use `scoreboard objectives modify wins numberformat blank` to hide numbers. A player-specific format such as `scoreboard players display numberformat Alice wins fixed "Winner"` takes precedence. Omit the format to remove the override. A `styled` format accepts a style object using the target version's component syntax. Use `scoreboard players display name Alice wins "Captain"` to customize a row. Automatic names use bound player identities when available.

With local commands enabled, v15 also offers teams. The following commands put Alice and Bob on the same team, color their names and disable friendly fire.

```text
/team add amber "Amber"
/team join amber Alice
/team join amber Bob
/team modify amber color gold
/team modify amber friendlyFire false
/team list amber
```

Use `/teammsg` or `/tm` for a message to online team members. Select unassigned players with `@a[team=]` or exclude a team with `@a[team=!amber]`. The team roster accepts names that are offline, and `*` selects known score holders. A team member can have no score. In a command block, `team join amber @e[type=cow]` assigns the selected cows by UUID. Team membership survives a restart. Removing an entity permanently clears its membership. Visibility, collision, prefix and suffix are team options. Server-side checks cover player melee, arrows, thrown tridents and selected creature contacts. Other damage sources and contacts still need coverage.

Local v15 player commands and functions can also use typed entity selectors for score holders. For example, `/scoreboard players set @e[type=cod,distance=..8] visits 0` assigns a score to each nearby cod. The holder is the entity's lowercase UUID. A literal holder with the same spelling shares that row. Removing the entity clears its scores across objectives, including hidden ones. Moving between dimensions or unloading a chunk keeps the scores.

Use a single player selector such as `@s` or `@a[name=Bob,limit=1]` to read a score. For `set`, `add`, `remove`, `reset` and most operations, you can target up to 4,096 connected players with `@a` or a filtered group such as `@a[gamemode=survival]`. The attached console can select players by name and mode but has no position or self. Division and remainder require one target and one source.

With the current scoreboard enabled, `@a[scores={wins=1..3,loss=..0}]` selects players who have both records and meet both inclusive tests. A missing score fails a test even when the range includes zero. Use one nonempty score map per selector, and each objective only once. A selector in a function sees earlier score writes in that call. Wait for pending score changes from other commands to be published before using a score filter.

Other operations can use a group on either side. For example, `scoreboard players operation Total wins += @a wins` adds each online player's score to the total. The product of the two group sizes must not exceed 4,096. For each target, the server applies each source in selector order. If names overlap, later pairs read the results of earlier writes. The reply sums each target's final value with signed 32-bit wraparound.

Group writes run in selector order and produce one reply after all targets commit. A selector with no match, insufficient queue space or insufficient space for the new scores rejects the entire request. Near the score limit, wait for earlier writes to commit before retrying.

A scoreboard command can contain up to 1,024 bytes. The world holds up to 128 objectives and 65,536 scores. A list reply may abbreviate a long result and retains the full count. Missing scores read by an arithmetic operation start at zero. Division or remainder by zero fails but newly created entries persist.

While frozen, the server can commit scoreboard changes in the same groups as supported animal interactions. A query waits behind earlier scoreboard writes. A different pending action such as a container click holds the group until the next tick. Committed groups survive a restart. Native worlds retain the board across saves. Anvil conversion does not support transferring a nonempty scoreboard.

### Work limits

Circuit differs from both official servers here. It accepts `randomTickSpeed` up to **250,000** and `maxCommandChainLength` up to **65,536**. A tick makes one precipitation check per unit of speed in each ticking chunk and that many picks in each eligible section. A chain of command blocks can loop even with unpowered members. Either setting could occupy the simulation thread for hours. The input log is written before the tick, so the same tick could also prevent a restart.

We timed consecutive ticks in a release build with one player in a flat grass world (1.21.8, seed 7, view distance 6, simulation distance 4). Initially 1,000,000 took 3.14–4.80 seconds. When the host grew busier a tick at that speed took 15.14 seconds. Even 500,000 took 4.29–6.20 seconds. At 250,000 the three ticks took 1.04–4.96 seconds under contention. We chose the largest round value tested that stayed under five seconds per tick in both runs. More players, ticking sections or block changes can cost more. For ordinary play keep the default of 3. Zero and negative speeds still skip the picks.

A larger rule value is refused in a command, a function or a Circuit configuration file. A pack reports the offending function and line. A saved world or Anvil import with a larger value opens at the ceiling and reports the change. Recovery skips an oversized rule write in the log, keeps the previous value and replays the remaining commands. Circuit also limits `max-chained-neighbor-updates` to 0–1,000,000. A negative or larger value in an old save, logged server setting or `server.properties` uses the default of 1,000,000 with a warning.

The following bounds apply even if a command requests the largest integer. They limit work per tick or per operation. A busy world can still miss its 50 ms tick target.

| Setting or command | What limits the work |
| --- | --- |
| `maxCommandChainLength`, `/summon` in functions | The rule limits a walk through chain blocks to 65,536 links. A function may call itself. Its lines run until the rule's number is used up, or 65,536 if the rule is higher. All functions of a tick share a budget of 65,536 lines, with room to finish the current call. |
| `maxCommandForkCount` | Each expansion of a selector group is limited to 4,096 branches. |
| `maxEntityCramming` | A threshold compared with the number of nearby bodies. Only actual occupants are counted. |
| `commandModificationBlockLimit`, `/fill`, `/clone`, `/fillbiome` | The rule normally permits 32,768 blocks and can be raised or lowered. Whatever it says, one command changes at most 4,194,304 blocks and the commands of one tick at most 16,777,216. A command that is refused changes nothing. For biomes the corners are first rounded down to multiples of four. |
| `snowAccumulationHeight` | Precipitation stops adding layers at eight. |
| `playersSleepingPercentage` | Counts present players. Above 100 the night cannot be skipped by sleeping. |
| `spawnChunkRadius`, `spawnRadius` | The spawn ticket accepts 0–32 chunks. The player spawn search uses at most 256 blocks. |
| `minecartMaxSpeed` | The experimental rule accepts 1–1,000. |
| Scheduled block and fluid ticks | Each level takes at most 65,536 due entries from each list in a tick. Each level processes up to 1,000,000 block events per tick. |
| `/tick sprint`, `/tick step` | A counter of up to 2,147,483,647 advances. Each advance runs a separate tick. |
| `/spreadplayers` | At most 4,096 targets and 10,000 rounds. Searches share 4,194,304 distance checks and block reads per tick. |
| `/particle` | The count travels in one packet per recipient. The client makes the particles. |
| `/experience` | Level changes use arithmetic. Point changes carry across levels at increasing cost per level, so even a signed 32-bit amount spans only about 22,000 levels from zero. |
| `/place` | Feature and structure names select generator programs. Jigsaw depth is 1–20. A template has at most 32,768 block entries. |
| `/random` | A range has 2–2,147,483,647 possible outcomes. One bounded draw selects a value. Resetting all sequences clears the existing streams. |
| `/worldborder` | Stores a target size and duration. The server computes the current size from elapsed time. |
| `/schedule` | A positive delay sets a due tick. Up to 4,096 entries can wait. Due calls share the function budget. |

### Command blocks and command minecarts

Set `player-rules=v15` and `enable-command-block=true` to run command blocks on a trusted world. The latter controls execution. Editing in the client also requires creative mode and local command access. An enabled block can execute without a nearby operator while its chunk is ticking.

For a first circuit, place an impulse block with `/setblock ~ ~ ~2 command_block[facing=east]{Command:"setblock ~ ~1 ~ stone"}` and supply a redstone pulse. A conditional chain block facing east immediately east of it sees a successful change once. A second pulse with the stone still there fails that condition. A repeating block samples its next condition separately. The maximum chain length applies to the following chain members.

Place a command minecart on a powered activator rail to run its command once every four vehicle ticks. It uses the same execution switch and editor permissions as a command block. The cart supplies its current position, yaw and entity identity to commands, so `@s` selects the cart. The command and tracked output are visible to clients tracking the cart. Keep sensitive information out of this text.

Commands start at the center of the block with no player as the executor. Use an explicit player selector where a command requires a player. The in-world dispatcher uses the function planner for supported placements, summons, score and storage operations, time, weather and function calls. Commands in functions and under `execute` can also query and change game rules and difficulty, set the default game mode, and apply player commands such as `gamemode`, `experience`, `spawnpoint`, `effect` and `kill`. Effects and the kill command also accept entity selectors. A shorter, stronger effect can temporarily hide a longer one. The result of an effect command counts visible changes. Use `effect clear @e[type=cow]` to remove all layers from cows. Use `kill @e[type=cow,sort=nearest,limit=1]` for one nearby cow. A bare `@e` includes online players. A dying creature stops matching the selector immediately. The result counts selected targets, including players, before any new drops become eligible. A forced change of the default mode also updates connected players. The result counts the modes that changed. An unchanged mode succeeds with zero, while clearing an absent effect fails. Blocks and functions can send public and private chat, raw messages and titles. The result of `say` or `me` is one. Private messages, raw messages and titles count selected recipients. A single successful invocation adds one to the command block’s success count regardless of audience size. Commands that need an unavailable source or an unloaded destination can fail. Use `/data merge block`, `modify` or `remove` to edit an existing command block. Switching `auto` from false to true can schedule an impulse. Changing the text while it stays true does not repeat the impulse. The available commands and feedback are still a subset. Saved output omits local wall-clock timestamps.

Use `execute store result block 2 7 2 SuccessCount int 1 run summon minecart 7 8 2` to record a spawn. The result is one if the server adds the entity and zero if it rejects the spawn. Choose a loaded position for the new actor.

### Structure blocks and jigsaw blocks

With `player-rules=v15`, an operator in creative mode can place, open and break both blocks. Other players can neither place nor break them, nor break command blocks, and what they send from the window of such a block is ignored. The save, load, corner and data modes, the detection of a size, and the redstone pulse follow recordings of official 1.21.4 and 1.21.8 servers.

The save button writes `generated/<namespace>/structures/<path>.nbt` below the world directory. A structure saved by a redstone pulse stays in the memory of the world; unlike an official server, Circuit also keeps it across a restart. The load button first looks among the structures of the world, then in its `generated` directory, then in the data packs. An operator can put a file there while the server runs. A redstone pulse finds a file only after the button has read it once.

While ticks are frozen, changed fields, a save and a detected size take effect at once, but the file is written with the next tick. Loading a structure and generating from a jigsaw block wait for that tick, and so does every input that follows them. Blocks in columns that are not loaded are left out when a structure is loaded, and a structure that reaches into such a column is not saved. One structure holds at most 262,144 blocks, 4,096 entities and 32 MiB, a world at most 4,096 structures and 64 MiB. A larger one is reported as not saved, as is a name that cannot be a file beside the others: a part longer than 255 bytes with the extension, or `a.nbt/b` next to `a`. A structure that redstone saved under such a name is left out of an export, which names it in its report. A structure from a file is not loaded when the edits that already wait for the tick take up its room; press the button again. Entities that Circuit cannot keep, and riders, are left out. A raider takes part in the raid its record names while that raid goes on; a witch does not. Files of another data version are refused.

The jigsaw window generates at most 256 levels at once.

### World, entity and server commands

With `player-rules=v15` and local commands, players, functions and command blocks can also run these commands. Their results and messages follow recordings of official 1.21.4 and 1.21.8 servers.

| Command | Limits of this implementation |
| --- | --- |
| `tag` | At most 1,024 tags for each entity, as on official servers. Tags survive unloading, travel and restarts. |
| `random` | Named sequences keep their state in the world. |
| `schedule` | At most 4,096 pending functions, with names of at most 256 bytes. |
| `ride` | Anything on anything else, with up to 64 riders on one body and 32 levels above the lowest one. Markers and creakings carry nobody. |
| `enchant` | Players and creatures with a main hand item. |
| `damage` | Every damage type, for players and creatures. A creature is pushed away from the source by the types that do so on official servers. Armor stands, items and vehicles cannot be damaged. Players are not pushed. |
| `clone` | Both areas must be loaded and fit the block budget of a command. Pending block ticks are not copied. |
| `fillbiome` | At most 256 biomes in a filter. Flat worlds with the fixed plains habitat refuse it. |
| `spreadplayers` | Loaded columns only, and other entities stay in their dimension. All searches of a tick share a budget of about four million distance tests and block reads. A search that uses it up fails like one that finds no places, and one that cannot start reports a limit. A player who died in the same tick is counted but not moved. |
| `setblock`, `fill` | Every state, mode and filter, with `strict` on 1.21.8. A single live `fill ... replace` can filter by block data when the match is uniform for each block state in the area. Two chests with the same state but different filter outcomes cannot be represented by the fill mask. Use `setblock` for supported contents such as chest items, sign text and the data of command, structure and jigsaw blocks. A `strict` placement over a jukebox or structure block is refused when the kept contents would not fit the new state. |
| `tp`, `rotate` | Players and other entities, also into another dimension. Other entities need loaded chunks there. A command that would leave an entity or a passenger that the world cannot keep is refused as a whole. An item forgets a portal that it touched. Passengers stay aboard a vehicle that a command moves. |
| `summon` | Kinds that official servers summon, except area effect clouds. The data starts from the fields that official servers fill in, accepts other numeric types and ignores unknown fields. At most 65,535 bytes of data and 64 entities with all passengers, below a height of 4,096 blocks. A fall distance above 135,424 blocks is refused, and falling entities count up to there. A field that Circuit cannot keep is left out and the entity appears without it: for example `Silent`, `Glowing` and `Invulnerable` on animals, projectiles and vehicles, `NoGravity` on projectiles, vehicles, primed TNT and falling blocks, and `HasVisualFire` everywhere. Passengers of a marker or a creaking, and more than 32 levels of them, are refused with a message. The `Owner` of an arrow, trident, splash potion or snowball must be known to the world: a player for a trident that can be picked up, and an entity otherwise. An arrow needs its `weapon` as well. An owner that cannot be kept is left out. `RaidId` is dropped, as on official servers, unless that raid exists; then the summon is refused. Frames and paintings hang where they are summoned, whatever block their data names. Creepers, spiders, silverfish, slimes, magma cubes, endermen, iron golems, wardens, eyes of ender, leash knots and lightning keep only the fields listed for them elsewhere on this page, and accept no passengers. |
| `item replace entity` | Hands and armor of undead and other mobs that keep equipment, horse saddles and armor, the chests and loads of donkeys, mules and llamas, what villagers carry, minecarts and boats with chests, hopper minecarts, item frames, item displays and dropped items. A filled map in a frame, the hands of villagers, saddles of undead mobs and the crafting slots of players are refused. Players and other entities need separate commands. |
| `data merge`, `data modify` and `data remove` on an entity, `execute store ... entity` | One entity that is not a player, in a loaded chunk. The identity of the entity and its passengers never change. A field that the entity does not know leaves it as it was. As on the official servers, a `Pos`, `Motion` or `Rotation` that cannot be read becomes zero. Fields that Circuit cannot keep for that entity are refused like those of `summon`, and attributes are not written yet. A result that only the world knows, such as the number of blocks that `fill` changed, cannot be stored in an entity. |
| `Silent`, `Glowing`, `Invulnerable`, `NoGravity` | Minecarts, TNT, falling blocks, experience orbs, arrows, tridents, thrown items and dropped items keep them from `summon` and from edits, in saves too, as `commands/talk_flags` recorded. Cows, chickens and the other farm animals do not keep `Silent`, `Glowing` and `Invulnerable` yet. |

`worldborder` also works inside `execute`, functions and command blocks, but not yet from the console. The border is saved in checkpoints and in `level.dat`.

`debug start`, `debug stop`, `perf`, `jfr` and, on 1.21.8, `version` work for players. A player can also use `execute store` with `debug start` and gets the usual error and zero scores for a duplicate start or an inactive stop. A successful stop through a store is still unsupported. `perf` writes no report file, and `jfr` always reports that it could not start because there is no Java virtual machine. The command tree includes `debug function <name>` at level 3 and above, and `datapack create <id> <description>` at level 4 on 1.21.8. Missing functions and `return run debug function` report errors. Function tracing remains unavailable.

**Needs a recording.** On both releases as level 3, run `debug function lab:outer` with a nested call, a failing command and an explicit return. Repeat with a function tag, a missing function and a macro. Capture the trace filename and contents, side effects, sender and operator messages and command results. Also start profiling, advance 40 ticks, then run `execute store result score r zR store success score s zS run debug stop` with both objectives present. Record the two scores and the stop message together.

On 1.21.8 with v15, the command tree and `/help test` show the 17 game test subcommands at level 2 and above. A root suggestion request for `t` also lists `test` at lower levels. Only operators at level 2 or above get suggestions after `test `. The 1.21.4 tree has no such command. Circuit still rejects attempts to run game tests.

**Needs a recording.** On both versions use a fresh flat world, a level 2 player, a second operator and an ordinary player. Send `test`, `test stop` and `help test` at levels 1 and 2. On 1.21.8 request completions after `test create `, `test run `, `test runmultiple `, `test locate ` and `test verify ` with a boss bar named `lab:bar`. Try `minecraft:always_pass`, a missing ID, a tag and a wildcard. Capture replacement ranges, tooltips, replies to each player and the result and success of each command through `execute store`.

On 1.21.8 record `test create lab:box 3 4 5` beside a chunk boundary. Compare `pos`, `locate`, `run`, `runmultiple`, `verify`, `runfailed` and `stop` with no instance, a passing instance and a failing one. With two instances in view, aim at the farther one and compare `runthat`, `runclosest`, `runthese`, the three reset commands, `clearthat`, `clearthese` and `clearall 8`. Record block changes, block entity data, tickets and player packets each tick. Unload and reload the column, change dimension and restart mid-run to check which state survives.

On a v15 server with data packs, level 2 operators can use `/datapack list` with optional `enabled` or `available`. The external packs are the directories and archives supplied with `--data-pack`. Use distinct file names. For example, `/datapack disable "file/example.zip"` removes one and `/datapack enable "file/example.zip" after "file/base"` puts it after another. You can also use `before`, `first` or `last`. The verified base jar stays first. At least one pack must remain active.

Use `/reload` to read the selected packs again. Changes require saving enabled, a completed tick and unchanged [generation inputs](DATA_PACKS.md#what-the-generator-keeps). See [how a change is saved](DATA_PACKS.md#a-change-while-the-server-runs). The player commands also work behind `execute store`. A list returns the number of packs listed. A selection returns the new enabled count and a reload returns zero on acceptance. A later failure is reported separately. The list shows plain-text pack descriptions when available, including those of previously enabled packs. Packs that appear in the `datapacks` folder of the world are found by `/reload` and `/datapack list`. On 1.21.8 a level 4 operator can create an empty one with `/datapack create <name> <description>`; the next `/reload` enables it. Names take lowercase letters, digits, `_`, `-` and `.`.

Players can also store results from `recipe give @s <recipe>`, `recipe take @s <recipe>` and `advancement grant|revoke @s only <advancement> [criterion]`. The store sees whether that single entry changed. A player can directly call a function containing only `advancement grant @s only <advancement> <criterion>` lines for that player. Circuit stages the changes in order and applies the rewards together. This form does not support macros, nested calls or storing the return of the function.

At startup and on `/reload`, check the log for skipped recipes, loot tables, predicates and item modifiers. A broken override hides the [lower pack's file](DATA_PACKS.md#resource-and-tag-precedence) even when the reload succeeds. The log names the pack, file and reason. If Circuit reports that it lacks support for a function or condition and refuses the reload, the previous packs remain in use.

Target selectors accept all options of the target version. A predicate option supports entity property conditions on the type and combinations of them. Text components in `tellraw` and `title` can contain selectors, scores and NBT. The dynamic parts of one command share a budget of about 500 reads, 65,536 parts and 4 MiB of text for all receivers; official servers have no such limit. A text that no packet can hold is replaced by a notice, also in `title`, where official servers disconnect the receivers. In names of teams, objectives and boss bars they cannot, and `show_item` and `show_entity` hover events are not available in typed text.

A player's function is planned as a whole when it is called. If a line depends on entities or results that an earlier line changes, for example `kill @e[type=pig]` after `summon pig`, the server runs the call line by line instead, after the other commands of the same tick. Command blocks and scheduled functions always do so, also behind `execute`. Functions with macro lines, arguments or `return run`, and calls whose result is stored, are only ever planned as a whole, and such a line is refused there. At most 256 player calls can run line by line in one tick. All functions of a tick, whether players, command blocks or the schedule start them, share a budget of 65,536 lines. Every 64 entities that selectors visit, every entity whose saved form an `nbt=` option reads and every KiB that is read from storage count as a line. The call that uses the budget up may still run 65,536 lines of its own, so that a function that schedules itself again reaches that line. Later calls of the tick do not start and say so, and due schedules wait for the next tick. Official servers limit only each call by itself, with `maxCommandChainLength`. A call behind `execute as` that is planned as a whole and ends with `return fail` reports nothing.

`execute` supports `on` with `attacker`, `controller`, `leasher`, `origin`, `passengers`, `target` and `vehicle`, `positioned over` with the four heightmaps, and `summon`. `on owner` finds nobody. A command behind `execute summon` runs one tick after the entity appears when a player types it, and in the same tick in functions and command blocks. The entity must be one that `/summon` can create in a loaded chunk. A leash that is tied to a fence has no entity to run commands.

A command block or command minecart accepts up to 32,767 characters, and at most 65,535 bytes of the encoding that world files use. A command of three-byte letters is limited to 21,845 of them. The editor reports a longer one and keeps the previous command. The official servers accept it and fail later, when they save it or show it in chat.

The client receives the command list for its permission level and can request suggestions for arguments. After a successful change, the other operators see the reply in gray. `sendCommandFeedback=false` hides replies, and `commandBlockOutput=false` hides those of command blocks. Command blocks currently report changes to blocks, biomes, the clock, the weather, game rules, scheduled functions and the functions they call. A command block that calls a function counts a success only if the function ends with `return` and a value.

A command that reads entities waits when an earlier command of the same tick is still to run. It then answers one tick later, and what the sender types next stays behind it. A command that still finds no settled world after 20 ticks reports an error.

The files in `tests/fixtures/commands` hold conversations with the official servers. A line that starts with `-` or `%-` marks a difference at the time of recording. The test fails once an open difference agrees. In the `irep` recordings the three loot replacements, the following item modification and the 1.21.4 hand readback now require the recorded replies even though the original marks remain. Both `life` recordings also require the exact witch count and tags after lightning converts a villager. A line that starts with `*` compares everything except numbers that depend on time or chance. The largest groups are riders of entities that ride themselves, owners of projectiles that a saved world cannot tell apart, animals summoned with a changed movement speed, `NoGravity` on TNT, falling blocks and minecarts, mounts other than those listed for `/ride`, area effect clouds, the pitch of animals, the hands of villagers, the bodies and saddles of undead mobs, names of teams, objectives and boss bars that contain selectors or scores, items, minecarts and armor stands as damage targets, places in unloaded chunks, containers other than chests and barrels, and the wording of syntax errors in `execute on`, `execute positioned over` and `execute summon`.

Official servers accept commands on a dead player who has not respawned. Here such a player has left the world, so selectors do not find them. `/ride` refuses spectators, who can ride on official servers after the command, and gets a sleeping player out of bed first. In 1.21.8, SNBT operations such as `bool(...)` nest at most 512 levels deep; official servers accept 600. A command block keeps a short text when its output would exceed 262,144 bytes.

With v15, the state that a command or a player's action leaves is checked before the next one runs. If an entity or a player could not be saved afterwards, its changes to entities and players are undone, a command reports failure, and the server log names what was wrong. Block changes stay. Paintings, item frames and leash knots do not board a vehicle: official servers let them, and drop or remove them within a few seconds.

Attribute modifiers can add up to more than a number holds. As on official servers, the value is then the end of the attribute's range, and its lower end when the sum is undefined.

### Conditions in local commands and functions

With local commands and v15 enabled, a player can test the contents of personal slots. For example, `/execute as @a if items entity @s hotbar.* minecraft:stick[count=4] run scoreboard players add @s wins 1` adds one win per player carrying a stack of exactly four sticks in their hotbar. Use `unless` to require no match. A single terminal test counts matching items across all selected players. A selector that finds no players cannot pass either condition. Use `execute as @a` to test each player separately and receive counts for successful branches.

Use a hotbar, inventory, armor, hand or ender chest slot, or `hotbar.*`, `inventory.*`, `weapon.*`, `armor.*` or `enderchest.*`. The range `container.*` covers the hotbar and main inventory. Slots `container.36` through `container.53` are empty on players. In Java 1.21.8 with v15, `armor.*` also checks `armor.body`. Check `saddle` separately. The player body slot is empty in Java 1.21.4. Filters support the identifiers, tags, `*`, exact stack counts and component tests used by `/clear`. The server checks a published inventory and refuses an unresolved write, unknown tag or open container before admitting any branch. A chain can check at most 131,072 roster entries, slots and pending inventory operations in total. Non-player entities are unavailable.

Use `execute if items block 11 -60 6 container.* apple` to count apples in a loaded container. A paired chest counts only the addressed half. The aliases `hotbar.*` and `inventory.*` cover slots 0–8 and 9–35 respectively. Slots outside the block's inventory contribute nothing. A missing container, an unloaded column or a pending block change is an error even with `unless`. Local coordinates, item tags, stack counts and nested functions use the same conditions.

Use `execute if data` or `execute unless data` in local v15 commands and functions. Each test reads one path in named storage, one online player, one loaded entity or a loaded chest or barrel.

```text
/execute if data storage demo:sample items[]
/execute as @a if data entity @s Inventory[{Slot:0b}] run scoreboard players add @s wins 1
/execute unless data entity @n[type=cod] Tags
/execute if data block 11 -60 6 Items[{Slot:4b}].id
```

A terminal test counts matching tags. Zero, an empty string and an empty list each count as one tag. A path ending in `[]` selects the elements, so an empty list gives no matches. For example, the last command checks whether slot 4 has an item identifier. It counts matching identifiers regardless of the stack size.

Use the storage paths and readable fields described under `/data` below. An absent child of an available source satisfies `unless`. A missing target, an unloaded block, a pending world change or a field the server cannot reconstruct prevents either condition from authorizing a write. Storage tests see earlier assignments in the same session. Each invocation can read up to 64 data sources, including nested functions. Repeated evaluations of the same storage test share a single read within that invocation.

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

An authorized player on v15 can use `execute if entity` or `execute unless entity` to test a player name or player selector. With entity queries enabled, a UUID or a typed selector can also match loaded entities. A terminal positive test reports the number of matches after applying the selector limit. The `as` modifier changes who `@s` identifies. The `at` modifier changes the origin for relative block coordinates and distances. Neither changes who receives feedback or grants another player's permissions.

```text
/execute if entity @a[name=Bob] run scoreboard players add @s wins 1
/execute as Bob at @s run setblock ~ ~1 ~ glass
```

With v15, use `execute positioned 8 -60 6` for the center of a block at foot height or `execute positioned ~.5 ~ ~` for a half-block offset. Horizontal integers are centered. Decimal coordinates are exact. `align xz` rounds both horizontal axes down, including negative coordinates. Specify any nonempty combination of `x`, `y` and `z` without repetition.

Use `execute positioned as Bob` to borrow Bob's coordinates while keeping the current actor and dimension. `at Bob` also changes the dimension. `in the_nether` and `in overworld` scale horizontal coordinates when crossing the Nether boundary. For example, `execute in the_nether positioned -1 63 1 in overworld run setblock ~ ~ ~ glass` targets (−4, 63, 12). Insert `align xz` before `in overworld` to target (−8, 63, 8).

With v15, use `rotated <yaw> <pitch>` (absolute angles or relative offsets) or `rotated as Bob` to change direction. `at Bob` also copies his rotation. Use `facing <x> <y> <z>` or `facing entity Bob eyes` to turn toward a point. A player selector in either rotation source or facing target runs one branch per selected player.

Positions after `positioned` and `facing` accept three local axes in left, up and forward order. For example, `execute anchored eyes positioned ^ ^ ^3 run setblock ~ ~ ~ glass` places glass three blocks ahead at eye level when looking horizontally. Choose `eyes` or `feet` for the source anchor or facing target. Explicit `positioned` coordinates reset the anchor to feet. `positioned as` keeps it. The same local axes work for `if block`, `if loaded`, their `unless` forms, and the block positions in `setblock`, `fill` and `place template`. Use three local coordinates together. Each corner of a fill has its own coordinate triple. Positions round down after applying the rotation and anchor. For example, `execute rotated 90 0 run setblock ^ ^1 ^3 glass` places glass one block up and three blocks west.

With entity queries enabled, `as`, `at`, `positioned as`, `rotated as` and `facing entity` accept loaded entities by UUID or by a typed selector such as `@e[type=cod]` or `@n[type=cow]`. Use the type for the chosen version, such as `potion` on 1.21.4 or `splash_potion` on 1.21.8. A selector with a distance, coordinate or box constraint stays in the execution dimension. Without such a constraint it can reach other loaded dimensions. Mixed player and non-player groups, untyped `@e` or `@n` and random order are outside this subset.

```text
/scoreboard objectives add visits dummy
/execute as @e[type=cod,distance=..8] at @s run scoreboard players add @s visits 1
/execute as @n[type=cod] run data modify storage demo:fish hp set from entity @s Health
/execute as @e[type=cod,scores={visits=1..}] at @s anchored eyes positioned ^ ^ ^ if block ~ ~ ~ water
```

In these commands `@s` identifies each selected fish, including inside a function. `as` keeps the current position, rotation and dimension. `at` adopts the target's location, dimension and available rotation while keeping the actor. `positioned as` copies just the coordinates. Changing the actor grants no permissions. An entity cannot stand in for a player in an inventory query. The score and storage examples require those features to be enabled.

Use `execute on` to change the acting entity without moving the execution point. Add `at @s` to adopt its location. For example, with the `visits` objective defined, `/execute as @e[type=item,distance=..8] on origin run scoreboard players add @s visits 1` counts a visit for each available source. The command requires the v15 entity and score facilities and a settled view of the level.

- `on origin` follows a dropped item's `Thrower` or the recorded shooter of an arrow, trident, firework rocket, fishing bobber, snowball, egg, experience bottle, ender pearl or splash potion. Connected players can move to another dimension. Other sources must be loaded in the original actor's level.
- `on target` follows a retained player target on an undead mob, endermite, creeper, spider, silverfish or iron golem. A silverfish or iron golem can also retain a mob target by UUID.
- `on attacker` follows a recorded player who last hit a farm animal, fish, endermite, creeper, spider, silverfish or iron golem through age 100. An experience timer by itself cannot identify an attacker. Player victims and unrelated mob attackers have no such reference here.
- `on owner` looks for a tameable companion's owner. None of these entities supplies that relationship. A pickup restriction and a projectile's shooter do not qualify.

A missing relation ends that branch without replacing the actor with the calling player. A plain `store` with no terminal command leaves the destination unchanged. An enclosing `return run` reports failure and zero. Each redirect consumes the same entity or roster visit budget as other actor queries.

Throwing from a hand, a menu slot, the cursor or a bundle records the player's UUID. The receiving stack retains its own source when two dropped items merge. An item with an explicit source exposes `Thrower` as four signed integers through `/data get entity`. It can also have an independent `Owner`. An ordinary drop without a recorded source may predate the field. Queries for its full record or its `Thrower` remain unavailable.

Entity tests can use scores and tracked tags. Name tests recognize literal custom names, including simple styles, and the default names of cows, pigs, sheep, chickens, cod, salmon, pufferfish, creepers, zombies, drowned, skeletons, strays, bogged, endermites and tridents. A test that needs an unknown name, direction, eye height or data field can stop the call. Eye anchors cover the four farm animals, the four fish, supported undead, creepers, endermites, arrows, tridents, dropped items, snowballs, eggs, pearls, experience bottles and orbs, rockets, primed TNT and area effect clouds. A pending change to the queried world can also prevent selection.

A valid empty selector skips its branch. With the complete online roster available, `if entity Bob` fails and `unless entity Bob` succeeds when Bob is offline. An invalid selector or an unsettled location needed for the test stops the invocation. Within a function, each line starts with the calling context.

Use `run execute` to continue from the current actor, position and rotation. A line allows up to 16 `execute` prefixes and 16 modifiers across those prefixes. In the first command below, the caller checks for cows within four blocks of each player.

```text
/execute as @a at @s run execute if entity @e[type=cow,distance=..4]
/execute if biome ~ ~ ~ minecraft:plains
/execute unless biome ~ ~ ~ #minecraft:is_ocean run setblock ~ ~2 ~ glass
/execute if blocks 2 2 4 3 3 5 6 2 4 masked
```

A biome test uses the world's seeded boundary between four-block cells, including saved cells in adjacent columns. The position must be loaded. A tag must exist in the active data packs, and an empty tag matches no biome. An unknown biome or tag stops both forms of the test.

`blocks` compares the inclusive box between the first two corners with the box starting at the third position. The corners can be in either order. `all` compares every state. `masked` skips source air, so an all-air source can match with a count of zero. The two boxes must be loaded. A comparison covers up to 32,768 cells, with a total of 131,072 source cells per invocation, including skipped air.

At equal block states, supported chests and barrels compare the items in each slot, including counts and components. Each half of a paired chest has its own inventory. Unsupported block entity data, an unavailable column or pending block changes cannot satisfy either `if blocks` or `unless blocks`.

Use `execute as @a at @s run setblock ~ ~1 ~ glass` to place glass one block above each player. The server evaluates each modifier for the whole group before planning the actions. For example, `as @a at @a` creates one branch per ordered pair, including a player's own location. A terminal test succeeds if any surviving branch passes it. A command that runs in multiple branches reports a summary to the original caller. Individual outcomes can still differ at execution.

Circuit limits each expanded group to the smaller of `maxCommandForkCount` and 4,096. The whole invocation shares the existing command chain, score and block limits. Additional branches consume command steps and the server permits at most 131,072 modifier evaluations per invocation. The server rejects the entire plan if any limit is exceeded.

On v15, use `execute store result score` to save a command's integer result. Use `store success score` to record whether it succeeded. Create the destination objectives first. These player commands count apples and record whether any were found.

```text
/scoreboard objectives add apples dummy
/scoreboard objectives add found dummy
/execute store result score @s apples store success score @s found if items entity @s hotbar.* apple
/scoreboard players get @s apples
```

A completed command can succeed with a result of zero. For example, a matching `blocks masked` comparison of an all-air source stores zero for the count and one for success. A failed terminal condition stores zero for both. If an earlier filter or empty fork prevents the final command from running, the existing scores remain unchanged.

Holders are resolved at each `store` modifier. For example, `execute as @a store result score @s apples if items entity @s hotbar.* apple` writes each player's own count. Assignments run in command order. If two write the same score, the later one wins. An invalid destination or a pending score change blocks admission. Wait for earlier writes to be published before starting another score-dependent command.

Use stores with terminal tests, scoreboard commands, `time`, `weather`, `data get`, command storage edits, `setblock` and `fill`, including on lines within functions. The source command keeps its own feedback. The assignments are silent. Results can be negative. Weather returns the requested duration in ticks or −1 for a game-selected duration. Function results are described below. Template placement remains outside this scope.

To save a result in a loaded command block, use `/execute store result block 2 7 2 SuccessCount int 1 run fill 1 8 4 4 8 4 stone`. Repeating this example writes zero when no blocks change. The supported numeric fields are `SuccessCount`, `LastExecution`, `TrackOutput`, `UpdateLastExecution`, `auto`, `powered`, `conditionMet` and the comparator's `OutputSignal`. A delayed placement and its block destinations must be in the same dimension.

Use `store result storage` or `store success storage` with a qualified storage ID, a path, a numeric type and a finite scale. Choose `byte`, `short`, `int`, `long`, `float` or `double`. The scale multiplies the result before conversion. Integer destinations truncate toward zero. For `data get`, a numeric result is rounded down after any source scale. A string yields its length in UTF-16 code units, a list or array its element count, and a compound its key count.

The following commands save the count of changed blocks and a separate success flag. Run each read after the previous write has been published.

```text
/scoreboard objectives add edited dummy
/execute store result score @s edited store success storage demo:paint ok byte 1 run fill ~1 ~ ~ ~4 ~ ~ glass
/execute store result storage demo:paint count int 1 run scoreboard players get @s edited
/data get storage demo:paint
```

The engine counts changes when the placement runs. Repeating a fill over identical blocks stores zero for both results. A fill requires loaded corner columns. Circuit can open intermediate columns for the edit without keeping them loaded or simulating them. A missing corner, a position outside the world or an exceeded `commandModificationBlockLimit` for `fill` gives a failed command with zero results. The rule does not limit `setblock`. One placement changes at most 4,194,304 cells. In 1.21.4, setting an inventory block to its current state can clear its contents even when the changed-block count is zero. In 1.21.8 that same-state operation keeps the contents.

A stored placement accepts at most 16 destinations. The placements of one tick share a budget of 16,777,216 cells, 4,096 targets and 64 storage assignments. Overlapping assignments run in order. A later one can overwrite an earlier one. Wait for the placement to be published before using its targets in a function condition or another dependent operation.

Both sides of a score test accept a single player selector. An empty selector is an error, even under `unless`. A position-dependent selector requires a settled origin and confirmed target positions. Absolute coordinates can supply a new origin even during a pending move. Name and game mode filters work in either context.

Functions and tags resolve targets when called. Each call may enqueue at most 4,096 score writes across its entire nested chain. A selector failure or an exceeded limit rejects the whole plan before any writes enter the queue. For example, use `execute if score @s wins matches 5 run scoreboard players add @a wins 1` to award every connected player one point.

The condition sees the new value in this call, including changes in nested functions and explicit function tags. If an earlier call has pending score writes, wait for their publication before testing scores in another call. A function can change scores and test them through `execute`. Use `execute run scoreboard players get @s wins` to read a score with ordinary ordered feedback. A function may also call `scoreboard players get`, `scoreboard players list` or `scoreboard objectives list`. Nested reads use the same in-call state as conditions. Only the function summary is shown. A missing record does not create a score or stop the next instruction. Reads never enter the world log.

A queue confirmation counts admitted changes. Individual operations may still fail during execution. If the call cannot be planned or the whole group cannot fit, the server queues none of it.

### Function macros

A v15 function can take arguments from a compound. In a configured data pack, save the following line in `data/demo/function/award_points.mcfunction`. Create a dummy objective named `points` and call the function as a player.

```mcfunction
$scoreboard players add @s points $(amount)
```

```text
/function demo:award_points {amount:3}
/data merge storage demo:match {bonus:{amount:5}}
/function demo:award_points with storage demo:match bonus
```

The argument source may also be `with entity <target> [path]` or `with block <x> <y> <z> [path]`. A path must select exactly one compound. The same permissions and readable fields as `data get` apply. For example, `with entity @s SelectedItem` can supply `$(count)` from a held stack. A call using the entity itself reads only the fields named in the function. A storage source sees earlier changes in the same call. A function tag passes the same arguments to each member.

Start a macro line with `$` and refer to a field with `$(name)`. Names use letters, decimal digits and underscores, checked one UTF-16 unit at a time. Integers lose their type suffixes. Floating-point values use up to 15 decimal places. Lists, arrays and compounds use compact SNBT. Strings are inserted verbatim, once, without added quotes or automatic escaping. A replacement can change command syntax. Use trusted inputs. The entire function is expanded and parsed before its first instruction runs. Missing arguments or malformed replacements fail that call. Earlier members of a tag keep their changes and later members are skipped. A failed nested call can leave the caller free to continue.

Expansion uses the existing command parser and records the resulting operations in the replay. A line of a function file holds up to 2,000,000 characters after its continued lines are joined. One expanded line may occupy up to 65,535 bytes. Across a command and its forks, expansion allows 4,096 lines, 65,536 substitutions, 65,536 bound fields and 1 MiB of expanded text. A function in an `if function` condition may nest up to 64 levels deep. Other calls have no limit of depth. The ordinary command, score and storage budgets apply throughout. Exceeding a limit cancels the plan before admission.

### Returning values from functions

On v15, `return 7` ends the current function successfully with the value 7. Any signed 32-bit integer works, including zero. `return fail` reports failure with value zero. `return run` forwards the outcome of a supported command. Reaching the end of a function without returning leaves the caller's result and success destinations unchanged.

For example, save the next line in `data/demo/function/paint.mcfunction` in a configured pack.

```mcfunction
return run setblock ~ ~2 ~ glass
```

With the `found` objective above, run these commands twice from the same position. The first command sets the score to one if it replaces the block and zero if the glass is already there. The second tests the function's value and runs the score assignment when painting again changes nothing.

```text
/execute store result score @s found run function demo:paint
/execute unless function demo:paint run scoreboard players set @s found 0
```

`execute if function` tests for a nonzero returned value, including negative values. `unless function` accepts zero, failure or a function that ends without a return. Calls keep their own side effects, even when the condition skips the next command. A condition or `return run function` with a function tag stops at the first explicit return. An empty tag skips both kinds of condition. A regular call to a tag with several members runs each one and adds the explicit results as a signed 32-bit sum. Any explicit return in that sum counts as success, including `return fail`.

A returned `setblock` or `fill` uses the actual changed-block count at execution. A condition waiting for that count must be the last modifier on a single execution path. Its action and any remaining straight-line instructions may set scores to constants, edit command storage with literal values, remove storage paths or return an integer or failure. Only the selected instructions take effect. The same 16-destination limit covers both outcomes together. A deferred branch cannot read another pending result, copy storage from a source, or provide a pending count for an aggregate store. Unsupported instructions fail before queuing the plan.

A conditional `fill` may also save its exact count to storage. For a loaded region of air, stone, glass or obsidian, the engine prepares the changes in placement order when all affected neighbors are also inert. Elsewhere, neighbor reactions can change the count. The engine checks every possible count before placing blocks. A plan that exceeds the remaining projection budget fails without changing the area. With the full budget, two active storage destinations allow up to 32 such cells. This additional check uses the tick's 64 storage slots and limits the combined drafts to 8 MiB. Storing a count in a score or storing only success in storage avoids the extra projections.

## What to expect

By default, new overworld columns have one stone layer. For a layered surface, configure a [flat overworld](#layered-flat-overworld). Protocol clients can join, confirm their initial position, receive chunks and light, see nearby entities, use basic inventory actions and place or break supported blocks. Local tests with two simultaneous connections cover block updates, prediction acknowledgements and restart with saved changes on both versions.

Under the [persistent player rules](#persistent-player-trial), a position report that runs into a block or too far is answered with one teleport to the last accepted position. Later reports, including those that arrived together with it, are ignored until the client confirms that teleport.

Under the [persistent player rules](#persistent-player-trial), when a player tries to use an item on a block, the server confirms the states of the clicked block and its neighbor on the selected face in columns the player already sees. Other players receive the usual shared updates. When the clock is frozen, the server can acknowledge the input before the next step applies the action and sends the corrections.

The default rules check basic movement distance and world boundaries. Players keep their inventory across a saved restart and return to the world spawn on each login. The default mode is survival. Set `game-mode=creative` in a configuration file for creative inventory actions. Players can use their inventory, recipe book and workstations. Full survival gameplay remains under development.

The server list shows the configured player limit and the number of admitted players. The count updates after processing each batch of input and player updates. Pending logins, status queries and refused connections do not occupy player slots.

By default, the server list also shows a shuffled sample of up to 12 players. Only players who allow server listings on their current connection share their name and UUID. Everyone else in the sample appears as `Anonymous Player` with a zero UUID. Put a PNG picture of 64 by 64 pixels named `server-icon.png` beside `server.properties`, or into the world directory if there is no such file, to show it in the list. Other files are ignored with a message. If the server is empty or `hide-online-players=true`, the response omits the sample and still includes the player count.

The server asks every client for a sign of life every 15 seconds. A client that has not answered when the next question is due, or that answers a question nobody asked, is disconnected. Every 30 seconds all players receive the latency of everybody, which the player list shows as bars. It is a running average in which the last answer counts for a quarter.

Viewers are told of moving bodies in the turns in which both official releases tell them, recorded with the probes `seen/cadence`, `seen/walkers`, `seen/throws`, `seen/shots` and `seen/pace`:

| Body | Ticks between two moves |
|---|---|
| Lit TNT, displays | 1 |
| Players, allays | 2 |
| Other creatures, armor stands, boats, minecarts, shulker bullets | 3 |
| Eyes of ender | 4 |
| Fishing bobbers | 5 |
| Things that are thrown, fireballs, wind charges, llama spit, firework rockets | 10 |
| Items, experience orbs, arrows, tridents, falling blocks | 20 |

A wound, changed data, leaving the ground and a shot that bounces off or lands are told at once. A body at rest repeats its place every 60 ticks. A way shorter than 0.00276 blocks waits until it adds up. The turns go on at the same pace in a frozen world, and count ticks at any other speed and in a sprint. The turn of the ender dragon is not recorded, it is told every tick. Creatures pushed by other bodies wait for their turn, where the official servers tell it at once.

A join or departure refreshes the sample at the end of the batch. Otherwise the server refreshes it about every five seconds. If you turn off listings in the client, your previous entry can remain visible until the next refresh.

The server limits what one connection can ask of it. Item data in creative actions may be up to 1 MiB per stack and nest up to a fixed depth, and very large or complex item data is accepted at a limited rate that all connections share. Beyond these limits the change is refused and the client's inventory is corrected. The same happens to an item with text that clients cannot read, where the official servers close the connection, and to one with an enchantment level outside 1 to 255. An enchantment that a client lists more than once counts once, with its last level. Click or hover events that name an item or dialog that cannot be checked are left out of the text, and a selector with options is kept as plain text. A banner keeps up to 256 pattern layers and 1 MiB of data, and a larger one cannot be placed. Items can put up to 4,096 marks of their own on one map, and further ones are not shown. When the names of the banners on a map take more than 64 KiB, those above 1 KiB are not shown. A player has at most 256 item cooldown groups running at once, and a use that would start another has no cooldown. A block entity with more than 128 KiB of data for the client, or one beyond the first 1 MiB of its chunk, is shown without that data. A broken shulker box keeps its contents at any size, unless they are nested too deeply for an item; then they drop beside the empty box. Items with more than 1 KiB of data reach the owner's inventory over several ticks when they add up to more than 1 MiB, and from then on at 1.25 MiB per second. Using an item, and each click or typed name in a crafting window or another workstation, reads the data of the items again and counts towards the same rate as accepting it: the largest item can be used once per tick, one of 16 KiB 64 times. One client gets answers to at most 32 command suggestion requests per tick and all clients together to 64. Suggestions follow a command through up to 512 nested parts. Other players see worn, dropped, framed or displayed items with more than 64 KiB of data without that data. When the entities around a player carry more than 4 MiB of item data and names, those with more than 1 KiB appear over several ticks, at 1.25 MiB per second. If too many actions are waiting for the next tick, for example during a long freeze, the server ignores further ones or closes the connection that sent them. A connection that reads too slowly, or that would need a packet larger than the protocol allows, is closed as well.

When the published count reaches the limit, the server sends a translated full-server message during login, before negotiating compression. This applies even when reconnecting with the same name. If multiple players finish joining together, the simulation checks capacity again before admitting each player.

To test locally, enable `allow-local-commands=true` in a private offline configuration. Anyone who can reach that listener may use `/tp <x> <y> <z>`, `/tp @s <x> <y> <z> <yaw> <pitch>`, `/gamemode creative`, `/gamemode survival`, `/difficulty <name>` and `/gamerule <name> [value]`. To target another connected player, supply their name after `/tp` or after the mode in `/gamemode`. With player rules enabled, `/gamemode spectator` lets the player observe other players and inspect chests. `/recipe give` and `/recipe take` require the recipe book from the configured data packs. `/time` and `/weather` change the world for everyone, as do difficulty and rule changes. Keep this option disabled when forwarding connections.

With player rules and local commands enabled, `/tp`, `/teleport` and `/rotate` accept a single player on the same level. In v15, an authorized function, command block or `execute` can also move a group of players to coordinates or to another player. `rotate` takes one player. Local coordinates use the execution rotation. The execution dimension controls a coordinate teleport, and a destination player supplies their dimension. The result counts affected players. Unsettled players, open inventories and non-player destinations are outside this path. Use a player name, `@s` for yourself, `@p` for the nearest player or `@a[limit=1]`. Direct names ignore ASCII letter case. When names differ only by case, the earliest connected player wins. The selector `name` filter is case-sensitive. A selector can filter by `name`, `gamemode` or three-dimensional `distance`. Use `!` with a name or mode to exclude a value. For example, `@p[name=!Alice,distance=2..8]` selects the nearest player other than Alice within the inclusive range. Repeat a name or mode filter only for multiple exclusions. Use every other filter at most once and omit spaces inside brackets. The modes are survival, creative and spectator.

With local commands and player rules enabled, `/clear` empties your personal inventory, armor and hands. Use `/clear @a minecraft:stick 2` to remove up to two sticks **per player**, or `/clear @s * 0` to count all items without removing them. A filter may be an item ID, `*` or a loaded item tag such as `#minecraft:planks`. Append `[count=2]` to match only stacks of exactly two. Open containers are unsupported. Empty the crafting grid and cursor first. If a previous change is still pending, the entire command fails before changing anyone.

On a live v15 server with local commands disabled, offline players receive an unknown command response for supported operator roots such as `/clear` and `/function`. The server does not resolve their targets or run their functions.

In v15 the same filter works with `/clear` and `execute if items` or `execute unless items`, including conditions in functions. For example, `/clear @s stick[custom_data={stamp:9}] 0` counts sticks with exactly that custom data. Use `custom_data~{stamp:9}` to allow additional fields, or `execute if items block 11 -60 6 container.* *[!custom_data] run setblock 1 2 3 stone` to test for an unmarked stack. Filter by component presence, exact value or negation for `custom_data`, `damage`, `potion_contents`, `suspicious_stew_effects`, `enchantments`, `unbreakable`, `intangible_projectile`, `trim`, `dyed_color`, `banner_patterns`, `base_color`, `instrument`, `use_cooldown`, `container`, `bundle_contents`, `charged_projectiles` and `use_remainder`. Exact values use the version's item argument syntax. Combine up to 16 comma-separated conditions, all of which must match. An exact stack count counts as one condition. A partial match accepts nested compounds and scalar values, excluding lists and arrays. Alternatives, ranges and other component types are unsupported.

With v15, use `/item modify entity @s hotbar.0 demo:polish` or `/item modify block 9 -60 9 container.0 demo:polish` to apply `data/demo/item_modifier/polish.json` to an occupied slot. Equipment slots use the same targets as `item replace entity`. The loot compiler also accepts inline JSON and the short form `{function:"set_count",count:7}`. The current command path declines programs that need random draws or unavailable context. Use separate calls for player and nonplayer targets and for equipment changes with different resulting stacks. Replies for empty slots, failures and multiple targets are incomplete.

With local commands and player rules enabled, use `/item replace entity Bob hotbar.0 with minecraft:stick 3` or `/item replace entity @a weapon.offhand from entity Bob hotbar.0`. Target online players by name or player selector. Slots include `hotbar.0` to `hotbar.8`, `inventory.0` to `inventory.26`, `container.0` to `container.35`, both hands and the four armor slots. Use `air` to empty a slot. The count defaults to one and cannot exceed the item's stack limit. Player copies read one player's committed stack. The source may also be `enderchest.0` to `enderchest.26`. Close any open container first. Earlier rule sets accept plain items only. In v15, assign personal ender slots with /item replace entity Bob enderchest.0 with apple 3. The last slot is enderchest.26. Loot modifiers and cursor writes are unsupported. The table above lists what other entities accept.

In v15, functions and enabled command blocks can run give, clear and item replace with player targets and the same item syntax. A clear limit applies separately to each selected inventory. A zero limit counts without removing. Use execute store result to capture the number of matching or removed items. Clear does not touch ender slots. A replacement copies the source stack before writing any destination, including a copy between slots of the same chest.

With v15, use `/item replace entity @a hotbar.1 from block 11 -60 6 container.0` to copy one slot from a loaded container to every online player. The source retains its stack. Copying an empty slot clears the destination. An index outside the addressed block's inventory fails. A double chest uses the selected half and accepts slots 0–26. Local and relative coordinates work here too.

In v15 you can write to loaded chests and barrels with `/item replace block 11 -60 6 container.0 with apple 4`. Use `with air` to empty the slot, `from entity Bob hotbar.2` to copy from a player or `from block 12 -60 6 container.3` to copy from another block. A write replaces the old stack. The command reads settled data and can refuse a request while earlier changes await a tick. A jukebox accepts one item in slot `container.0`. A decorated pot accepts one stack in the same slot. Other block types cannot be destinations.

Use `/data get entity Bob Inventory` to inspect one online player's published inventory with v15 and local commands. Include an explicit path. For example, `/data get entity @s Inventory[{Slot:0b}].count` reads the first hotbar slot. You can also read `EnderItems`, `SelectedItem` or `SelectedItemSlot`. The selected item is absent when the main hand is empty. On 1.21.4, armor occupies slots 100–103 and the off hand occupies slot −106 in the saved inventory. On 1.21.8, use `equipment` for the armor and off hand. You can address `equipment.feet`, `equipment.legs`, `equipment.chest`, `equipment.head` or `equipment.offhand` individually. The compound is absent when all five slots are empty. Both players must use the local offline session. Close the target's container menu and wait for any changes to commit. Queries on players require a field path.

A query can follow nested item lists. For instance, `/data get entity Bob SelectedItem.components."minecraft:container"[0].item.count` reads the first stored child's count. Supported item fields retain fractional values and typed arrays. Queries that exceed the reply budget fail without returning a partial list.

After the target's movement and pending commands settle, you can also inspect `Pos`, `Rotation`, `Dimension`, `playerGameType`, `OnGround`, `PortalCooldown` and `seenCredits`. For example, `/data get entity Bob Pos[1]` reads the Y coordinate. Use `FallDistance` on 1.21.4 and `fall_distance` on 1.21.8. Other supported fields include `Health`, `AbsorptionAmount`, `Air`, `Fire`, `SleepTimer`, `foodLevel`, `foodSaturationLevel`, `foodExhaustionLevel`, `foodTickTimer`, `XpLevel`, `XpTotal` and `XpP`. The last is the fraction of the next level already earned. A scale multiplies a numeric value before rounding down.

With v15, `/data get entity @s XpSeed` returns the signed 32-bit seed used to generate enchanting offers. A new player starts with zero. The menu sends the low 16 bits, while saving and rejoining preserve the full current seed. Enchanting an item updates the seed for the next offer.

`LastDeathLocation` records the most recent death, including its dimension and block position. For example, `/data get entity Bob LastDeathLocation.pos[1]` reads the Y coordinate. The path is missing before the first death. A personal spawn point uses `SpawnX`, `SpawnY`, `SpawnZ`, `SpawnDimension`, `SpawnForced` and `SpawnAngle` in 1.21.4. In 1.21.8 read `respawn.pos` and the optional `respawn.dimension`, `respawn.forced` and `respawn.angle`. The compact record omits the default Overworld dimension, a false forced flag and a zero angle.

Read `UUID` as four signed integers or select one word with `UUID[-1]`. `TicksFrozen` is present for a positive count. For a single active effect, `active_effects[0]` includes the saved levels and display settings. A player with several different effects has no recoverable list order here, so querying that list is unavailable.

To inspect a loaded non-player entity, supply its UUID or a typed selector that chooses at most one result. These examples find a nearby arrow, dropped stack and cow.

```text
/data get entity @e[type=arrow,sort=nearest,limit=1] pickup
/data get entity @n[type=item] Item.id
/data get entity @n[type=cow] Health
```

Supported projectiles and dropped items expose their tracked state, including position and motion. Omitting the path requests the complete record, which requires every field to be available. For livestock, endermites and supported undead, specify a field. Depending on species, examples include `Age`, `Color`, `Sheared`, `Lifetime`, `NoAI`, `CustomName` and `Health`. For undead gear, read `HandItems` and `ArmorItems` on 1.21.4 or `equipment` on 1.21.8. A selector that needs an unavailable field or a pending world change can prevent the read. These commands do not edit the selected entity.

For cod, salmon, tropical fish and pufferfish, request one tracked field. For example, `/data get entity @n[type=pufferfish] PuffState` reads the current inflation level. Use `/data modify storage demo:catch size set from entity @n[type=salmon] type` to copy a nearby salmon's size. Fish also expose `Health`, `FromBucket`, the tropical fish `Variant`, present command `Tags` and the saved pose and flags. Selectors use the fish's own tags and rotation. A complete fish record or an untracked field such as `Brain` is unavailable.

With v15 and local commands, use `/data merge storage demo:sample {count:3,label:"apple",items:[1,2]}` to save a named compound. An unqualified storage id uses the `minecraft` namespace. Storage is global across dimensions. The following commands read and update that entry.

```text
/data get storage demo:sample count 1.5
/data modify storage demo:sample items append value 5
/data modify storage demo:sample name set string storage demo:sample label 1 -1
/data modify storage demo:sample position set from entity @s Pos
/data modify storage demo:sample calf set from entity @n[type=cow] Age
/data modify storage demo:sample item set string entity @n[type=item] Item.id
/data remove storage demo:sample count
```

Use field paths, list indices (including negative indices), `[]` or simple compound filters such as `[{Slot:0b}]`. A question also takes `{...}` at the root or behind a key, which the value itself must match, as in `execute if data entity @e[type=item,limit=1] Item{id:"minecraft:stone"}`; the root of a player cannot be tested. Modification supports `set`, `merge`, `insert`, `prepend` and `append` with a literal, a copied value or a string. Sources include named storage, published player and entity fields, and the container records below. A player source requires a path. A substring uses UTF-16 indices and excludes the end. An index inside a surrogate pair is unsupported. Lists can mix types on 1.21.8. On 1.21.4 their elements must share one type. Byte, integer and long arrays retain their widths.

With command storage enabled, a player can also use `data merge storage`, `data modify storage` and `data remove storage` inside `execute run` and v15 functions. The following function replaces two values and records the count under `demo:sample`. Later lines and nested functions see the preceding writes.

```mcfunction
data merge storage demo:sample {items:[1,2,2,4]}
execute store result storage demo:sample changed int 1 run data modify storage demo:sample items[] set value 2
data modify storage demo:sample saved set from storage demo:sample changed
```

An assignment or removal counts the elements it changes. Merging counts changed compounds. Insertion counts affected lists or arrays, even if several values are inserted into each. A store callback runs after the edit and can overwrite the same path. An ordinary failure gives zero and the function can continue. For example, insertion at index 1 in a new list can leave that list empty on an existing entry. A skipped branch does not write a result. Invalid syntax, unavailable field projections and exceeded execution budgets reject the plan before it enters the command queue.

A single invocation allows up to 64 storage writes, counting attempts and storage destinations of `execute store`. Entity, block and storage source reads share a separate limit of 64 projections. These commands use a bounded SNBT subset. Deep nesting, large wildcard expansions, unsupported quoting and oversized replies may be refused. Writes and dependent reads wait for the simulation result, including during a freeze. Removing the last field removes the entry. The global limit is 4,096 entries and 8 MiB of NBT, with at most 256 KiB per entry. Entity and block records are read-only sources.

Use `/data get block 11 -60 6 Items` to inspect a loaded chest or barrel in the same mode. Each chest half has its own list. This list skips empty slots, so `Items[0]` means the first occupied slot and `Items[-1]` means the last. To read the count in a specific physical slot, use `Items[{Slot:26b}].count`. A numeric path accepts an optional scale. Omitting the path shows the supported block record. This command reads only a settled snapshot. It rejects unsupported paths, custom container metadata and components it cannot represent. Large or deeply nested replies may be refused.

With v15 and local commands enabled, use `/give Bob arrow 32` or `/give @a tipped_arrow[potion_contents=swiftness] 4`. Counts default to one and are limited to 100 stacks per target. Close open menus and clear the cursor first. A selected inventory that is unavailable or awaiting a change prevents admission of the group. Each recipient gets as many items as fit. Remaining items drop by that player with no pickup delay. Only the recipient can pick them up, even after a restart. A fully inserted portion produces a short-lived visual item and a pickup sound.

For `/give` and `/item replace … with`, a stack can include `custom_data`, durability `damage`, `unbreakable`, `enchantments`, `intangible_projectile` and `potion_contents` on potions, tipped arrows and other items. Copies preserve supported components. Use the matching data pack for enchantments. Both releases accept `bow[enchantments={power:3}]`. The 1.21.4 form `bow[enchantments={levels:{power:3},show_in_tooltip:false}]` also permits hiding the tooltip. Potion contents accept a preset or a compound with `potion`, `custom_color`, `custom_effects` and a translation suffix `custom_name`. A custom effect needs a known id. Projectiles require a positive duration in ticks. Drinks accept a signed duration. Omitting it gives zero ticks and -1 means an infinite duration. The command parser accepts compounds, homogeneous lists, supported text lists, quoted or simple strings, booleans and signed integers. Within `custom_data`, a repeated key keeps the last value. This component also accepts finite floating-point values and explicit Byte, Int and Long arrays. A plain homogeneous list of those integer types becomes an array in 1.21.4 and stays a list in 1.21.8. Fixed sound ranges and the 1.21.8 potion duration scale accept fractional numbers. For example, `/give Bob splash_potion[potion_contents=swiftness,potion_duration_scale=0.5f]` applies a nonnegative multiplier to effect durations. Giving plain air acknowledges up to 100 units without changing inventory.

For a named stack, use `/give Bob stone[custom_name='{"text":"Title","color":"blue"}',lore=['"one"','{"text":"two","bold":true}']]` on 1.21.4. On 1.21.8, use `/give Bob stone[custom_name={text:Title,color:blue},lore=[one,{text:two,bold:true}]]`. The same text forms work for `item_name`. Supported text includes literals, translation keys, key bindings, colors, style flags and nested extras. Events, selectors, scores and NBT lookups in text are unsupported. Lore accepts up to 256 lines.

Both versions accept `item_model`, `tooltip_style`, `rarity`, `repair_cost`, `enchantment_glint_override` and `glider` as item data. Exact `/clear` filters can match inherited values. For example, `stone[rarity=common]` matches ordinary stone. Use `stone[!rarity]` to test for an absent component. Under v15 a glider works in its matching equipment slot. See [Gliding](#gliding).

Use `/give Bob diamond_pickaxe[!max_damage,max_stack_size=8] 8` for stackable tools without a wear limit. Stack sizes range from 1 to 99. Copying a map or a book that carries its own `max_stack_size` can make more than that limit. As on both official servers, a number key moves the whole result into one slot, and the stack is saved and loaded with its count. Clicks fill a slot up to the limit only. Removing `max_stack_size` leaves a limit of one. A positive `max_damage` requires a stack limit of one. For example, `diamond_pickaxe[damage=1800,max_damage=1840]` supplies both values. An item needs both a wear limit and a damage value to wear out. Removing `damage` with `!damage` disables wear. Setting `max_damage` on ordinary stone does not supply `damage`. Use `stone[max_stack_size=1,max_damage=20,damage=0]` to supply both.

Commands and exact item filters use the raw damage, a nonnegative Int. The wear counter uses the smaller of the raw value and the wear limit, or zero without a limit. For example, `bow[damage=385]` has a counter of 384 and still matches `bow[damage=385]`. The counter must fit in 16 bits. Wear rules support limits up to 65,535.

Use `/give Bob cow_spawn_egg[entity_data={id:pig,Age:-100}]` to set a complete entity tag. Both `entity_data` and `block_entity_data` require a string `id`. The spelling is preserved, so `pig` and `"minecraft:pig"` differ in an exact filter. A `bucket_entity_data` compound needs no id. Cod, salmon, pufferfish, tropical fish, axolotl and tadpole buckets inherit an empty compound. Use `cod_bucket[!bucket_entity_data]` to remove it. Storing a tag does not guarantee support for every entity or block it describes.

Block item properties are strings. Use `/give Bob wheat_seeds[block_state={age:"3"}]` or `/give Bob oak_log[block_state={axis:x}]`. An exact filter compares the complete map and preserves spelling, including leading zeroes. Both releases give a light block the default `{level:"15"}`. In 1.21.8 a bee nest or beehive also inherits `{honey_level:"0"}` and a test block inherits `{mode:start}`.

Fish buckets carry `Health` and any true `NoAI`, `NoGravity`, `Silent`, `Glowing` and `Invulnerable` flags in `bucket_entity_data`. A custom name uses the item's `custom_name`. Catching a fish leaves behind its command tags, name visibility, puff level and attack history. For example, use `/give Bob cod_bucket[bucket_entity_data={Health:2.25f,NoGravity:1b}]`. Release accepts a positive finite health value capped at 3 and byte flags of 0 or 1. Release ignores the legacy fields `Age` and `PersistenceRequired`. It rejects unknown bucket data or a conflicting `entity_data`, `block_entity_data` or `use_remainder` component.

On 1.21.4, use `salmon_bucket[bucket_entity_data={type:"large"}]` or `tropical_fish_bucket[bucket_entity_data={BucketVariantTag:117506305}]`. A plain salmon bucket gives medium size. On 1.21.8, use `salmon_bucket[salmon/size=large]` or `tropical_fish_bucket[tropical_fish/pattern=stripey,tropical_fish/base_color=orange,tropical_fish/pattern_color=gray]`. These components set the size, pattern and colors independently. Legacy bucket fields do not override them. The newer release can sample missing values, including the size of a plain salmon.

Both hive items inherit `bees=[]`. Use `beehive[!bees]` to match a missing list. A list such as `bees=[{entity_data:{id:bee},ticks_in_hive:5,min_ticks_in_hive:10}]` carries ordered records. Each needs both timers. Its optional entity tag may omit `id`. These commands store and query hive occupants. They do not simulate bees.

For suspicious stew, use `/give Bob suspicious_stew[suspicious_stew_effects=[{id:night_vision,duration:100}]]`. Effects keep their order. An omitted duration means 160 ticks. Armor and banner arguments accept `trim`, `dyed_color`, `banner_patterns` and `base_color`. Named patterns and materials use the active registries. A compiled filter stops matching if a referenced name resolves to a different entry after a reload.

For a filled box, try `/give Bob shulker_box[container=[{slot:2,item:{id:stone,count:7}}]]`. The `container` component uses zero-based slots from 0 through 255. Each entry must be valid. If a slot appears twice in a command, the last entry wins. Placing a shulker box requires all occupied slots to fit its 27 slots and all contents to be readable. The `bundle_contents` and `charged_projectiles` components take ordered lists of stacks. The `use_remainder` component takes one stack, for example `stone[use_remainder={id:bowl}]`.

For a preloaded crossbow, try `/give Bob crossbow[charged_projectiles=[{id:arrow},{id:tipped_arrow,components:{potion_contents:{potion:harming},intangible_projectile:{}}}]]`. Charges keep their order. The `intangible_projectile` marker prevents arrow recovery. In commands its value must be a compound. Both versions discard any extra fields on this marker. An empty charge list `[]` gives a crossbow its default, while `!charged_projectiles` removes the component until the next load.

To preload a rocket, try the following command.

```text
/give Bob crossbow[charged_projectiles=[{id:firework_rocket,components:{fireworks:{flight_duration:2,explosions:[{shape:burst,colors:[I;16711680],has_trail:true}]}}}]]
```

The `fireworks` component accepts up to 256 explosions. Each uses the same fields as a star's `firework_explosion` component. Choose `small_ball`, `large_ball`, `star`, `creeper` or `burst` for `shape`. Optional fields are `colors`, `fade_colors`, `has_trail` and `has_twinkle`. Commands use the low byte of `flight_duration`. A plain rocket has flight duration one. An empty `fireworks={}` override or `!fireworks` gives duration zero.

Use `/give Bob iron_chestplate[damage_resistant={types:"#minecraft:is_explosion"}]` to protect the chestplate from durability loss due to explosions, including fireworks. The wearer still takes damage. The field names a damage type tag in the active data packs. Replacing the tag replaces the item's original protection. For example, `/give Bob nether_star[!damage_resistant]` gives a star that explosions can destroy. Dropped items resistant to `minecraft:in_fire` resist ignition as well. A tag containing only `minecraft:lava` protects against direct lava damage while allowing the item to catch fire.

Child stacks use `id`, optional `count` and optional `components`. Missing counts and counts outside 1 through 99 default to one in these arguments. Indexed slots also enforce the child's stack limit. Supported child fields include durability, `max_stack_size`, custom data and names, named trims, banner patterns, base colors, potion contents, stew effects, instruments, use cooldowns and further nested stacks. Commands can remove a default with `!`, as in `chest[!container]`. An explicit empty list and a removal have different effects on filters. Copying or querying an item requires a supported representation for each component. These command forms do not establish gameplay support for every component.

An item argument is limited to 32,767 bytes. The parser accepts up to 1,024 values and 16 levels of compound or list nesting. A resulting stack can carry up to six added or removed components in addition to durability. Nested stack lists share a budget of 4,096 slots including gaps.

For a named goat horn, try `/give Bob goat_horn[instrument=sing_goat_horn]`. Names resolve against the synchronized instrument registry. An inline value supplies a sound, duration in seconds, range and description. For example, use `/item replace entity Bob weapon.mainhand with goat_horn[instrument={sound_event:"minecraft:block.bell.use",use_duration:1.99f,range:19.5f,description:"Bell"}]`. The sound can also be an inline event such as `{sound_id:"example:call",range:8f}`. The instrument duration and range must be finite and positive. On both releases, a plain description is a string. The command also accepts a single `text` or `translate` field.

In 1.21.8, a plain horn matches `*[instrument]`. In 1.21.4 it does not. On both versions, `*[instrument=ponder_goat_horn]` matches an explicitly assigned Ponder holder. To count those stacks without removing any, use `/clear Bob *[instrument=ponder_goat_horn] 0`.

Use `use_cooldown={seconds:2.5f,cooldown_group:"example:tools"}` to set a positive finite duration and an optional group. The group defaults to the item's own key. Ender pearls and chorus fruit default to one second and wind charges to half a second. A stack such as `ender_pearl[!use_cooldown]` removes the default. Exact filters compare both the duration and any explicit group.

To set an equipment slot, try `/give Bob stone[equippable={slot:head,equip_sound:"minecraft:block.bell.use"}] 3`. The same component works with `/item replace`. You can specify a registered sound or an inline sound such as `equip_sound:{sound_id:"example:wear",range:3f}`. The component accepts `asset_id`, `camera_overlay`, `allowed_entities`, `dispensable`, `swappable` and `damage_on_hurt`. An entity list can be empty, a single name, a list of names or a tag such as `"#demo:players"`. Version 1.21.8 also accepts the saddle slot, `equip_on_interact`, `can_be_sheared` and `shearing_sound`. Use `iron_helmet[!minecraft:equippable]` to remove this component. The commands preserve these fields when copying a stack. Other component removals are unsupported.

With local commands and player rules enabled, query one online player with `/attribute Bob minecraft:movement_speed get`. Use `base get` to ignore modifiers, or `modifier value get minecraft:effect.speed` to read an active modifier. A trailing finite decimal scale leaves the chat value unchanged and multiplies the number that `execute store result` receives, which is then cut toward zero. The queries cover every attribute that players have: 28 on 1.21.4, and `camera_distance` as well on 1.21.8. They also work while the world is frozen.

With world operations enabled, `/attribute Bob scale base set 2`, `base reset`, `modifier add demo:big 0.5 add_multiplied_base` and `modifier remove demo:big` change a player. Bases and modifiers stay through leaving, a restart, another dimension and the way back from the End. Death ends the modifiers and keeps the bases. An item or an effect whose modifier has the same id takes the place of the one from the command. One attribute holds up to 64 such modifiers, and an id has up to 256 bytes. The command cannot take away what an active effect, an enchantment or the kind of an item gives; the official servers can, until the source is renewed. A changed `scale` is stored and sent to clients, but the server still treats the body as one of ordinary size.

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

With player rules v15 and the data packs loaded, use `/advancement grant <players> only <advancement> [criterion]` to award missing criteria. Use `revoke` to clear progress. Replace `only` with `from` for the selected node and its descendants, `until` for the node and its ancestors, or `through` for both directions. Use `everything` without a node to address the whole book. A criterion can be named only with `only`.

The server remembers which criteria each player earned and when, along with recipe highlights and the open and filter settings of the four recipe books. A completion can grant experience, unlock recipes, roll named loot tables and run a data pack function. Functions run in the player’s context using the supported function command set. The function identifier comes from the active advancement definition. This does not enable player commands. If an advancement reward does not fit in the inventory, the remaining stacks fall at the player’s feet with pickup reserved for that player. Revocation leaves earlier rewards with the player. Earning the advancement again can grant the rewards again. The client receives the visible part of the tree and subsequent changes. Automatic progress depends on the gameplay events and condition types implemented by the server. A definition in a data pack alone does not guarantee that its trigger can fire. The [criterion audit](ADVANCEMENTS.md) lists the event source and known missing facts for each official criterion.

Under v15 with local commands enabled and compatible tables loaded, use `/loot give <players> loot <table>`, `/loot spawn <x> <y> <z> loot <table>` or `/loot insert <x> <y> <z> loot <table>`. The give form rolls once and distributes a copy to each selected player in the same dimension. Insertion addresses the physical chest or barrel. A double chest has two independently addressable halves. Command feedback counts the stacks accepted. A partial player insertion keeps the items that fit, but only a whole stack contributes to the result. In a chest, even a full compatible slot counts as a match. An incompatible full chest returns zero stacks and still succeeds.

Functions and enabled command blocks can use these three destinations, including after an execution frame changes position or actor. Use execute store result for the stack count and execute store success for the outcome. A whole table can also take the place of the name, as in `/loot give @s loot {pools:[{rolls:1,entries:[{type:"minecraft:item",name:"minecraft:stone"}]}]}`. The world reads such a table when it runs the command.

At permission level 2, `/loot spawn 0 -58 0 mine 0 -60 2 diamond_pickaxe` rolls the drops of a supported block at the source position. It leaves the block and its inventory in place. A named chest gives its name to the item. A shulker box can also copy its slots or its sealed table and seed. A decorated pot keeps its sides. This form requires a plain, explicit diamond pickaxe.

Use `/loot replace entity @e[tag=z] weapon loot minecraft:blocks/dirt` to equip a tagged zombie. A supported nonplayer slot accepts one stack from a named table. For a chest minecart, `/loot replace entity @e[tag=c] container.0 5 loot minecraft:blocks/stone` reports five slots when the four following slots are empty. Circuit declines a range that would have to clear other items. It also declines player and block replacement, empty and multiple-stack replacement rolls, other mining tools and destinations, and the `kill` and `fish` sources.

These forms use the same deferred command and stores in chat, functions and command blocks. The replay log keeps the request and selected identities, and the tick reads the source and rolls the loot before committing the result. The [recordings](../tests/fixtures/loot/README.md#needs-a-recording) cover replacement replies and mining drops. The new forms use the existing stack or slot counts for stores, pending direct measurements on the official servers. The command menu includes the complete argument tree, including paths without execution support.

These commands can name a block table available to both compilers. For example, `/loot give @s loot minecraft:blocks/barrel` uses the active pack's table without a source block entity. A survival break at a barrel can copy its name and spills the contents separately. A filled shulker box carries its slots in the dropped item. See [loot coverage](DATA_PACKS.md) for the remaining special cases.

Structure inventories can keep a named loot table until first use. With a nonzero seed the contents depend only on that seed. Without a seed, or with zero, the first use draws from the random sequence of the table, so that the order of opening decides. This includes decorated pots, hoppers, dispensers, droppers and shulker boxes. The shuffle uses the inventory's own slot count. Inspecting saved block data leaves the table sealed. Reading actual items, activating a dispenser or transferring contents through a hopper can reveal the items. Keep the referenced tables available on restart.

Tables can reference other tables and use weighted entries, empty entries, ordered item tags, alternatives, groups and sequences. Supported modifiers include item counts and limits, durability, smelting, enchantments, potion types, stew effects, instruments and ominous bottle levels. Shipwreck and underwater ruin tables can turn a map into a buried treasure map when the search finds a target. Other exploration map settings leave the map blank. Unsupported conditions or modifiers can make the whole table unavailable. A saved named chest, trapped chest or barrel needs the selected pack and no explicit item list. A successful player opening can earn a container loot criterion. Automated access resolves the contents without awarding player credit.

Use `/setworldspawn [x y z] [angle]` with player rules v15 to move the shared overworld spawn. Omit the coordinates to use the command position. The angle defaults to zero and a relative angle uses the execution rotation. The command can point into unloaded terrain or outside the build layers. The compass of a client keeps twelve bits of the height, so 5000 is shown as 904, like on the official server. Choose a safe landing area within the session’s movement range. Executing it in another dimension returns zero and leaves the overworld unchanged.

A moved spawn updates the client compass and the center of the start tickets. A scheduled command runs after the ticket phase, so its ticket change takes effect at the next chunk phase. Saving preserves the original generator reference separately from the spawn override. Anvil export writes the chosen foot height to `SpawnY`.

Use `/spawnpoint [players] [x y z] [angle]` under player rules v15 to set a forced personal respawn point. Omit the target for yourself. An omitted position uses the block at the command source's feet, and the default angle is zero. Absolute coordinates are integers. Relative (`~`) and local (`^`) coordinates can include fractions. For example, `/spawnpoint @a ~ ~ ~ ~90` assigns your block and heading plus 90° to everyone. The source dimension determines the destination, even when a selected player is elsewhere. `/execute in minecraft:the_nether run spawnpoint @s ~ 64 ~` uses the scaled horizontal source coordinates in the Nether.

The selected group must fit the command queue before any request is admitted. A successful reply follows all player updates. The operation leaves the shared world spawn unchanged. Locations beyond build height can be saved. They do not guarantee a safe landing.

Use `/playsound <id> [source] [players] [x y z] [volume] [pitch] [minimumVolume]` to send a named sound. The defaults are master, yourself, your position, 1, 1 and 0. Arguments are positional. A listener within 16 blocks, extended proportionally by volume above 1, receives the ordinary sound. A positive minimum sends out-of-range listeners a sound two blocks toward the source at that minimum volume. Pitch ranges from 0 to 2, minimum volume from 0 to 1. `/stopsound <players> [source] [id]` stops matching sounds. Use `*` as the source before an ID to match all sources. Sources are master, music, record, weather, block, hostile, neutral, player, ambient, voice and, in 1.21.8, ui. The client needs the sound in its own resources.

Use `/particle <name> [x y z] [dx dy dz speed count] [normal|force] [viewers]` for any particle of the selected version. For example, `/particle flame ~ ~1 ~ 0.1 0.2 0.1 0 8 force @a` sends eight flame particles above you. Relative and local axes work for the position and offset. Offsets have no horizontal centering. Speed and count are nonnegative. Normal delivery requires less than 32 blocks from the center of each viewer's block. Force increases this to 512. Both modes keep the client's particle settings and only reach the current dimension. Particles with a block, an item, a color, a target or another option take it in braces after the name, for example `/particle dust{color:[1,0,0],scale:2} ~ ~1 ~`. An unknown or missing option is refused with the message of the official server.

These effects require the same authorized offline command path as `/list` and use the supported player selectors. They operate on the current audience and have no persistence. A successful reply confirms server dispatch, without indicating what was rendered or heard.

Use `/say <message>` to announce a message, `/me <action>` to describe an action, or `/msg <players> <message>` for a private message. The aliases `/tell` and `/w` work like `/msg`. For example, `/tell Bob Meet me here` replies only to you and Bob. The sender receives an echo for each recipient, including a recipient with chat hidden. Sending to yourself produces an echo and an incoming message.

Players can use `/me`, `/msg` and, on a team under rule set 15, `/teammsg` without operator privileges. Level 2 is required for `/say`, for selectors as private message targets and for expanding selectors in the message. For example, `/msg @a[name=!Bob] Meet at spawn` addresses everyone except Bob. Below level 2, selectors in the message stay literal. The sum of encoded names in an expansion must fit half the maximum frame. Offline private echoes must fit 8 MiB in total.

Only connections displaying full chat receive these messages. A player using the commands-only setting can still send. Turning off `sendCommandFeedback` leaves private messages and their echoes visible. Clients with only the minimal chat registry receive message commands as translated system components, even when the sender signed the command. Those components have no signature and do not advance the recipient's chat index or signed history. Ordinary signed chat still uses the registry's `minecraft:chat` entry.

As on the official servers, each chat message or command adds 20 to a count that falls by one each tick, and a player who reaches 200 is disconnected. Operators are not disconnected for this. While the world is frozen the count keeps falling. What the official servers do then is unconfirmed.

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

Use `/bossbar list` to see all bars, including hidden ones. To check a bar, use `/bossbar get minecraft:timer value` or replace `value` with `max`, `visible` or `players`. The player list includes online members even when the bar is hidden. A query following a change waits for its result. With command feedback enabled, other operators also receive the value reply. The list stays private.

With local commands enabled, the client receives the command syntax for `/difficulty`, `/forceload` and `/gamerule` on login and respawn. When player rules are active, the client also receives `/gamemode`, `/rotate`, `/teleport`, its `/tp` alias, `/title` and `/tellraw`. Current worlds also advertise `/bossbar add`, `/bossbar list`, `/bossbar get`, `/bossbar set` and `/bossbar remove`. Tab suggests existing IDs for `get`, `set` and `remove`. After `/bossbar set minecraft:timer players `, it offers online names and selector syntax with localized help. A prefix like `timer` also matches a path in the default `minecraft` namespace. The client may suggest a broader range of entities and selectors than the modes and filters above. Use `/difficulty` to check the current setting. The choices are `peaceful`, `easy`, `normal` and `hard`. A change updates every connected client. The next server start applies the configured difficulty again.

Use `/gamerule <name>` to read a world rule and `/gamerule <name> <value>` to change it. For example, `/gamerule doDaylightCycle false` stops the daylight cycle. A query includes earlier changes in the same input batch, and saved worlds retain the settings. Use the exact rule name for the selected version. Boolean values accept lowercase `true` or `false`, optionally in single or double quotes. Integer values are signed 32-bit numbers subject to the [work limits](#work-limits). The experimental `minecartMaxSpeed` requires the minecart improvements pack. Circuit rejects a `spawnChunkRadius` that would load chunks outside the world border, even if the player is elsewhere. Set it to 0 to disable the spawn ticket. A border or queue failure leaves the previous setting intact and returns a local error. Turning off `sendCommandFeedback` suppresses successful game rule and clock replies, including the confirmation of that change. Errors remain visible. Circuit stores `spectatorsGenerateChunks`, but changing it has no effect on the loading and simulation tickets issued to spectators.

With local commands enabled, use `/forceload add <x> <z> [<x2> <z2>]` to keep chunks loaded in the operator's current dimension. The Overworld, Nether and End have independent lists. Use block coordinates, including negative integers or offsets such as `~` and `~-16`. The two positions select an inclusive rectangle of up to 256 chunks. For example, `/forceload add -16 0 15 15` marks the two chunks on either side of X = 0. Use `/forceload query` to list marked chunks or `/forceload query <x> <z>` to check one. Replies show chunk coordinates. Use `/forceload remove` with the same coordinates or `/forceload remove all` to clear the marks. A query sees earlier changes in the same batch. Large lists can exceed the message limit, in which case use single-column queries.

Circuit rejects an entire change if it cannot queue all tickets or the required two-chunk loading ring would cross the world border. Anvil import and export preserve permanent Overworld marks in both supported versions, even when the marked terrain has yet to generate. In worlds with dimension conversion enabled, each dimension has its own list. The first tick loads the marked columns. Conversion works with local commands disabled. See [forced chunks in saved worlds](PERSISTENCE.md#anvil-import-and-export) for the file formats and limits.

On **1.21.4**, a repeated command can affect which marks survive a clean stop. The last chunk visited by a valid addition or removal decides whether to save that dimension's entire list. It does not change the decision for other dimensions. If that chunk was already in the requested state, a clean restart restores the previously saved list. For example, run `/forceload add 0 0` twice in a fresh world before the first autosave. The chunk stays loaded during play, but the mark is absent after a clean restart. A rectangle visits its maximum X and Z corner last. A subsequent change can make the list eligible for saving again. Queries have no effect on this decision.

On **1.21.8**, a clean stop saves the current marks even after a duplicate request. On both versions Circuit uses the live tickets in its recovery checkpoints and replays the durable log after an interruption.

Use `/rotate <player> <yaw> <pitch>` to send angles to a connected player. Angles can be absolute or relative (`~`). Use `facing <x> <y> <z>` in place of the two angles for a point in world, relative or local coordinates, or `facing entity <player> [feet|eyes]` for a player. Use the single-player selectors described above. Without player rules, use exact names, `@s` or `@p` for the sender. General selectors, non-player targets and full error feedback are not supported.

Direct angles only send a packet. A `facing` turn also sets the direction for subsequent relative angles and local coordinates in the same input batch. Positions still use the last accepted movement. Eye height accounts for sneaking, flight and low ceilings. Small angle differences can affect local coordinates after a turn. Switching to spectator mode while crawling can also give a different eye height.

In v15 a direct `setblock` command accepts one configured species in any dimension. For example, place a cow spawner with the following command.

```text
/setblock 14 -59 6 spawner{SpawnData:{entity:{id:"minecraft:cow"}},Delay:1s,MinSpawnDelay:200s,MaxSpawnDelay:200s,SpawnCount:4s,SpawnRange:4s,RequiredPlayerRange:16s,MaxNearbyEntities:6s}
```

Use a quoted, fully qualified identifier for one of these species.

- Farm animals include `minecraft:cow`, `minecraft:pig`, `minecraft:sheep` and `minecraft:chicken`.
- Hostile and neutral mobs include `minecraft:endermite`, `minecraft:creeper`, `minecraft:spider`, `minecraft:cave_spider`, `minecraft:warden`, `minecraft:enderman`, `minecraft:silverfish`, `minecraft:iron_golem`, `minecraft:zombie`, `minecraft:drowned`, `minecraft:zombified_piglin`, `minecraft:husk`, `minecraft:skeleton`, `minecraft:wither_skeleton`, `minecraft:stray`, `minecraft:bogged`, `minecraft:slime` and `minecraft:magma_cube`.
- Fish include `minecraft:cod`, `minecraft:salmon`, `minecraft:tropical_fish` and `minecraft:pufferfish`.

Provide all eight fields without spaces, in any order. On 1.21.8, a command with just `SpawnData` uses the default times, ranges and counts. If supplying any numbers, give all seven and end each decimal number with `s`. Delay accepts -1 through 32767. Use a positive minimum and maximum up to 32767 with the maximum at least the minimum. The other four fields permit 1–16 spawns, a spawn range of 1–8, an activation range of 1–32 and a nearby limit of 1–64. The command rejects `fill` with spawner data.

A spawner can also choose from several candidates. Give them in `SpawnPotentials`, each with a `weight` and `data`. Every pulse draws the creature of the next one. `SpawnData` is the first creature and may be missing. In this form the timing fields are optional.

```text
/setblock 14 64 6 spawner{SpawnPotentials:[{weight:1,data:{entity:{id:pig}}},{weight:3,data:{entity:{id:zombie,IsBaby:1b},custom_spawn_rules:{block_light_limit:[0,7],sky_light_limit:[0,15]}}}]}
```

A candidate accepts `IsBaby`, `NoAI`, `NoGravity`, `PersistenceRequired`, `Silent`, `Size` and `Pos` where its kind has them, an `equipment` table, and light limits that replace the usual rules for its place. Names, health, passengers and items are refused. Spawn eggs do not change such a spawner, and minecarts carry only one species.
 A plain block placement has no configured species.

Only the four farm animals are available inside `execute store` or `return run` placements. A configured cage runs near a player even if `doMobSpawning` is off. At zero delay, failed placement leaves it ready to retry. Reaching the nearby limit for the selected species or making at least one successful placement restarts the clock. A zombie and a drowned count separately.

Farm animals need a lit grass site. The eight hostile and neutral choices require non-Peaceful difficulty and a stable light snapshot. They can appear in open air without a floor. Endermites and zombified piglins accept adjusted light through 11. So do silverfish, piglins, piglin brutes, zoglins and breezes. Hoglins, shulkers, phantoms and snow golems accept any light. Wolves need light of at least 9 and a floor of grass block, snow, snow block, coarse dirt or podzol. Striders accept any light and any fluid, but the first cell above them that is not lava must be air. Both ignore the difficulty. The others use randomized darkness checks and require zero block light. In the Nether they accept block light through 7 instead. Only drowned among these eight can occupy water. Fish can spawn on Peaceful. They need water below, at and above the target cell, from 13 blocks below sea level through sea level. Sea level is 32 in the Nether and 0 in the End. Tropical fish in lush caves can also use other depths. Clearance for salmon reserves space for the largest size before selecting the variant.

The local command handler accepts integer absolute and relative coordinates, plus local coordinates under v15, for `setblock` and `fill`, supported `summon` inputs, `xp` and `experience` additions and assignments, and player-rule `effect` and `kill` actions. Block arguments use the fixture block-state notation. Effects accept an online player's name or a player selector. For example, use `/effect give @a[level=5..] speed 30` and `/effect clear @p[name=Bob] speed`. With no effect name, `clear` removes all of each selected player's effects, including those queued earlier in the same tick. If the group does not fit in the command queue, the server queues none of it. For compatibility, the bare `@e` in an effect command still means online players. These test-world controls do not implement a complete operator console or general selector language.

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

On v15, `/place feature <id>`, `/place jigsaw <pool> <target> <depth>` and `/place structure <id>` run in the live level. Follow the arguments with three coordinates or use the source position. Depth ranges from 1 to 20. A direct command or a plain function line can request an entry supported by the active generator in loaded columns. Jigsaws and structures require a compatible structure program. The generator leaves unsupported entries alone. These branches do not yet provide the official replies or stored results.

Use `/place template demo:hut ~ ~ ~ clockwise_90 left_right` with local commands enabled to place `data/demo/structure/hut.nbt` from a configured data pack. Without coordinates the origin is the sender's block position. After the coordinates, choose `none`, `clockwise_90`, `180` or `counterclockwise_90`, then optionally `none`, `left_right` or `front_back`. Placement mirrors before rotating about the origin. Only full integrity is supported.

Supply a gzip-compressed NBT structure for the world's data version with one palette, no entities and no block entity data. The supported set includes stone, cobblestone, planks, wool and logs with an explicit axis. Omitted cells and `structure_void` preserve existing blocks. Explicit air clears them. Circuit checks the entire transformed footprint before queuing writes, so even a gap that extends into an unreadable column can prevent placement. A queue confirmation reports the number of writes requested.

Each side may span up to 48 blocks. The template decoder accepts at most 32,768 block entries, 2 MiB compressed and 4 MiB expanded. At startup Circuit examines up to 64 templates in resource name order and retains at most 131,072 writes across the index. An individual placement must fit `commandModificationBlockLimit`. A single function chain may queue up to 32,768 block writes in total.

### Presentation faults

A report that starts with `Presentation mismatch` on the error output means that Circuit simulated a turn but could not turn its records into packets. The server keeps running. It leaves out the effects of the affected action and sends nearby players the current blocks, entities and inventory again. Replies to commands, moves by a pearl or gateway and opened or closed windows are still delivered. The same holds for actions while the world is frozen. The world and its saves are not affected. An item, block, chunk, trade, recipe or map that no packet can hold is shown without its data, or left out if nothing else is possible. Each kind is reported once until the server restarts, together with the records that led to it. Please include the whole report in an issue. Errors of the simulation, the storage and the world state still stop the server.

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
| `online-mode` | `true` | Verify sessions over HTTPS unless explicitly disabled |
| `enforce-secure-profile` | `true` | Require signed player messages in online mode |
| `motd` | `A Circuit server` | Server-list text sent again on entry to play. An empty value stays empty. |
| `hide-online-players` | `false` | Omit player names from server-list responses. Query still names them, as on official servers |
| `enable-query` | `false` | Serve UDP Query on the game bind address. Full status includes the world directory name and the names of all players, also of those who do not allow server listings |
| `query.port` | `25565` | UDP Query port, independent of the TCP game port |
| `max-players`, `max-connections` | 20, 256 | Players in play and total open sockets including login and status |
| `max-logins-per-address` | 32 | Sockets of one address (IPv6: one /64 network) that have not joined yet, once half of `max-connections` is in use. Further ones are closed. Players in play do not count. `0` disables the limit, for example behind a proxy |
| `compression-threshold` | 256 | Bytes before compression, or `-1` to disable |
| `max-queued-bytes` | 16777216 | Output limit per connection |
| `login-timeout`, `keep-alive-timeout` | 30, 15 | Seconds for login through configuration and for a keep-alive reply |
| `view-distance`, `simulation-distance` | 6, 4 | Sent radius of 2–32 chunks and simulated radius of 1–8 |
| `pause-when-empty-seconds` | 60 | Delay until simulation pauses without players. Zero or less disables pausing |
| `game-mode` | `survival` | Initial `survival` or `creative` mode, or `adventure` or `spectator` with v15 |
| `force-game-mode` | false | With v15, apply the default mode to every login and to all connected players when the default is set |
| `allow-local-commands` | `false` | Give every connected player access to the local testing commands. Requires offline login and a literal `127.0.0.1` or `::1` bind address |
| `enable-command-block` | `false` | Run command blocks in v15. Saved commands can change the world. Enable only on trusted maps. |
| `difficulty` | `easy` | `peaceful`, `easy`, `normal` or `hard` |
| `level-seed` | Unset | A signed integer or text for the new world. See the seed rules below. |
| `seed`, `floor-y` | 1, −61 | New worlds retain these values across restarts. The seed is a signed 64-bit decimal integer. |
| `level-type`, `generator-settings` | Unset | Set both for a [layered flat overworld](#layered-flat-overworld) or use only a [preset ID](#custom-terrain-profiles) |
| `game-rule.<name>` | Bundle defaults | Initial boolean or integer rule value for a new world |
| `world-directory` | Unset | Save directory, equivalent to `--world` |
| `autosave-ticks`, `log-sync-ticks` | 6000, 20 | Checkpoint and input-log synchronization intervals |
| `on-fault` | `contain` | After a fault inside a tick, `contain` [repairs the world and restarts](PERSISTENCE.md#input-that-cannot-be-executed). `stop` ends the server. Equivalent to `--on-fault`. |
| `bonus-chest` | false | Enable a [starting chest](#starting-chest) for a new v15 world |
| `spawn-monsters` | false | Enable [natural monster spawning](#natural-monster-spawning) at creation or import with `player-rules=v15` |
| `spawn-water-ambient` | false | Enable [natural fish spawning](#natural-fish-spawning) at creation or import with `player-rules=v15` |
| `experimental-passive-spawning` | false | Enable [experimental animal groups](#experimental-plains-animals) at world creation |
| `omit-pristine-columns` | false | Omit exact terrain matches and, with v15, literal empty columns or exact custom terrain in the Nether and End |
| `entity-namespace` | Unset | Persistent identity UUID, equivalent to `--entity-namespace` |
| `player-rules` | `false` | Set to `true` (v14), `v15` or [`survival`](#fresh-survival-world) (v15 with generated world defaults) to save player state and validate movement. Requires `entity-namespace` |
| `bug-report-link` | Empty | HTTP(S) address shown in the client server links menu |
| `accepts-transfers` | `false` | Allow inbound transfers through the regular login and admission checks |
| `white-list` | Saved value or `false` | Require a listed UUID or operator at login |
| `enforce-whitelist` | `false` | Remove connected players outside the [whitelist](#access-lists) |
| `enable-status` | `true` | Answer requests of the server list |
| `rate-limit` | `0` | Average packets per second above which a player is disconnected, zero disables the limit |
| `hardcore`, `pvp`, `allow-nether` | `false`, `true`, `true` | [World rules](#official-serverproperties) of the operator, with v15. `hardcore` makes a new world hardcore: it stays hard, and players who die return as spectators. A saved or imported world keeps its own. |
| `max-world-size`, `max-chained-neighbor-updates` | 29999984, 1000000 | Their limits, with v15 |
| `spawn-protection` | `0` | Distance from the world spawn within which only operators change blocks |
| `entity-broadcast-range-percentage` | `100` | Scale of the entity tracking distances, from 10 to 1000 |
| `op-permission-level` | `4` | Level assigned by `op`, from 0 to 4 |
| `player-idle-timeout` | Saved value or `0` | Disconnect inactive players after this many minutes, zero disables the limit |
| `resource-pack` | Empty | Client resource pack URL offered at login |
| `resource-pack-id` | Derived | Nonzero lowercase UUID in dashed form |
| `resource-pack-sha1` | Empty | Optional 40-character hexadecimal digest |
| `resource-pack-prompt` | Empty | Optional text component in JSON |
| `require-resource-pack` | `false` | Disconnect a client that explicitly declines the offer |
| `builtin-pack` | Unset | A [built-in experiment](#built-in-experiments) from the matching official jar. Repeat the line for several |
| `vanilla-server-jar`, `data-pack` | Unset | Matching official jar followed by optional pack directories or zip files |
| `biome-reports` | Unset | Directory containing the selected version's generated biome reports for named climate sources |

### Official server.properties

`--serve --properties <path>` reads an official `server.properties`. Its directory becomes the server directory, which holds the access lists and the world. `--config` and command-line options override it and supply what the official file cannot say, such as `game-version`, `player-rules`, `vanilla-server-jar` and `biome-reports`.

```bash
"$server" --serve --properties servers/home/server.properties --config home-extra.properties
```

As on the official server, a missing file is created with the defaults, and every start writes the file back with all keys in alphabetical order. Unknown keys stay, comments do not. Values that cannot be read get their default. While the server runs, only `whitelist on`, `whitelist off` and `setidletimeout` write the file. They replace changes made to it since the start.

| Property | Effect in Circuit |
| --- | --- |
| `server-ip`, `server-port` | As officially. An empty address listens on all interfaces, unlike Circuit's own default. |
| `level-name` | A directory below the server directory. An absolute path or one with `..` is refused. Use `--world` for a world elsewhere. |
| `level-seed`, `level-type`, `generator-settings`, `generate-structures`, `spawn-monsters` | Used once for a new world. Every type but `flat` needs `player-rules=v15`, the official jar and the biome reports. `single_biome_surface` is refused. |
| `max-players`, `online-mode`, `motd`, `gamemode`, `force-gamemode`, `difficulty`, `allow-flight`, `enable-command-block`, `accepts-transfers`, `enforce-secure-profile`, `hide-online-players`, `pause-when-empty-seconds`, `network-compression-threshold`, `bug-report-link` | As officially |
| `view-distance`, `simulation-distance` | Limited to 2–32 and 1–8. The start reports a changed value. |
| `white-list`, `enforce-whitelist`, `op-permission-level`, `player-idle-timeout`, `broadcast-console-to-ops` | See [Access lists](#access-lists) |
| `enable-status` | `false` closes requests of the server list without an answer |
| `rate-limit` | Packets per second, averaged over the last seconds. A player above it is disconnected, operators too. 0 is off. |
| `spawn-protection` | Only operators change blocks this near to the world spawn in the overworld, at any height. The block or liquid in view decides, so water can still be poured into the square from a block outside it. It is off while there are no operators. |
| `entity-broadcast-range-percentage` | Scales the distance at which entities are sent, up to the view distance |
| `enable-query`, `query.port` | As officially |
| `hardcore` | Decided when the world is created. The world stays hard, whatever the `difficulty` command says, and a player who dies respawns as a spectator |
| `pvp` | `false` stops all damage that a player causes to a player |
| `allow-nether` | `false` closes Nether portals in the overworld. Commands still reach the Nether. |
| `max-world-size` | The farthest coordinate at which a Nether portal lets anyone out. It does not move the world border. |
| `max-chained-neighbor-updates` | Neighbor updates one change may cause, 0–1,000,000. Circuit uses 1,000,000 for larger or negative values in this file and reports it at startup. |
| `resource-pack` and its companions | A usable offer is sent. Unusable parts are reported and left out. |
| `initial-enabled-packs` | The [built-in experiments](#built-in-experiments) of a new world, after `vanilla`. Other names are reported and left out. |

These are kept in the file but have no effect yet: `enable-jmx-monitoring`, `enable-rcon` with its port and password, `function-permission-level`, `initial-disabled-packs`, `max-tick-time`, `prevent-proxy-connections`, `region-file-compression` and `text-filtering-config`. The start names each one that differs from its default. `broadcast-rcon-to-ops`, `log-ips`, `sync-chunk-writes` and `use-native-transport` have no counterpart in Circuit and are not reported.

The file can hold passwords. Circuit creates it readable by its owner only and keeps the permissions of an existing file.

### Joining a world

On entry, Circuit sends the server description without an icon. A description that exceeds the 65,535-byte modified UTF-8 limit for a single NBT string travels as two adjacent literal text components. The entire server-list response, including JSON escapes and server metadata, must still fit in 32,767 UTF-16 units. Formatting across the split has not been verified in the graphical client.

Current offline player sessions on 1.21.8 show players on the locator bar when the `locatorBar` game rule is on. Rule set 15 shows nearby players by block, more distant players by chunk, and the most distant players by direction. Changing the view distance or crossing a column edge can change the marker type. Circuit never broadcasts a new exact position outside its local range, even when the observed server continued sending exact positions after small moves. Bearings are computed in radians and may differ slightly from the observed floating-point values.

Sneaking and invisibility hide a player's marker. Wearing a carved pumpkin, a player head or any mob head or skull also sets the effective transmit range to zero. The base range stays unchanged. Only spectators can see other spectators. Circuit removes spectator markers immediately when the viewer returns to creative mode. The observed 1.21.8 server kept the markers through this transition. A returning player keeps their profile identity.

With rule set 15, use `/waypoint list` to list transmitters in the current dimension. Use `/waypoint modify Bob color red` or `/waypoint modify Bob style set demo:star` to change a marker. A marker without an explicit color uses the team color when available. Set a player's range with `/attribute Bob waypoint_receive_range base set 32` or `/attribute Bob waypoint_transmit_range base set 32`. Supported living entities can transmit and have a default range of zero. Movement within a tick remains outside this scope. Changing the server list privacy settings does not hide players in the world.

The server sends the border at entry and again after a same-world respawn. Under v15 a moving border continues while ticks are frozen. A save keeps the remaining duration. With a positive damage amount, Survival and Adventure players take damage when their feet are outside the border by more than the buffer. Respawn refreshes the clock without resending the server description.

### Client resource pack

To offer one pack during connection setup, give clients a URL they can reach. Set each property once in the configuration file. The server sends the URL, identifier, optional SHA-1, prompt and requirement flag. The client downloads the pack. The operator supplies and hosts the content.

```properties
resource-pack=https://example.org/server-resources.zip
resource-pack-prompt={"text":"Use the server resources?"}
require-resource-pack=false
```

Omitting the identifier derives a version 3 UUID from the exact UTF-8 URL. With no URL, omit the other values or leave them empty and keep the requirement disabled. This setting leaves the gameplay data pack stack unchanged.

An offer waits for a terminal response before play. Accepting the offer or reporting a completed download is an intermediate step. An explicit decline disconnects the client if the pack is required. A client that reports a failed download, invalid URL, failed reload or discarded pack can still reach play on either release. The response does not prove what the client loaded.

### Natural fish spawning

Set `spawn-water-ambient=true` when creating a v15 world or importing an Anvil world with v15 rules. The default is false. Circuit saves the decision in its native checkpoint. Omit the setting when reopening a world to use its saved choice. A conflicting setting stops startup before replay. Anvil exports leave server configuration files untouched.

With this option enabled, non-spectator players can trigger schools in active Overworld chunks. The rule works on Peaceful difficulty and respects `doMobSpawning`. It runs independently of monster and livestock spawning. Candidates need free space in water, more than 24 blocks and at most 64 blocks from the nearest player, outside the world spawn exclusion area.

| Habitat | Eligible fish |
| --- | --- |
| Ocean and deep ocean | Cod |
| Cold and deep cold oceans | Cod and salmon |
| Frozen and deep frozen oceans, rivers and frozen rivers | Salmon |
| Lukewarm and deep lukewarm oceans | Cod, tropical fish and pufferfish |
| Warm ocean | Tropical fish and pufferfish |
| Mangrove swamp and lush caves | Tropical fish |

The ordinary band spans sea level down through 13 blocks below it. The generator determines sea level. A flat world uses its minimum Y plus one. Lush caves allow tropical fish outside this band. Habitat uses the biome at the candidate position, including local biome edits.

The four species share a limit of 20 per player. The global count scales with the combined area of overlapping 17 by 17 chunk squares. A group admitted while space remains may exceed the limit. Persistent fish and fish released from buckets occupy space without consuming this allowance. Fish cannot be bred by feeding them. Species weights and group placement approximate the observed cohorts. Circuit records the random draws for replay.

### Natural monster spawning

For a new v15 world or a v15 Anvil import, add `spawn-monsters=true` to the Circuit configuration. The default is false. On restart, omit the key to use the saved choice. An explicit conflict stops startup before command replay. The same decision applies on both Java releases.

In the Overworld, non-spectator players can trigger attempts to spawn zombies, husks, drowned, [endermen](#summoning-endermen), skeletons, strays, bogged, [creepers](#summoning-and-lighting-creepers), [spiders](#summoning-spiders), [slimes](#slimes-and-magma-cubes) and [witches](#witches-and-cats) each tick. Only nearby, active chunks that simulate entities are eligible. Peaceful difficulty and `doMobSpawning=false` suppress these attempts. Those checks leave the saved setting intact. The setting governs natural attempts independently of command summons and [plains animals](#experimental-plains-animals).

The [population limits](https://minecraft.wiki/w/Mob_cap) count these eleven types, wither skeletons, magma cubes, cave spiders, silverfish, zombified piglins, endermites, blazes and ghasts. A persistent creature occupies space without counting toward the limit. The world limit uses 70 monsters per player, scaled by the combined area of their overlapping 17 by 17 chunk squares. Circuit checks it at the start of a spawning pass. Several packs can bring the total above the limit in one tick. Local counts still update after each pack. A monster counts toward a player's local limit when its chunk center is less than 128 blocks from the player horizontally.

A village with a player in it can be besieged at midnight, with a chance of one in ten and at most once a night. Up to twenty zombies then appear one after the other around a spot 32 blocks from the player. A siege that has begun survives a restart.

Candidates must be outside the player and world spawn exclusion areas, within 128 blocks of a player, clear of other bodies and within any light limits for their species. [Zombies](https://minecraft.wiki/w/Zombies), skeletons, creepers and spiders need a suitable surface. Any block light at the feet prevents these attempts. [Drowned](https://minecraft.wiki/w/Drowned) need water at their feet and immediately below. In oceans and dripstone caves the feet must also be at least six blocks below the generator's sea level. Rivers have no such height limit.

In deserts the fallback table gives [husks](https://minecraft.wiki/w/Husk) 80 of its 515 slots. A husk needs full skylight before nighttime darkening and the same low light and clearance as a zombie.

Overworld [skeletons](https://minecraft.wiki/w/Skeleton) and their variants can spawn in groups of up to four. In snowy plains and ice spikes, [strays](https://minecraft.wiki/w/Stray) take 80 of the 100 skeleton choices and require full skylight before the nighttime adjustment. In swamps and mangrove swamps, [bogged](https://minecraft.wiki/w/Bogged) take 30 of the 100 choices. These Overworld archers start with bows.

A [wither skeleton](https://minecraft.wiki/w/Wither_Skeleton) can spawn naturally only when the active Nether population table explicitly lists it. It needs block light at or below seven and space for a 2.4-block body. Circuit does not yet select packs from Nether fortress boundaries.

Below Y 40, [slimes](https://minecraft.wiki/w/Slime) need a slime chunk and a one-in-ten draw. The [chunk test](https://kakao.mobile/tools/minecraft-slime-chunk-calculator/) uses the world seed separately from the level random stream. In swamps and mangrove swamps, slimes can also appear from Y 51 through Y 69 depending on moon phase and light. A new moon prevents these surface attempts. In the Nether, magma cubes need a dimension with a population table containing them, suitable footing and dry space. There is no fallback Nether table.

A newly loaded chunk waits for the previous tick's lighting. If a neighboring column just arrived or left, spawning waits for the light calculation to catch up. Clearance uses the centered adult body. A vertical trapdoor can leave enough space above the floor. A closed trapdoor at the top of the second block leaves room for a creeper but clips a standing zombie or skeleton. The 1.4-block width of an ordinary spider also requires clearance in the eight neighboring cells. An unloaded neighbor can prevent the spawn.

[Distance despawning](https://minecraft.wiki/w/Mob_spawning#Despawning) applies to these monsters regardless of how they entered the world. The nearest non-spectator player in the same dimension sets the distance. An ordinary monster disappears beyond 128 blocks. At more than 32 and up to 128 blocks it has a 1 in 800 chance to disappear on each turn after the idle counter exceeds 600. At exactly 32 blocks or without any non-spectator players, the counter advances but distance causes no removal. Both distances include height.

Coming closer than 32 blocks or taking an accepted hit restarts the interval. The counter normally advances by one per turn. Internal light above 12 adds two. Bats, squid, glow squid, dolphins, axolotls, ghasts, slimes, magma cubes and hoglins ignore the light. Witches, raiders, vexes and blazes always add the two, and light adds nothing more to them. Bats, squid, glow squid, dolphins and axolotls disappear by the same rules. Cats without an owner and ocelots without trust do so too, but not in their first 2400 turns. Chunks outside entity simulation pause the counter. `NoAI` suppresses the ordinary increment while leaving the light contribution and the 128-block limit in effect. Persistence prevents distance despawning. Peaceful difficulty still removes these monsters.

Other monster choices leave a gap in the spawn table. Circuit uses its saved random stream for candidate positions, lighting checks, age and equipment. Exact Java birth sequences, structure-specific overrides, riding groups and custom spawn tables are outside this scope. The setting is stored in the [native checkpoint](PERSISTENCE.md#checkpoint-format). When converting a world, apply the reported setting separately on the destination server.

### Experimental plains animals

For a new native world with `player-rules=v15`, set `experimental-passive-spawning=true`. Use fixed plains without custom packs or a spatial density preset with biome definitions. Groups need grass blocks and sky or block light of at least nine. The default stone floor does not grow grass. Omit the option on subsequent starts to keep the saved choice. A conflicting launch option is rejected. To pause new groups, set `doMobSpawning` to false in the running world.

Once per 400 game ticks the server samples the active overworld around non-spectator players. It can place groups of up to four adult cattle, white sheep, chickens or pigs. The last group can take the population beyond its nominal cap. Horse and donkey choices are skipped. Positions, species draws and headings use Circuit's saved level random stream and can differ from the official servers. Anvil conversion of this opt-in mode remains separate. New columns of a spatial source can start with a herd from the creature list of their biome, by its `creature_spawn_probability`. The seed and the column decide it, not the order of exploration.

A spatial v15 source reads the selected biome’s `spawners` and `spawn_costs`. A list entry has `type`, `weight`, `minCount` and `maxCount`. The creature, monster and water ambient passes consult their own lists and keep the weight of registry types without a supported actor. An empty table produces no groups. A nearby actor's density contribution uses its own biome, including across chunk boundaries. `spawn-monsters` and `spawn-water-ambient` remain independent switches. The biome tables alone do not activate a new species, category or dimension.

### Starting chest

For a new `player-rules=v15` world, set `bonus-chest=true` or add `--bonus-chest` to `--serve`. The spelling `--bonusChest` also works. A command-line request overrides the property for that invocation. Leave the option out when opening an existing world to follow its saved choice. An explicit conflicting setting stops startup or import. Removing the chest or emptying it never schedules a replacement.

Supply the matching official jar with `--vanilla-jar`. The selected data must provide `minecraft:chests/spawn_bonus_chest`. The reader accepts weighted item pools with positive integral rolls and fixed or uniform item counts. The total roll count cannot exceed 27. Unsupported conditions or functions make the table unavailable. A world with a sealed spawn bonus chest needs this table before play can resume.

The chest occupies a free cell in the spawn chunk. Torches stand on neighboring blocks that can support them, including across a chunk edge. The layout and signed loot seed are saved before play. Worlds created separately with the same terrain seed may differ. Opening the inventory, transferring items with a hopper or reading the fullness with a comparator resolves the contents once. A locked hopper leaves the chest sealed.

Use `/data get block` to inspect `LootTable` and `LootTableSeed` without opening the chest. An inventory check such as `/execute if items block ~ ~ ~ container.* apple` rolls the contents even when it finds no matching item. Reading a slot with `/item replace ... from block` also reveals the items. A command rejected before admission leaves the seal intact.

### Layered flat overworld

The login and respawn packets carry the hash derived from the saved seed. Changing the configured seed affects only new worlds.

Choose one of `seed` and `level-seed`. The former accepts signed decimal integers in the 64-bit range. The latter reads a single UTF-8 line, decodes Java property escapes such as `\u4e16` and strips leading and trailing characters through U+0020. A signed 64-bit decimal value supplies the seed directly. All other nonempty text, including an overflowing decimal value, uses the signed 32-bit [Java string hash](https://docs.oracle.com/en/java/javase/21/docs/api/java.base/java/lang/String.html#hashCode()). An explicitly blank `level-seed` selects a random value. Omitting both properties retains the default of `1`. Circuit does not read multiline property continuations.

Use `seed` in the console to check the saved value. With player rules and local commands enabled, `/seed` sends the value to the requesting player. A saved world keeps its original seed even when the configured value changes.

For either supported version, add these lines to a new world's Circuit configuration. Keep the JSON on one line. This example places bedrock at Y −64, dirt at −63 and −62, and a grass block at −61.

```properties
level-type=minecraft:flat
generator-settings={"biome":"minecraft:plains","lakes":false,"features":false,"structure_overrides":[],"layers":[{"block":"minecraft:bedrock","height":1},{"block":"minecraft:dirt","height":2},{"block":"minecraft:grass_block","height":1}]}
```

Provide each setting once and omit `floor-y`. A nonempty stack requires the five fields shown, with one fully qualified biome name from the selected version, disabled features and lakes, and an empty structure list unless you supply [structure sets](#structures-on-flat-layers). JSON object fields can appear in any order. The value is limited to 128 KiB. For noise terrain use a [custom terrain profile](#custom-terrain-profiles).

For example, use `"biome":"minecraft:desert"` for a desert in every overworld section, including the air above the surface. This setting controls the biome stored in Anvil and advertised to clients. It does not enable biome-specific features or mob spawning. Other dimensions keep their existing selection. Non-plains worlds require a client with the standard registry layout. Supply the matching unmodified `--vanilla-jar` to serve clients that do not share core. A connection using the minimal layout is refused before creating a player or issuing tickets.

List layers from bottom to top. Each layer needs a positive integer `height` written in decimal digits and a `block` with the `minecraft:` prefix. Blocks use their default states. An `air` layer can create a gap. The top layer must be solid, with at least two blocks of space above it. On both versions the total height limit is 382 blocks.

Both releases accept `stone`, `glass`, `obsidian`, five default soil states and 206 ordinary solid blocks, including `bedrock`, `dirt`, `sandstone`, `cobblestone`, planks, wool, concrete and many ores. Grass blocks, mycelium and podzol start with `snowy=false`. Mud retains its lower collision surface and muddy mangrove roots use their default vertical axis. Ordinary layers use single-state opaque cubes with full collision, no block entity, no light emission, no gravity or random ticks, and no special block encoding. Only dead coral blocks qualify in the coral family. For example, `minecraft:waxed_cut_copper` is accepted and `minecraft:cut_copper` is rejected. This covers initial terrain. Later block interactions and drops have their own support limits.

### Empty overworld

To start at (8.5, −64, 8.5) with no generated blocks, use the following settings.

```properties
level-type=minecraft:flat
generator-settings={"biome":"minecraft:the_void","lakes":false,"features":false,"layers":[]}
```

The example has no platform under the spawn position. Set `"features":true` in that same zero-layer preset to start on a 33 × 33 stone platform with a cobblestone center at (8, −61, 8). The spawn position is (0, −60, 0). Each new column generates only its own portion. Removing part of the platform and revisiting the column preserves the edit. The platform uses server metadata version 9 and requires a reader supporting that version. A completely empty preset keeps version 8. Switching features on an existing world is rejected.

The [Anvil conversion API](VOID_PRESET.md) preserves this generator. The optional `"structure_overrides":[]` is preserved when supplied. A positive layer list in the same biome continues to generate blocks. Leave out `floor-y` and use the standard client registry layout as for other non-plains worlds. Existing columns retain their edits. Reopening without generator settings restores the saved choice. Supplying a different layer list or changing the presence of the structure list conflicts with that choice.

### Structures on flat layers

Under v15 you can use a directory pack containing your own rigid jigsaw pieces. For a pack with the structure set at `data/lab/worldgen/structure_set/frame.json`, use the following settings.

```properties
level-type=minecraft:flat
generate-structures=true
data-pack=./frame
generator-settings={"biome":"minecraft:plains","lakes":false,"features":false,"structure_overrides":["lab:frame"],"layers":[{"block":"minecraft:stone","height":128}]}
```

Supply the referenced structure definitions, template pools and compressed templates in the same pack. The example's templates belong under `data/lab/structure/` with the `.nbt` suffix. Keep the pack in place when you reopen, import or export the world. A single set can also be written as a string. With generation disabled, Circuit retains the selection without starting new structures.

The flat jigsaw profile uses the `surface_structures` step, rigid single elements, empty processors, horizontal aligned connections and an absolute starting height, optionally projected to `WORLD_SURFACE_WG`. Depth is limited to seven. Leave terrain adaptation, expansion, spawn overrides and bonus chests off. Flat worlds also require decorations to be disabled. Templates must use supported blocks, with no entities or block entity data other than the sockets. Unsupported definitions stop generation. A saved start may belong to an earlier version of the pack. Circuit checks its pieces before continuing into a new column.

Use `/locate structure lab:frame` for a structure ID or `/locate structure #lab:landmarks` for a structure tag. The set name in the settings determines placement. It need not match the structure ID. A lookup can consult existing starts and eligible sites for a bound generator without loading the target column. A location condition uses the actual saved piece bounds, so a predicted site alone cannot satisfy it.

`/locate poi minecraft:armorer` finds the nearest point of interest of a type within 256 blocks, counted in three dimensions, and `/locate poi #minecraft:village` one of a tag. Saved columns count without being loaded. The search reads the blocks, so the save holds no index of them. A lightning rod that gives a signal is no such point.

### Structures on spatial terrain

A v15 custom noise preset can use the same rigid pieces. Give the server one external pack containing your terrain and structure resources. Choose an original namespace for your preset and register the sets in `worldgen/structure_set`. For example, a directory named `slab` with `data/lab/worldgen/world_preset/slab.json` can use these settings.

```properties
data-pack=./slab
level-type=lab:slab
generate-structures=true
omit-pristine-columns=true
```

Omit `generator-settings`. This mode considers all sets in the supplied pack. It does not add vanilla structures from a jar. Use a spatial profile with a supported biome source. Leave the bonus chest off. The profile can include supported fluids, local aquifers, carvers, ore veins and feature placements. A vertical profile that resolves to flat layers needs the explicit flat configuration instead. Each dimension uses its own terrain and biome field. A projected piece uses the first free height above the original solid or fluid surface, before painting and carving. The check for an eligible biome samples the rotated starting piece at its ground anchor before expanding the other pieces.

For a decorated profile, Circuit places surface jigsaw pieces after the first four feature steps and before the other entries in `surface_structures`. Later ores, plants and other features see the piece blocks. The generator preserves any later replacement when the column becomes active.

#### Structures and features that cannot finish

Most unsupported definitions are refused when the pack is loaded. Some limits depend on the site. Each structure start and each placed feature has a work limit of its own, and one that exceeds it is left out while the rest of the chunk is generated. The result depends only on the seed, the packs and the terrain, not on the order in which chunks are visited. The server prints a line for the first 16 parts it leaves out.

A saved world may also hold a structure that its pack no longer produces in the same form, or an unfinished chunk with data that Circuit does not know. The chunks around it then load without the parts that cannot be continued.

#### Underground structures

A spatial pack can register `minecraft:nether_fossil` at `underground_decoration`. Set `height` to one vertical anchor or a uniform distribution with inclusive anchors. Use `absolute`, `above_bottom` or `below_top` inside each anchor. Supply all fourteen numbered templates under `data/minecraft/structure/nether_fossils/`, from `fossil_1.nbt` to `fossil_14.nbt`. Each must use supported blocks and contain no entities, block entity data or jigsaw sockets. A missing template stops setup. A successful scan finds a dry floor strictly above sea level. The selected piece rotates about its origin and leaves air cells unchanged.

Choose `none` for no terrain adjustment or `beard_thin` for a local density adjustment around the selected floor. The scan always uses the original density and fluids. Thin adjustment extends the reference bounds by twelve blocks on each horizontal side. Its strength is fitted to observed density thresholds. An input very close to a threshold can still produce a different block.

For `minecraft:buried_treasure`, use `underground_structures` with no terrain adjustment. Both underground structure types require empty `spawn_overrides`. A treasure location samples the biome at the original ocean floor. After the first three feature steps the placement pass searches down at local coordinates (9, 9) for stone, granite, andesite, diorite or sandstone. The chest takes the cell above this support. Exposed faces use the displaced material or sand, with backing at unsupported sides. Without a suitable floor the start remains searchable and produces no chest.

The chest keeps `minecraft:chests/buried_treasure` and its signed seed until a supported inventory access. Keep the complete structure registry with the world. An inactive entry in the same decoration step can change the loot seed. Overlapping treasure starts share the first box.

#### Shipwrecks

A v15 spatial pack can use `minecraft:shipwreck` in `surface_structures` with `is_beached` set to `true` or `false`, empty `spawn_overrides` and no terrain adjustment. The shipwreck and shore pools select from twenty and eleven template names respectively. Supply the required files under `data/minecraft/structure/shipwreck/` or use your matching local server archive. A malformed override stops generation. Circuit never copies templates from the server archive into the world pack.

Ship templates may have one palette or up to sixteen aligned palettes. The reader accepts a limited set of building blocks, single empty chests and data markers. Each chest needs a marker directly above it named `map_chest`, `supply_chest` or `treasure_chest`. The marker leaves the underlying terrain alone. The chest receives the matching `minecraft:chests/shipwreck_*` table and its signed seed. Template entities, populated chests and unrelated block entities are unsupported.

The seafloor variant uses the mean floor height over the unrotated footprint. The shore variant uses the lowest surface and sinks by half the template height plus zero to two blocks. Each intersecting column makes its own draw, so two slices of a shore ship can sit at different heights. Rotation, waterlogging, fence connections and stair shapes use the clipped blocks. The layer follows rigid pieces in the same step. Packs that interleave overlapping rigid and ship pieces can therefore differ at the overlap.

#### Igloo and swamp hut templates

A v15 spatial pack can use `minecraft:igloo` at the surface stage. It needs three single-palette templates under `data/minecraft/structure/igloo/`. Supply `top.nbt` (7 × 5 × 8), `middle.nbt` (3 × 3 × 3) and `bottom.nbt` (7 × 6 × 9), in X, Y, Z order. The generator chooses an orientation, then gives each start a one-in-two chance of a basement. A basement sits 15 to 36 blocks below the top, in steps of three. A ladder or air directly beneath the entrance keeps it clear.

The reader accepts a limited set of building states and interiors including beds, signs, empty furnaces and supported brewing inventories. The `chest` marker above a cellar chest assigns the `minecraft:chests/igloo_chest` loot table. The standard cellar from the matching jar loads with its sign, villager and zombie villager. Sign lines in a template must be plain text.

Swamp hut generation requires both witches and cats to be enabled for the selected rules. The default cabin is an independent design. Its appearance has not been calibrated against the standard hut. To supply a custom building for `lab:marsh`, use `data/lab/structure/marsh.nbt` alongside `data/lab/worldgen/structure/marsh.json`. The single-palette template must measure 7 × 7 × 9. Include a solid floor at local (2, 1, 3) and explicit air at (2, 2, 3) and (2, 3, 3). Both residents use that space. A malformed template prevents generation.

Each hut occupies one column. The mean surface height over the rotated footprint determines its base. The `minecraft:cats_spawn_as_black` structure tag selects the all-black coat. Within the saved piece, `spawn_overrides` may supply one witch in the monster pool and one cat in the creature pool, each with weight and group size one and `bounding_box` set to `piece`. Each omitted category keeps its biome pool. Natural spawning still needs the corresponding actor and habitat rules.

#### Ocean ruins

A v15 spatial overworld pack can select `minecraft:ocean_ruin` at `surface_structures` with `biome_temp` set to `warm` or `cold`. Supply both `large_probability` and `cluster_probability` in the range 0 to 1. This profile uses no terrain adaptation and an empty spawn override map. Its templates come from the selected pack or its matching local template source. The reader requires one complete palette per template, supported materials and the expected extents of 6 × 7 × 7 or 16 × 16 × 16. A warm site chooses one template. A cold site combines matching brick, cracked and mossy layers. A large site can add up to eight small buildings.

The two supported DATA markers place a sealed chest or a persistent drowned. Drowned equipment uses a Circuit stream derived from the site and marker. The surface pass also selects up to five archaeology cells per layer and retains their loot data. Subsequent layers can replace those cells. Brushing is outside this generation profile. The surface survey uses the original density field and the complete preceding layers at that site, so loading another column first cannot relocate a building. On slopes in the two reference releases, a previous slice sometimes raised the floor by one or two blocks. Circuit can place the site lower in those cases.

#### Ruined portals

A v15 spatial pack can use `minecraft:ruined_portal` at `surface_structures` with no terrain adaptation and an empty spawn override map. Give `setups` one to 64 entries. Each entry needs a positive finite `weight`, a `placement`, the two probabilities `air_pocket_probability` and `mossiness` in the range 0 to 1, and four booleans named `can_be_cold`, `overgrown`, `replace_with_blackstone` and `vines`. The placement can be `on_land_surface`, `on_ocean_floor`, `partly_buried`, `underground`, `in_mountain` or `in_nether`.

The generator selects one of the ten ordinary or three giant templates in `minecraft:ruined_portal/`. Supply all thirteen in the operator pack or the matching local template source. Each template can be up to 16 by 48 by 16 blocks with a single complete palette and no residents. Supported objects are single chests sealed with `minecraft:chests/ruined_portal` and jigsaw markers resolving to air or netherrack. Other inventories, unsupported materials and extra object data prevent generation.

A rotated or reflected template can cross column boundaries. Its centre determines the decoration stream, including the seed of each chest. The ground pass adds mineral cover and drips, with separate handling for cold sites and submerged lava. The pass samples the terrain entering the decoration step so an already loaded neighbour cannot change a landing. Surface irregularities, overlapping structures, vegetation and later fluid or neighbour updates can differ from the reference releases.

#### Pillager outposts

A surface jigsaw can override the monster pool with pillager entries across its full envelope. The placement set may exclude nearby village sites. The tower and its overgrown layer retain separate processor lists and saved wall banners. Cage residents are placed when their columns are decorated. The outpost spawn check accepts block light through eight and ignores sky light. A naturally spawned pillager has a six percent chance of becoming a captain when its equipment is available.

The server resolves the captain's equipment from the selected local tower template and the banner pattern registry. If that template is absent or unusable, the server cannot supply the captain banner. A pillager outside a raid that wears the complete emblem and has the leader flag drops an ominous bottle. The named loot sequence chooses an amplifier from zero through four. A plain white banner does not qualify. On 1.21.8 a tower banner and a captain's banner can look alike and still have different tooltip settings.

#### Nether fortresses

A spatial profile can place a fortress in the underground decoration step. A set shared with bastion remnants selects a single start before either type draws its rooms. Outdoor bridges and indoor galleries have separate weights and limits. Each arm can end at a collision, a depth limit or the edge of the layout. Each column draws only its own part of the resulting assembly. The masonry is independently designed. Do not assume agreement with a reference world at every block.

A fortress can provide a monster pool for its rooms. Inside the envelope of the whole structure, a nether brick floor can also make that pool available between rooms. The extra floor check reads the current world, including player builds. Room chests use the nether bridge loot table. Throne rooms install a blaze spawner.

#### Bastion pools

A v15 spatial profile can use rigid surface jigsaws with an absolute starting height and no terrain adaptation. A named processor list selects the spatial renderer even for an unprojected start. The first placement can create persistent piglins, piglin brutes and hoglins. The selected template supplies a piglin's weapon. A brute acquires its axe and a home in the generating dimension. In a 1.21.8 template with both equipment layouts, matching legacy arrays are accepted as redundant data.

A template can include a single-target mob spawner. Its one weight-one potential must agree with the spawn data. The delay, intervals, count and three population and distance limits are retained. Malformed or conflicting records prevent the pack from loading.

#### Underground jigsaw rooms

Under v15 a spatial overworld pack can use the trial room profile. Set `type` to `minecraft:jigsaw`, `step` to `underground_structures`, `terrain_adaptation` to `encapsulate` and `liquid_settings` to `ignore_waterlogging`. Set `use_expansion_hack` to `false`. Use an absolute start height or a uniform range of absolute heights. Set `size` from 1 to 20 and `max_distance_from_center` from 1 to 116. The optional `dimension_padding` is one nonnegative integer for both ends of the dimension.

Use rigid single elements, empty choices and named fallback pools. Horizontal and vertical sockets can use aligned or rollable joints. A connector pointing into its parent reserves space inside that piece. The generator selects direct, random and grouped random aliases once per start. A grouped choice must bind the same names in every alternative. Leave the starting pool and fallbacks unaliased. An empty `spawns` list with `bounding_box` set to `piece` suppresses that category within the saved pieces.

Templates can include supported containers, beds, trial spawners and vaults. Use one palette and no template entities. A named processor list can apply ordered random block matches with an unconditional location predicate and then protect a block tag. An inline list must be empty. Place the tag definitions, processors and templates in the same operator directory. The template reader accepts a limited set of block states and inventory fields. Unsupported states, missing alternatives and layouts beyond the eight-column reference range stop generation. The profile does not establish full parity for built-in structures, neighbour updates or combat encounters.

#### Buried trail ruins

In a spatial overworld, a rigid underground jigsaw may use `bury`, `project_start_to_heightmap` set to `WORLD_SURFACE_WG` and the default waterlogging policy. Its height is an offset from the original surface. Furnaces, blast furnaces and campfires in the template use the same empty equipment records as village interiors.

A named processor list can finish with capped rules. Use a constant limit, one tag match, an unconditional location, an undisturbed suspicious block and an `append_loot` modifier. For example, a common pass with limit six followed by a rare pass with limit three selects at most nine distinct eligible blocks across the whole piece. Roads and rooftops can set separate limits. Supply the corresponding archaeology tables for brushing.

#### Deep jigsaw structures

Use `underground_decoration` and an absolute starting height for a deep room in the v15 spatial overworld. An optional `start_jigsaw_name` selects a connector in the rotated first piece. Without a matching connector that attempt produces no structure. The generator places rigid lists in order, uses the first part for sockets and can run a placed sculk patch from a feature element. The `beard_box` adaptation blends the terrain against the occupied volume.

Named processors can restrict block decay to a tag and preserve tagged terrain. Empty spawn lists with `bounding_box` set to `full` suppress selected categories across the whole adapted structure. A template may include inactive sculk sensors, comparator outputs, plain skulls and inactive furnaces with items and positive recipe counts.

#### Structure recovery

Circuit retains starts across column boundaries. Loading a piece across the border does not force the starting column to load. On a later visit, Circuit checks the saved start against its source before filling the missing terrain. A change to the pack or unsupported work in an unfinished column prevents that step. See [structure records and conversion](PERSISTENCE.md) before switching servers.

### Trees on a flat surface

A layered preset with `"features":true` requires an explicit data pack, an empty structure list and a top layer of dirt. The selected biome must have exactly one vegetation feature and no other decorations. Use a single `minecraft:heightmap` placement with `WORLD_SURFACE_WG` to root each tree at its column origin. To scatter the roots, put `{"type":"minecraft:in_square"}` immediately before the heightmap. The seed and the coordinates of the root column determine the offset, even when a neighboring column loads first. Circuit accepts straight trunks of fixed or seed-dependent height, fancy or blob foliage, simple providers for upright logs and unmodified leaves, including azalea and flowering azalea leaves, and no decorators. For `minecraft:blob_foliage_placer` set `radius` to 2, `height` to 3 and `offset` to 0. Corner placement uses the tree's seed, including for fixed-height trunks. Logs and leaves can be selected independently from oak, birch, spruce, jungle, acacia, dark oak, cherry, pale oak and mangrove. Material selection does not add a species-specific trunk shape or root system. Other placement or feature combinations fail at startup.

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

With v15, Circuit also recognizes the built-in preset IDs `minecraft:normal`, `minecraft:large_biomes` and `minecraft:amplified`. Use the matching `vanilla-server-jar` and `biome-reports`, and leave `generator-settings` unset. The unmodified data packs of 1.21.4 and 1.21.8 load with all their carvers, features and structures, so `generate-structures=true` works. External packs can lie above the built-in one. They replace its files, and a part of the resulting generator that Circuit does not support stops creation. Conversion from Anvil accepts only the original archive.

The generated world is close to the official one and not yet equal to it. Biomes agree. On the recorded areas, noise, caves and surface agree, and most remaining differences lie where the decorations of neighbouring columns overlap: dense Nether features and foliage. Circuit decorates each column against undecorated neighbours, so its result does not depend on the order in which columns load. The rooms of Nether fortresses follow recorded ones. The interiors of strongholds, monuments, mansions and temples follow Circuit's own layouts. `tools/worldgen` holds the tools for this comparison. Two official runs of one seed also disagree where the decorations of neighbouring columns overlap.

A data pack can define a vertical or seeded spatial profile for the overworld. Set `data-pack` to the directory or ZIP and use its world preset ID as `level-type`. For example, a pack defining `data/lab/worldgen/world_preset/hollow.json` can use

```properties
data-pack=packs/shelves
level-type=lab:hollow
generate-structures=false
omit-pristine-columns=true
```

To add other dimensions when creating a world, set `player-rules=v15` and choose a unique `entity-namespace` UUID. For example, generate a new UUID for each world and replace the sample value below before first launch.

```properties
player-rules=v15
entity-namespace=47f9084c-5311-43f7-9ad4-ee1a8d99f040
```

Under `player-rules=v15`, a custom noise preset can also define `minecraft:the_nether` and `minecraft:the_end` alongside the required `minecraft:overworld`. Use the matching built-in dimension type, a `minecraft:noise` generator, named settings and a supported biome source for each entry. Each dimension uses the world seed, its own material and biome palettes, and its own terrain cache. Generating a column in one dimension cannot fill a column at the same coordinates in another. A missing secondary profile keeps the existing empty terrain fallback.

The Nether and End have 256 build layers starting at Y=0. The noise height may be a multiple of 16 from 16 to 256. A 128-layer profile leaves space above the noise field while biome sampling still covers the entire build height. Short profiles require local aquifers and ore veins to be disabled. A v15 preset can also reference the matching jar’s original `minecraft:nether` settings with a Nether multi-noise source, or `minecraft:end` settings with the End source. Provide a supported biome definition for each selected key. Selecting the dimension type alone does not supply terrain or structures.

For a custom Overworld with fixed plains or the named Overworld multi-noise source, v15 also accepts the matching server's original `minecraft:overworld`, `minecraft:amplified` or `minecraft:large_biomes` noise settings. Set `vanilla-server-jar` to the matching jar and keep the external preset, biome file and `generate-structures=false`. To use the normal terrain shape, put this generator in the preset's `minecraft:overworld` entry.

```json
{
  "type": "minecraft:noise",
  "settings": "minecraft:overworld",
  "biome_source": {"type": "minecraft:fixed", "biome": "minecraft:plains"}
}
```

Supply a dry `data/minecraft/worldgen/biome/plains.json` with empty carvers, spawners, spawn costs and eleven empty feature lists. Leave the selected noise settings intact. This generates the density field, aquifers, surface and ore veins for the chosen settings. This bare profile has no carvers or structures.

For climate-driven terrain, replace the fixed source with `{"type":"minecraft:multi_noise","preset":"minecraft:overworld"}` and supply the matching biome reports described below. Define all 54 Overworld biomes in the pack. The named settings use those profiles for ground materials, including layered terracotta, eroded badlands pillars, frozen ocean ice and snow. Exposed pillars rise before surface painting. Ice and snow use the local preliminary height and water level. The generator samples each stack from the seed and coordinates.

The preset must use a named noise settings file. A fixed plains biome works with both kinds of profile. The density expression may use height gradients, arithmetic and references to other supported functions. Surface rules can change the original solid layers above and below cavities. The [test pack](../tests/support/density_pack.hpp) shows the supported fields. A vertical profile repeats at every X and Z.

For these new worlds, `minecraft:blend_density` passes its `argument` through unchanged, `minecraft:blend_alpha` is one and `minecraft:blend_offset` and `minecraft:beardifier` are zero. Conversion with a custom generator refuses saved legacy blending and below-zero retrogen. Under v15 a saved structure can survive conversion even when its placement rules are unavailable for new columns.

A spatial profile uses named noise resources under `worldgen/noise`. The seed and absolute coordinates determine the density, including across chunk borders. The `minecraft:flat_cache` function evaluates its argument at Y=0, once at the minimum X and Z of each 4 × 4 area aligned to the global grid. This also applies below Y=0 and across negative chunk boundaries. The `minecraft:cache_once` and `minecraft:cache_all_in_cell` wrappers preserve the input value. Use `minecraft:cache_2d` only for a height-independent field.

Use `minecraft:above_preliminary_surface` to restrict a material to the upper part of a spatial profile. Supply the initial density in `noise_router.initial_density_without_jaggedness` and a `minecraft:surface` noise. At each shared corner, the sampler descends in vertical cell steps to the first density above 0.390625. A missing crossing makes the condition fail wherever the corner contributes to the interpolated height. The local threshold is that height rounded down, plus the signed surface thickness minus eight.

Use `minecraft:hole` with a pack-defined `minecraft:surface` noise to target columns with zero or negative surface thickness. This condition selects a column independently of solid runs, water and the current Y coordinate.

Use `minecraft:steep` to test a north- or east-facing drop of at least four blocks between opposite neighbours. The test uses the surface heights before material replacement. At a chunk edge the missing side uses the edge height, even if an adjacent chunk is already loaded.

The `minecraft:bandlands` surface rule takes no arguments. It selects a terracotta layer from a world-wide sequence using the elevation and the local `minecraft:clay_bands_offset` noise. Either provide the noise definitions in the pack or use the matching server jar.

To vary surface thickness, supply explicit `minecraft:surface` and `minecraft:surface_secondary` noise definitions in the pack. The first is required for `add_surface_depth` or a nonzero `surface_depth_multiplier` in height and water tests. The second is needed only when `secondary_depth_range` is nonzero. Samples use absolute X and Z and are shared by all solid runs in that vertical stack.

A spatial surface can use `minecraft:vertical_gradient` between two increasing anchors. At or below the lower anchor the condition succeeds. At or above the upper anchor it fails. Between them, the world seed, random name and absolute block coordinates determine the transition. The same name and coordinates reuse the same draw across rules, chunk visits and restarts.

Use `{"type":"minecraft:end_islands"}` in a spatial density expression to sample the seed's height-independent island field. It takes no arguments. Distant ring gaps and the central island repeat at the same coordinates on reload. This node supplies density only. A pack still provides the terrain profile, surface, biome source and decoration.

Use `minecraft:old_blended_noise` for terrain that blends two relief fields with a third, lower-frequency selector. Set `xz_scale`, `y_scale`, `xz_factor` and `y_factor` between 0.001 and 1000, and `smear_scale_multiplier` between 1 and 8. The bounds are inclusive. This field uses the saved seed and needs no named noise resource. Place it inside `minecraft:interpolated` to sample the configured cell grid.

A v15 spatial biome can list named placed features at any of the eleven decoration steps. Each step has its own ordered list. A placed feature can reference a configured feature by ID or inline it. Nested selectors and vegetation patches can also refer to other placements. Keep the entire graph in the same pack when moving a world. Unknown feature types, missing resources and cycles stop the generator at startup.

When using a verified local vanilla pack under v15, the feature reader can open an individual built-in fossil template from that exact release. It honors higher pack filters and replacements. A broken replacement fails validation. Built-in templates stay in the operator's archive and do not enter a saved external pack. Access to these entries does not enable generation of all built-in structure families.

A `minecraft:fossil` feature places two templates with the same rotation. Pair each entry in `fossil_structures` with an equally sized entry in `overlay_structures`. The lists take one to 64 pairs. Each template can span up to 32 blocks in X and Z. The combined limit is 65,536 cells, counting repeated choices. Set `max_empty_corners_allowed` from zero to seven. An air or fluid corner counts as empty. Both processor lists can be inline objects or names. Supported stages, in order, are `minecraft:block_rot`, block-match substitution rules and `minecraft:protected_blocks`.

For conversion, put your own templates and named processors in the same directory pack as the custom preset. For example, `lab:rib` resolves to `data/lab/structure/rib.nbt` and a processor list named `lab:weathered` resolves to `data/lab/worldgen/processor_list/weathered.json`. Use a custom namespace for both. Keep the templates compressed and remove unused entries. No built-in template is copied from the game.

General placement supports repeated attempts, vertical layers, fixed positions, horizontal and vertical offsets, height ranges and heightmaps, biome and water-depth filters, surface-relative thresholds, rarity, noise counts, predicate checks and vertical scans. Block states can be fixed, weighted, rotated, drawn from an integer property or selected from noise fields. Supported actions include single blocks, patch and flower attempts, layered columns, selectors, deposits, disks, forest rocks, springs, surface freezing, ice spikes, blue ice, small End islands and the End and void platforms. These operations alone do not supply a full built-in world preset.

A mixed vegetation step can place trees with branching trunks, conical or spreading crowns, mangrove roots, vines, cocoa, hanging plants, bee nests and creaking hearts. Moss and clay patches can carry another placed feature. The newer release also accepts fallen logs with independently decorated stumps. Keep block tags and referenced vegetation definitions with the pack. A tree can extend across a chunk boundary. The generator computes leaf distance over a six-block border using the same source order on both sides. Loading a neighbouring column or editing its blocks does not supply an input to this calculation.

Generated bee nests retain their occupants and hive timers in the block entity. The two releases use different state properties for a natural creaking heart. These records support generation and storage. They do not establish bee behaviour, creaking encounters or a complete match for every tree shape and decoration order in a stock world.

Explorer maps, `locate structure`, eyes of ender and dolphins predict structures without generating columns. A map looks at up to 65,536 sites without a saved column and finds nothing beyond them. The 40,401 regions that a cartographer's map may search for one structure set fit into that; a data pack whose map leads to structures of several sets can reach the limit before the hundredth region.

A placement reads the original terrain and changes already proposed by the same source column. Each destination gathers the portions of its neighbours' proposals that fall inside it in ascending source Z and X order. Generating a neighbouring column later cannot import edits made by a player. Initial spring updates are retained across terrain cache hits and scheduled only for new columns where the fluid survives. With v15, lava in the Nether advances after ten ticks and loses one level per horizontal cell. Other dimensions keep the thirty-tick delay and two-level drop.

A v15 spatial biome can specify `carvers` as an ordered list of resource names or a single name. Define each resource under `data/<namespace>/worldgen/configured_carver/`. The experimental reader accepts `minecraft:cave`, `minecraft:nether_cave` and `minecraft:canyon` with constant, uniform or trapezoid providers, a block, list or tag for `replaceable`, and debug mode off. Use `[]` for bare terrain. Layered profiles require an empty list.

Carvers run on the painted surface and large ore veins before placed ores. The column reconstructs paths from surrounding source seeds, without consulting resident chunks. The Nether carver preserves cave air separately from ordinary air. Matching every path, aquifer boundary and surface repair against the two releases remains under verification.

Set `legacy_random_source` separately in each noise settings file. Use `false` for the modern stream or `true` for the 48-bit legacy stream. This selects how Circuit seeds pack-defined noise, terrain blends, surface sampling, local aquifer sites and ore veins. The option does not select an older world format. The test pack's `legacy_dimensions()` uses three distinct profiles at seed `411309`.

When both local aquifers and ore veins are enabled, pressure walls can contain vein materials. Open pools and air remain free of vein blocks.

With `weird_scaled_sampler`, the density at `input` selects a scale in `type_1` or `type_2`. The sampler divides all three block coordinates by this scale, takes the absolute value of the named noise there, and multiplies the result by the same scale. A constant input still produces a three-dimensional field.

A spatial graph can use `minecraft:spline` with a constant or a coordinate and ordered points. Each point specifies a location, a derivative and a number or another curve. Locations must increase after rounding to single precision. The first and last slopes also determine the values outside the control points. See `terrace()` in the test pack for nested curves of a height gradient and two named noises. Positive samples become the specified solid block, and other samples become air. Select a modern random source and a sea level at the bottom of the world. For dry terrain the surface sequence can use stone depth on either side of a cavity, vertical anchors, the current biome, inversion and inclusive noise thresholds. Both threshold bounds must be present, and the pack must supply the named noise. Each branch sees the original stone depths. If a branch selects no material, processing continues at the next rule. The origin must have a surface with two free blocks above it. The `spatial()` example in the test pack creates ridges with `level-seed=835017`. The `strata()` example uses `level-seed=-1840961412` for arches with different ceiling and surface materials. A spatial surface also works with a uniform vertical shape. These profiles exclude structures. The built-in overworld preset is not supported.

A spatial profile can place several tree features on suitable ground. See `forest()` in the test pack. Choose `WORLD_SURFACE_WG` for the top of the original surface, including water, or `OCEAN_FLOOR_WG` for the ground beneath it. A submerged trunk replaces source water. Leaves keep the water they occupy. An optional `minecraft:surface_water_depth_filter` immediately before the heightmap accepts depths up to and including `max_water_depth`.

Circuit evaluates attempts in seed order within each source chunk. An earlier crown can satisfy the depth filter for a later tree without changing its rooting height. Every destination chunk receives the part of each nearby tree that falls inside it. The result is independent of which neighbour loaded first, including after eviction. On a Java server a crown from another chunk can affect a later depth check, so approaches from opposite directions can produce different trees. Circuit makes one repeatable choice and keeps differing imported trunks on disk. The generated leaf distances use the settled canopy. Imported distances and pending updates can differ.

Set `ore_veins_enabled` to `true` in a spatial profile to generate iron and copper veins. Supply the three density expressions `vein_toggle`, `vein_ridged` and `vein_gap` in the noise router. Positive toggle values select copper between Y 0 and 50, negative values select iron between Y −60 and −8. A vein may contain granite or tuff, ore, and raw metal blocks. Veins preserve holes and fluids. The material at each position depends on the seed, including when the column is regenerated after unloading. This setting controls large veins separately from placed ore features.

For smaller deposits, put an ordered list of named placed features at index 6 of each biome's `features` array. Biomes may share some or all entries. The combined order must be acyclic, with no duplicate in one biome and at most 64 distinct placements. A biome filter checks the proposed origin, so a cluster can extend across a biome boundary. Without that filter a placement can start in any source column whose three-by-three neighbourhood includes a biome listing it.

Each feature refers to a named `minecraft:ore` or `minecraft:scattered_ore` configuration. Use a `block_match` target or a resolved `tag_match` target and an opaque single-state result. Placement supports a fixed count, rarity filter, horizontal `in_square` spread, a required height range, and a biome filter in that order. Heights can be fixed, uniform or trapezoidal within the dimension. The reader checks size, placement cost, target conflicts and resource references before opening the world.

A partially exposed deposit can consume different random draws when another source has already replaced some of its host rock. Circuit uses a fixed neighbourhood of earlier placements relative to each source. Reversing exploration order therefore leaves the generated layout unchanged. Imported Java worlds can have a different layout. With `omit-pristine-columns=true`, Circuit stores columns whose block contents differ from its reconstruction. The same setting applies to deposits under tree cover.

Set `aquifers_enabled` to `true` in a spatial preset for local pools, dry caverns and pressure barriers. The noise router supplies `initial_density_without_jaggedness`, `fluid_level_floodedness`, `fluid_level_spread`, `barrier`, `lava`, `erosion` and `depth`. Sites use the world seed. First generation resolves water and lava contact against the unedited neighbouring terrain, including cross-column cooling and falling water. A pressure boundary can also release water through an open side. Circuit orders these updates by position and searches for downhill paths using the original neighbourhood. Pending fluid updates survive a save. Reloading an existing column does not trigger a second initial update.

The supported custom profiles include low global sea levels and fixed, graded or noise-based inputs. A deterministic contact order can differ from the result of visiting a vanilla world in a particular direction. Imported differences retain their own column data. This option does not enable cave carvers or the complete built-in world generator.

With `aquifers_enabled` set to `false`, a spatial preset can fill empty cells below `sea_level` with source water or lava. The default fluid must have level 0. The first dry Y may range from −64 to 320. Below the lower of −54 and sea level, empty cells contain lava even in a water preset. A `minecraft:water` surface condition can test the original fluid line with an offset and optional stone depth. Use a surface depth multiplier of zero. Water and lava remain unavailable as flat layers. Changes and scheduled fluid ticks are saved even with `omit-pristine-columns=true`.

For a spatial world, `biome_source` can instead select a different fixed biome, `minecraft:checkerboard`, `minecraft:the_end` or an explicit `minecraft:multi_noise` list. Supply each selected biome under `data/minecraft/worldgen/biome` using a registered name, spawn tables, a carver list and up to eleven ordered feature lists. A missing trailing step is empty. Leave all lists empty for bare terrain. Use the standard client registry. For example, this source alternates one-chunk squares across the origin.

```json
{"type":"minecraft:checkerboard","scale":0,"biomes":["minecraft:plains","minecraft:desert"]}
```

With v15, `has_precipitation` may be true or false. Supply the biome temperature, downfall and four colour fields. An optional `temperature_modifier` may be `none` or `frozen`. The latter applies the patchy ocean temperature pattern. The server uses the profile for surface rules, rain, snow, ice, lightning and Riptide. Profiles without a weather table retain the release defaults. Older custom generator rules require dry biomes.

For a custom spatial profile, you can also select a named climate table with `{"type":"minecraft:multi_noise","preset":"minecraft:overworld"}` or use `minecraft:nether` as the preset. Supply the six climate channels in the profile and a supported biome file for **every** biome in that table. The named table selects biomes only. It does not install their carvers, spawn lists, structures or features.

Use the matching official jar to [generate reports](https://minecraft.wiki/w/Tutorial%3ARunning_the_data_generator) in an empty working directory.

```bash
java -DbundlerMainClass=net.minecraft.data.Main -jar /path/to/server.jar --reports
```

Set `vanilla-server-jar` to that jar and `biome-reports` to the absolute path of `generated/reports`. The command-line equivalents are `--vanilla-jar` and `--biome-reports`. Both `overworld.json` and `nether.json` under `biome_parameters/minecraft/` must match the release. Keep these files unchanged and use the same inputs on restart and conversion. The [custom world generation guide](https://minecraft.wiki/w/Tutorial%3ACustom_world_generation) describes the data pack layout.

To use the End biome selector in a custom Overworld profile, set `biome_source` to `{"type":"minecraft:the_end"}`. Supply the five biome definitions `the_end`, `end_highlands`, `end_midlands`, `end_barrens` and `small_end_islands` under `data/minecraft/worldgen/biome`. Set the router's `erosion` to a supported density expression and the five other climate channels to zero. For example, `{"type":"minecraft:end_islands"}` selects the seeded island field.

The central biome includes chunks exactly 64 chunks from the origin. In each chunk outside this radius, horizontal samples share one erosion value at the chunk centre for every four-block height interval. The separate `final_density` still controls the shape of the ground. This option only selects biomes for the custom profile.

On v15, the default block and the surface rules of a spatial preset may also use `sand`, `red_sand` and `gravel`. They stay where the generator puts them until a neighboring block changes.

The surface rule condition `{"type":"minecraft:temperature"}` selects blocks with a local temperature below 0.15. Dry biome definitions accept base temperatures from −0.5 through 2. Above sea level plus 17 blocks, altitude and the horizontal position both affect the result. The biome is sampled at each block, including underground. This rule changes the material selected during generation. Weather, freezing water and the frozen-ocean temperature modifier have separate rules.

For a forest boundary, add named tree placements to each wooded biome's vegetation list (index 9). To keep a tree's roots in the biomes that list it, end its placement sequence with a biome check after the heightmap. You can also use ore placements at index 6. Leave the other lists empty.

The lists may share placements and have different lengths. Circuit combines their ordering constraints and gives each distinct name one position in the vegetation sequence. For example, lists `[oak, birch]` and `[birch, spruce]` give the sequence oak, birch, spruce. A placement keeps its position even in chunks where it does not run. A repeated name within one list or conflicting orders across lists invalidate the profile. The combined limits are 64 placements, 256 attempts per source chunk and 256 tree choices, subject to the terrain palette limit.

```json
[
  {"type":"minecraft:count","count":5},
  {"type":"minecraft:in_square"},
  {"type":"minecraft:heightmap","heightmap":"WORLD_SURFACE_WG"},
  {"type":"minecraft:biome"}
]
```

The biome check samples the first free position on the chosen heightmap. A crown can extend into a neighbouring biome that has no trees of its own. Without the final check, a feature present in a nearby biome can also plant outside it. Keep the original pack when using `omit-pristine-columns`. Recovery checks both the regenerated canopy and the biome cells before applying saved edits.

A spatial vegetation placement can choose between straight trees. Use `minecraft:simple_random_selector` for an equally likely list of placed features, `minecraft:random_boolean_selector` for two branches, or `minecraft:random_selector` to try chances in order and then use a default. The limit is 64 trees including the default. A uniform list must contain either references throughout or inline definitions throughout. An individual child may check whether its sapling can survive. A failed check skips that attempt. It does not select another tree.

Here is a configured feature for two named placed features. Give each child an empty placement list or a single supported sapling survival predicate. Put the count, offset, heightmap and biome filter on the placement that references this selector.

```json
{
  "type": "minecraft:random_selector",
  "config": {
    "features": [{"chance": 0.25, "feature": "example:birch"}],
    "default": "example:oak"
  }
}
```

Each placement draws from a stream tied to the source chunk and its position in the combined sequence. All placements use the same original ground. Circuit visits overlapping roots in a fixed order and computes the shortest distance to a trunk through face-adjacent leaves, including leaves of other species. This makes reconstruction independent of which side loads first. On an imported world, a different leaf species or distance can survive at an overlap even when its trees and biome agree with a fresh world.

For a multi-noise list, define temperature, humidity, continentalness, erosion, depth and weirdness as points or closed intervals. The corresponding router channels are `temperature`, `vegetation`, `continents`, `erosion`, `depth` and `ridges`. Matching compares squared distances to the intervals plus the squared offset. New worlds retain the previous winner on a tie within a chunk. The first choice in each chunk uses declaration order, as do all ties in older version 16 worlds. Raw biome cells cover 4 × 4 × 4 blocks. Built-in parameter presets remain unsupported.

A `minecraft:biome` surface condition can choose a different material on each side of a boundary. To resolve an individual block, Circuit uses the world seed and the eight neighbouring cell centres. It samples a one-cell margin directly from the preset, so a boundary can cross a chunk edge even when the adjacent chunk has never loaded. The stored and transmitted biome cells retain their original four-block resolution.

Leave out `floor-y`, `generator-settings` and built-in experiments. On restart, keep the same pack contents and order. You can omit the preset ID once the world is saved. Circuit checks the pack fingerprint, the generator type and the spawn height before replaying any edits. Native saves can omit matching untouched columns for both profiles. For Anvil interchange see [custom generator packs](#custom-generator-packs).

### Choosing the initial spawn

New spatial worlds under `player-rules=v15` use the Overworld noise setting `spawn_target`. Its array can contain up to 512 climate regions. Each region uses the same six intervals and offset as a multi-noise biome entry. The search samples the climate at Y=0 with zero depth, including when the visible biome is fixed. An empty array starts the ground search in the origin chunk.

Circuit checks the selected chunk first, then up to five surrounding rings for a dry surface with a full top face. The highest build layer can support a player. If the search finds no surface, the default feet position is at Y=64, eight blocks from the north and west edges of the starting chunk. This fallback also applies when that point is underwater. The search adds no tickets or saved columns. Once a world has been created or imported, its saved spawn takes precedence. The separate `spawnRadius` rule applies when players join or respawn.

## Saves and entity IDs

Set `omit-pristine-columns=true` to skip individual terrain files when the server can reconstruct the terrain and preserve any other state in the generation index. The server keeps the information needed to reconstruct each column, including its position and load state, and stores one copy of any shared flat rows. For spatial terrain, it keeps a SHA-256 digest for each omitted column and checks it against the regenerated blocks at startup. Reopening requires the same data pack even if you turn this option off. A changed column normally retains its own file. For supported tree presets with pending species-specific leaf updates, the server can instead save the exact queue, changed distances and positions of missing leaves in the index. Under v15, leaf distances and explicit removals can stay in this index after the final scheduled update. For a mixed forest, a natural leaf from another tree in the preset can also be recorded at a canopy overlap. A change to persistent or waterlogged status keeps a full column file. A leaf removed near a border stays absent even if its tree's trunk loads later. The server keeps the observed differences regardless of whether they came from a player or from generation order. Cutting a log or changing the ground still requires a full column. If a column later matches the generator again and has no other state, it can share the terrain again. This works with the stone floor, layered and empty presets, and supported custom density profiles. A size limit bounds the work during recovery. Extra columns use regular files. It does not change Anvil export.

A flat structure column also qualifies for omission when the bound program reproduces the saved index, the confirmed neighbouring starts and every block. Circuit keeps unrelated residents and can retain pending starts without generating their terrain. A changed piece, a missing origin or any edited cell keeps the column file. If the generator or pack changes after omission, recovery stops.

Under v15, an item or mob on otherwise unchanged overworld terrain can stay in the generation header with its full identity, position and state. The terrain needs no separate column file just because that entity is present. Block entities, unsupported pending work and edits outside the supported leaf changes still require column files. Restoring all changed blocks lets the next save share the terrain again.

For a spatial preset with this option enabled, the running server can reuse the original generated cells for later save comparisons. Each world keeps at most 4,096 recent columns with a 16 MiB budget for cached entries, including their packed cells and initial fluid updates. Eviction or restart regenerates them from the same preset. Each save still compares the current world against the original terrain and preserves player edits and the current update queues.

For a v15 spatial world, pending updates to generated water or lava sources can share the index with leaf updates. A waterlogged leaf can carry both updates. When a tree displaces a water source, the server checks the original water and the generated log or soil before saving the pending water update in the index. Both queues keep their timing and order. A flowing block, an unexplained target or an altered surface keeps its column file. Recovery needs the original data pack.

Trees in supported spatial presets use the seed and the original ground on both sides of a boundary. Loading a neighbour later cannot replace an existing tree. Circuit preserves observed differences in imported worlds, including missing leaves. An imported trunk that differs from the generator keeps its full column.

With `player-rules=v15`, an empty Nether or End column can stay in the index as a literal empty snapshot. Clearing a generated column therefore keeps it empty on restart. An unchanged column from an explicit secondary profile can also omit its terrain file. A different block, a biome override, a local entity or a pending update keeps a separate file in that dimension. The server checks the original dimension, block and biome data when regenerating omitted terrain.

**Back up your stopped world before enabling this option.** A compact generation uses a [new index version](PERSISTENCE.md#column-generations) that older servers cannot read. You can reopen it with the current server regardless of the setting. Turning the option off writes full columns at the next checkpoint. The server retains the previous generation for recovery, so a change in disk use can take more than one save to appear.

When columns change, the server can write immutable files before an automatic save. It starts up to 400 ticks early, or halfway through a shorter interval. The simulation stays on one thread. A preparation warning leaves the scheduled save in place. That save checks the current contents and can still fail if the directory cannot be written. The manifest and input log determine the recovery point. An individual column file outside the manifest does not establish a save.

The server takes exclusive ownership of the world directory. Start with an empty or missing directory. A nonempty directory must contain a Circuit manifest. Keep unrelated files, links, subdirectories and Java world data elsewhere. It writes inputs before advancing each tick. A [column generation](PERSISTENCE.md#column-generations) reuses unchanged columns and records a consistent index of all saved columns. Opening a first-generation world for play upgrades the directory layout in place. Back up the entire directory before the first open. After an interruption it restores the latest usable checkpoint and replays the durable log. A process crash preserves completed writes. A power loss can cost up to 19 completed ticks by default. Set `log-sync-ticks=1` for zero. [Log syncs](PERSISTENCE.md#durability-protocol) can delay ticks even while a checkpoint runs in the background. Reopening a world with pending log entries requires the data packs used to record them.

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

Java 1.21.8 with v15 stores body and saddle gear separately from the inventory and the open crafting window. For example, use `/item replace entity Bob armor.body with stone[equippable={slot:body}]` or `/item replace entity Bob saddle with paper[equippable={slot:saddle}]`. Use `/data get entity Bob equipment` to inspect the slots. Right-clicking compatible gear swaps the piece. Other players see the equipment change.

With v15, aim a dispenser at a standing player with a free slot to equip one item. Spectators, players holding sneak and occupants outside the outlet block are skipped. A zombie, drowned, zombified piglin, skeleton, stray or bogged that can pick up loot can also receive gear in either hand or one of its four armor slots. This makes the mob persistent and sets the drop chance of that piece to 2. Both versions apply the component's `dispensable` and `allowed_entities` filters. A tag such as `"#minecraft:undead"` needs the server data packs.

The dispenser checks overlapping sections in coordinate order and uses the order in which eligible players and mobs entered each section. Moving inside a section preserves that order. Leaving and returning puts the wearer behind the remaining occupants. If no eligible wearer has space the dispenser ejects the item. Java 1.21.4 also ejects body gear. In Java 1.21.8 a body or saddle item selected for a mob without a supported storage slot remains in the dispenser.

With v15, a player can draw a bow in either hand and release it at a player or a supported farm animal. The bow uses arrows in the other hand first, then the hotbar and inventory. The server checks the active hand, game mode and arrows again when you release. A raised shield can deflect an incoming shot from the front. A missed arrow can stick in a block. Walk up to it after it stops shaking to pick it up if there is room.

Load the matching server data pack for spectral arrows, tipped arrows, marked stacks or bow enchantments. Infinity still requires an arrow outside creative mode. It preserves ordinary arrows but consumes spectral and tipped arrows. A creative shot or an arrow with the intangible projectile marker cannot supply a free item to a survival player. An unsupported component on the preferred stack prevents a shot even if another slot contains ordinary arrows.

An ordinary `arrow` can carry supported `potion_contents`. In Java 1.21.4 both ordinary and tipped arrows give one eighth of the preset duration and the full duration of custom effects. In Java 1.21.8 ordinary arrows give the full duration of both sources and tipped arrows give one eighth. For example, a custom 600-tick slowness effect on an ordinary arrow lasts 600 ticks on both releases. On a tipped arrow it lasts 600 ticks in Java 1.21.4 and 75 in Java 1.21.8.

A colored ordinary or tipped arrow loses its potion and other components after 600 consecutive ticks embedded in a loaded block. A restart resets that timer while the arrow still expires after a total of 1,200 embedded ticks. A spectral arrow keeps its identity. The bow trial does not cover crossbows, dispenser shots, every enchantment combination, all status effects or all entity types.

To try a trident under v15, use `/give Bob trident`, hold use for at least ten player ticks and release. A survival throw carries the worn weapon. For a custom stack of several tridents, Java 1.21.4 throws the entire stack and Java 1.21.8 throws one. Riptide requires water or rain and produces a spin. A Circuit checkpoint retains the remaining spin time and the trident used for the spin. Converting through Anvil clears that temporary state.

Anvil conversion also supports ownerless snowballs, eggs, experience bottles and ender pearls with a complete launch record. Their item stack and command tags survive a restart. An ownerless pearl cannot teleport a player or keep a chunk active. Use a Circuit checkpoint to preserve player throws and the previous tick's water drag.

When converting worlds to or from Anvil, use the same game release, the v15 rules and an entity namespace. Supported fireworks keep their remaining flight time and full stack. A player arrow can keep its original bow or crossbow, ammunition and last impact, including after a block releases it. Let arrows that have pierced targets and tridents already returning to their owner finish before exporting. Older arrows without a complete launch record cannot be converted. An arrow without an owner can omit the weapon. Spectral arrows retain their individual effect duration. An unowned arrow or trident keeps its pickup mode. Mode zero disables pickup. In mode 1 a player can recover the stack. In mode 2 only a creative player can collect it, and the player receives no item. Conversion keeps command tags in their original order on arrows, tridents and rockets. See [Saved projectiles](PERSISTENCE.md#saved-projectiles) for the exact limits.

Under v15, dropped items can cross ordinary End portals in either direction. An item moves on its next eligible turn. A crash and log replay preserve a pending transfer. A normal stop cancels a pending transfer and keeps an active cooldown. Returning items use the saved world spawn. Players can also traverse ordinary Nether and End portals under v15. The first return from the End waits for the credits response. Mobs, boats, minecarts and projectiles travel through all three kinds of portal, and riders, seated players among them, and leads go along. See [Simulation](SIMULATION.md) for the exact rules and what stays behind. Natural End terrain remains unsupported.

Under v15 a player can bind a bed in the overworld during the day or at night. Both halves select the pillow. A daytime interaction also gives the sleep warning. A rider who lies down leaves the vehicle or mount. On 1.21.8 they sleep where they got off, on 1.21.4 in the bed. At night a sleeper occupies both halves of the bed until leaving, losing the bed, dying or disconnecting. The sleep count excludes spectators. Once enough players have completed 100 ticks of sleep, they wake together. The `playersSleepingPercentage` rule sets the threshold. A frozen daylight cycle preserves the current time. Weather clearing follows `doWeatherCycle`.

In the Nether, use glowstone to add up to four charges to a respawn anchor. Use the charged anchor without adding fuel to bind it. A successful death respawn consumes one charge. Returning from the End can use the point without spending a charge. If the point is missing, empty or blocked, the player loses the binding and falls back to the world spawn. Forced points may be in midair. Circuit requires the destination and its loading margin to fit the world border and the player's height to fit the movement limits.

Using a bed outside the Overworld or triggering a charged anchor outside the Nether causes an explosion. It injures players and creatures and starts fires. A wall can stop the push while leaving some damage. Water directly above the anchor or a neighboring water source can protect the surrounding blocks. Side flows also protect them when they contain at least two units of water and the block below that flow contains no water. Players in range can still take damage.

Exact ignition patterns, flying-player impulses and the full range of possible stand-up collisions still need verification. Keep a backup before trying v15 in an existing world.

For a new v14 world, pass **both** `--player-rules` and `--entity-namespace` to select v14 and checkpoint format 55. Generate a namespace once for each world. In this example, replace the sample UUID with your own. Keep both options unchanged on every restart. The three rule sets use distinct save histories, so changing these flags cannot upgrade a save.

```bash
"$server" --serve --offline --game-version java-1.21.8 --world "$PWD/worlds/player-trial" \
  --player-rules --entity-namespace 63f9ab5a-38ea-4024-b27d-e4754881f540
```

The server restores a living overworld player's position, rotation, selected hotbar slot, game mode, inventory, health and hunger. The configured game mode applies to new players. A saved creative player keeps creative mode even if you later change the configuration to survival. Offline identities can be impersonated, so use only trusted connections.

Movement goes through the simulation's distance, loaded-column and collision checks. A rejected position sends the player back to the last accepted location. A block action submitted together with a position change may need a retry after the move resolves. If a player reconnects before the last movement has been checked, the new session waits for confirmation of the final position before accepting movement or block interactions. The chosen hotbar slot survives disconnects even when a move is rejected.

The death screen persists across disconnects. New players and respawns use the world's `spawnRadius` rule, initially 10. The server tries every loaded column within the radius, at most 256 blocks, and falls back to the world spawn, raised out of any block there. Set `game-rule.spawnRadius=0` in a new world's configuration to use the center. Inventory and experience follow the world's death rules. The server supports spectator sessions in the overworld and refuses players saved in another dimension. Keep a backup of your trial world.

### Workstation feedback

With v15 and the current chunk projection, taking a result at a stonecutter, loom or cartography table plays a block sound. A shift-click can make several items with one sound. Further takes in that window during the same game tick stay quiet. A second player at the same block or a player reopening the window can trigger another sound in that tick.

A successful purchase at an enchanting table plays a sound for each offer paid for. These sounds and the three result sounds above reach players less than 16 blocks from the center of the table in that dimension. Repeated tests on both Java releases with the same world seed and inputs produced different enchanting pitches. Circuit uses a separate deterministic draw after payment to approximate this variation. The trace retains the exact pitch used by Circuit. The draw leaves the next offers and world randomness unchanged.

Smithing tables, grindstones and anvils send a local world event on every successful take. The event reaches players less than 64 blocks from the integer coordinates of the station. The final use of a damaged anvil sends only its break event. Viewing a result, trying to pay without sufficient levels or shifting into a full inventory gives no success cue.

### Cake and candles

With v15, place a cake on a solid block. Use your main hand to take a slice. Each slice restores two food points and 0.4 saturation, up to the usual limits. Survival and Adventure players must be hungry. Creative players can take a slice even at full hunger. The cake disappears after seven slices. A comparator starts at strength 14 and loses two points per slice.

Use either hand to add a candle to an untouched cake. Light it with flint and steel or a fire charge. With an empty hand, aim above the cake's top surface to put out the flame. Click the cake itself to eat the first slice and release the candle. Turning off `doTileDrops` suppresses that drop.

Candles placed directly on a block can form a group of up to four of the same color. Adding a candle keeps a lit group burning. Adventure players can put out a candle on a cake, but cannot put out a freestanding candle with an empty hand.

### Eating and drinking custom items

In v15, load the matching server data and enable local commands to try this example.

```text
/give @s stone[food={nutrition:3,saturation:1.5f,can_always_eat:true},consumable={consume_seconds:0.5f},use_remainder={id:bowl}] 2
```

Hold use for ten player ticks to eat one item. The first use puts a bowl in your inventory. The last bowl replaces the item in your hand. Releasing early cancels the use. Creative players keep their stack.

The `consumable` component lets you use the item. The `food` component controls nutrition and whether you can eat at full hunger. For example, `apple[!food]` can still be eaten and gives no food points. Removing `consumable` prevents eating the apple. A duration shorter than one tick finishes immediately.

A consumable can apply, remove or clear effects and play sounds in order. A single random teleport can move the player to an open, dry position in loaded terrain. Sounds before and after a successful teleport come from the corresponding locations.

You can add potion effects to another consumable item. Try `/give @s stone[consumable={consume_seconds:0.1f},potion_contents=swiftness]`. The preset applies before any custom potion effects. Effects from the item run before the consumable's actions, so `milk_bucket[potion_contents=swiftness]` grants speed and then clears it. In 1.21.8 a drink's `potion_duration_scale` truncates each scaled positive duration to whole ticks, with a minimum of one tick. Stew and explicit actions keep their own durations.

Circuit cannot recover the input order of two added components that both grant effects. For example, an item with both active `potion_contents` and nonempty `suspicious_stew_effects` stays in your hand unused. Empty components do not cause this restriction. A default ominous bottle can still apply one added source before its own bad omen. Setting `ominous_bottle_amplifier` to 1 through 4 overrides that default, and `!ominous_bottle_amplifier` removes it. Multiple random teleports in one use are also unsupported. The server rejects these uses before consuming an item.

### Totems and death protection

With v15 on either release, hold a totem of undying in either hand. When a supported hit would kill you, Circuit checks the main hand first. It spends one item from the first qualifying hand and sets your health to one point. The ordinary totem clears existing effects, then grants Regeneration II for 45 seconds, Absorption II for 5 seconds and Fire Resistance for 40 seconds. Void damage and the kill command bypass this protection.

With the matching server data and local commands enabled, try these items.

```text
/give @s stone[death_protection={}] 2
/give @s stick[death_protection={death_effects:[{type:clear_all_effects},{type:apply_effects,effects:[{id:regeneration,duration:100,amplifier:1}]}]}]
/give @s totem_of_undying[!death_protection]
```

The stone protects you twice if you keep holding it. Its empty action list leaves existing effects in place. The stick clears them and gives five seconds of Regeneration II. The last command removes the totem's protection.

The `death_effects` list runs in order. It accepts `apply_effects`, `remove_effects`, `clear_all_effects`, `play_sound` and `teleport_randomly`. For example, `{type:teleport_randomly,diameter:5f}` searches nearby loaded terrain for an open, dry landing. If no landing is found, you stay where you are and the remaining actions still run. A later lethal hit can spend another held item.

### Bundles

With v15 and the matching server data, left-click an item stack with a bundle on your cursor to pack as many items as fit. You can also carry the stack and left-click the bundle. Right-click a bundle with an empty cursor to take out the selected stack, or the first stack if none is selected. If the bundle is on your cursor, right-click an empty slot to unpack into it.

A full stack of ordinary items takes up the entire bundle. For example, 32 stone blocks and eight eggs fill a bundle. A nested bundle takes up another sixteenth of the space in addition to its contents. A hive containing bees fills a whole bundle. Shulker boxes cannot go inside.

With local commands enabled, try `/give @s bundle[bundle_contents=[{id:stone,count:3},{id:egg,count:2}]]`. Hold use with the bundle in either hand to throw the selected stack first. The next stack comes out after 12 player ticks, then one every two ticks. Release to stop. One use lasts up to 200 player ticks. You keep the bundle even after the last stack comes out.

While the world is frozen, the player clock still runs. In the Overworld the server can show each drop immediately if no earlier action is waiting for a world tick. In other dimensions the drops wait for world time to advance.

### Bottles, buckets and cauldrons

With v15 on either release, use a glass bottle on a water source to fill it without removing the source. A full hive or bee nest gives a honey bottle and resets its honey level. Collecting honey costs one glass bottle even in creative mode. Shears collect three honeycombs instead when block drops are enabled. This trial covers harvesting a full block. It does not simulate the bees inside it.

Use a bucket to collect or place water, lava or powder snow. Water poured in the Nether evaporates. To use a cauldron, release the sneak key first.

- A filled bucket replaces the contents of a cauldron. An empty bucket can take lava or a full measure of water or powder snow. Water directly above the rim prevents pouring lava or powder snow into the cauldron.
- An ordinary water bottle adds one level to an empty or partly filled water cauldron. A glass bottle takes one level. Load the matching server data to use bottled water.
- One level of water washes dye from a supported item, removes the last pattern from a banner or clears the color of a shulker box. The box keeps its contents.
- Use a water bottle on the top or side of dirt, coarse dirt or rooted dirt to make mud. In adventure mode the bottle needs placement permission for the dirt. Filling or emptying a cauldron does not need that permission.

A burning player, dropped item, supported farm animal or endermite can use up a level of water or powder snow by touching it. Any remaining powder snow turns to water. In Java 1.21.4 the body must reach the liquid. In Java 1.21.8 touching the wall can count, and players nearby can hear the fire go out. A lava cauldron can burn a player or destroy a dropped item without lifting it like flowing lava.

### Spawn eggs and name tags

With v15 and the current chunk projection, you can use these spawn eggs in either hand in all three dimensions.

- Farm animals include cows, pigs, sheep and chickens.
- Monsters include endermites, zombies, husks, drowned, zombified piglins, skeletons, wither skeletons, strays, bogged, creepers, spiders, cave spiders, silverfish, endermen, slimes and magma cubes.
- Iron golems also have a spawn egg.
- Fish include cod, salmon, tropical fish and pufferfish.

Click a block face or use an egg directly on a water or lava source. A direct use leaves the source in place. A powered dispenser spends one supported egg to place the creature in front of it. Unsupported profiles stay in the dispenser. A dropper ejects the item. Peaceful difficulty removes monsters when they take their turn.

Use the matching egg on an adult or young farm animal to create a baby at its feet. A lamb inherits the parent's wool color. In Java 1.21.8 a calf, piglet or chick inherits its parent's variant. Adults placed with an egg use the local climate on this version. For example, a cow placed in the Nether is warm and one placed in the End is cold. Sheep colors are sampled from an estimate based on observations in plains, desert and snowy plains.

Clicking a zombie, husk, drowned or zombified piglin with the matching egg produces an unequipped infant at its feet. This also works on a baby. A direct child takes the egg's item name and skips its embedded placement fields. Other monsters and fish have no direct offspring action.

Use any of the supported spawn eggs on a configured spawner to change its species. Both releases keep its current delay and other settings. Java 1.21.4 still requires a block change when replacing the configuration by command. On a plain empty spawner the first egg sets `SpawnData` and leaves `SpawnPotentials` empty. A list of several candidates or extra data on the creature still prevents a change.

Survival players spend one egg per successful use. Creative players keep the stack. Adventure players can still use matching eggs on farm animals. Eggs can carry inert custom data and a custom cooldown. The cooldown starts on direct liquid use.

Use a name tag with a custom name on any of the creatures listed above to make it persistent. Survival and Adventure spend one tag even when the name stays the same. Creative keeps the tag. A tagged endermite stays alive beyond its usual age and distance limits, although peaceful difficulty still removes it. A named egg gives the new animal its name without making it persistent.

An egg's `entity_data.id` can select any of the supported creatures listed here. The selected species determines which parent or spawner accepts the egg. A farm animal born by clicking a parent inherits the parent's appearance and takes the egg's own name. A spawner takes only the selected species.

When you place the animal on a block or in a liquid source, `entity_data.CustomName` takes precedence over the egg's name. The Overworld supports `CustomNameVisible`, `PersistenceRequired`, `NoAI` and `NoGravity` on the four farm animals. You can set their `Age`, a sheep's `Color` or a chicken's `EggLayTime`. Java 1.21.8 also accepts `variant` for cows, pigs and chickens. Endermites accept `CustomNameVisible`, `PersistenceRequired`, `NoAI`, `NoGravity` and a `Lifetime` from 0 through 2399. Unsupported profiles leave the egg in your hand.

Zombies, husks, drowned, zombified piglins, archers, creepers, both spiders, silverfish, endermen, slimes, magma cubes, iron golems and fish accept independent `CustomNameVisible`, `PersistenceRequired`, `NoAI`, `NoGravity`, `LeftHanded`, `Silent`, `Glowing` and `Invulnerable` byte flags. `Health` accepts a positive float up to 3 for fish, 8 for silverfish, 12 for cave spiders, 16 for ordinary spiders and bogged, 40 for endermen, 100 for iron golems and 20 for the others except [slimes and magma cubes](#slimes-and-magma-cubes). Only an iron golem can carry `PlayerCreated`. A named egg alone leaves persistence unchanged. For example, `/give Bob cow_spawn_egg[entity_data={id:creeper,NoAI:1b,powered:1b,Fuse:42s,ExplosionRadius:2b}]` selects a charged creeper.

- Zombies, husks, drowned and zombified piglins also accept `IsBaby` and `CanBreakDoors`. They and the four archers accept `CanPickUpLoot`. Bogged accept `sheared`.
- Creepers accept `powered`, `ignited`, a short `Fuse` and a byte `ExplosionRadius` from 0 through 8.
- Fish accept `FromBucket`. Salmon accept `type` as `small`, `medium` or `large`. Tropical fish accept an integer `Variant`. Pufferfish accept an integer `PuffState` from 0 through 2.

Preparation samples equipment and variants from the same local streams as ordinary summons. The server does not reproduce the original random sequence. Fields outside the supported profiles, including custom equipment, prevent use.

Adult farm animals placed with an egg count toward the Overworld's natural spawning limit, even if the egg has a name or disables AI. Use a name tag on the animal or set `PersistenceRequired:1b` in the egg's `entity_data` to exclude that animal from the count.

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

Splash water can put out nearby fires, candles and campfires. It also puts out burning players, farm animals and endermites whose feet are less than four blocks from the impact. Coverage is limited to supported effects and creatures.

To leave a cloud, try `/give @s lingering_potion[potion_contents=swiftness]` and throw it at the ground. The cloud starts at a radius of three blocks. After a ten-tick wait it tests nearby bodies every five ticks. It loses 0.005 blocks of radius each active tick and another half block for every accepted contact. A target must wait 20 ticks before receiving another dose. An ordinary swiftness cloud grants 900 ticks on either release. Instant Damage I deals three points before reductions.

Java 1.21.4 uses the `potion` projectile type for both bottles. The item decides which one breaks into a cloud. Preset durations are quartered in the cloud and custom durations keep their original value. In Java 1.21.8 the `lingering_potion` and `splash_potion` entity types select the impact behavior. The carried item supplies the duration multiplier. A lingering bottle defaults to 0.25 for both preset and custom effects. A positive duration rounds down to at least one tick. This path supports clouds made by thrown potions. Arbitrary custom area clouds, particles and timing parameters are outside its scope.

### Fishing

In the v15 player trial, equip a fishing rod and use it once to cast. Wait for the splash and the burst of bubbles and fishing particles at the bobber, then use the rod again during the bite to reel in a catch and one experience orb. Either hand can reel in the same line. A premature reel in open air or water costs no durability. Reeling a catch costs one point, a grounded bobber two, a hooked item three and a hooked creature, player, boat or minecart five. Creative mode skips wear. A line breaks if its owner dies, disconnects, stops holding a rod or moves more than 32 blocks from the bobber.

The loaded fishing loot tables determine the eligible items and their weights. Lure changes the wait. Luck of the Sea and the player's luck effects affect the roll. For open-water treasure, give the bobber two clear water layers and space above. The server checks a 5 by 5 area from one block below through two blocks above the bobber. Mixed layers, flowing water, collisions in the water or unavailable columns prevent an open-water catch. If the active pack cannot provide a supported fishing table, a bite cannot be redeemed. Custom loot functions outside the supported fishing tables are not evaluated.

Casting and reeling can finish while the world is frozen. Flight, bites and ground expiry wait for entity turns. A hooked player receives the pull through the bobber's status event. Other visible targets receive the resulting velocity separately. The trial does not reproduce the full approach trail or client-side line animation.

### Crossbows and rockets

Use v15, the current chunk projection and the matching item data. Charge a crossbow in either hand. Carry arrows in your inventory or hold a firework rocket in the other hand. A normal charge takes 25 player ticks. In Java 1.21.4 release the use button to finish loading. Java 1.21.8 finishes loading automatically. Use the loaded crossbow again to fire. Releasing too early or losing the weapon cancels the draw.

Quick Charge shortens the draw. Multishot loads extra projectiles from one piece of ammunition. Piercing arrows can hit several targets before stopping. A mixed load fires its projectiles in order. Each arrow costs one point of durability and each rocket costs three before enchantments.

Use a rocket directly on a block face to launch it upward. A dispenser fires along its facing. A rocket with a star can burst on a wall and damage nearby players and creatures within five blocks. Solid cover between the burst and the target can block the damage. A rocket without stars causes no blast damage.

While the Overworld is frozen, you can still charge and fire a crossbow. You can also launch rockets directly from stone, glass, obsidian and redstone blocks. Flight resumes when the world advances. Other block interactions can wait for a world tick.

### Gliding

With v15 and the current chunk projection, equip elytra in your chest slot, jump from a ledge and press jump again in the air. Try this with `/give Bob elytra` and `/give Bob firework_rocket 16`. Use a rocket in either hand while gliding for a boost in the direction you face. A rocket containing a firework star can hurt you when it bursts.

A glider needs at least two durability points left to open. Water and Levitation prevent takeoff. Landing or removing the last working glider closes the wings. In survival, every 20 gliding ticks one equipped glider is selected for wear. Custom gear such as `/give Bob iron_chestplate[glider={}]` also works. Removing the component with `elytra[!glider]` disables flight.

A teleport through the air, or into another dimension, does not end a glide. Positions that a client sends before it has heard of a command that moved its player are ignored.

Circuit uses the positions received from the client and predicts how much horizontal speed a collision will cost. A fast impact can hurt you through armor, even with `fallDamage` disabled. Resistance reduces the damage.

During a freeze, gliding and equipment wear use the player clock when the pending inputs can be committed. A boost rocket can attach immediately. Its motion and fuse wait for the next world tick. Circuit checkpoints retain the attachment. After an Anvil transfer the rocket flies independently.

### Trial spawners and vaults

In v15, use a supported spawn egg on a trial spawner to replace its normal and ominous choices and clear the current challenge. The spawner retains its detection radius and cooldown. With a configured spawner you can also specify `normal_config` and `ominous_config` by resource id or give inline weighted spawn and reward lists. An unconfigured cage waits for a species. For example, with a clear space and ordinary ground around it, try these commands with a survival player nearby.

```text
/setblock ~2 ~ ~ minecraft:trial_spawner
/give @s minecraft:zombie_spawn_egg
/setblock ~ ~ ~2 minecraft:vault
/give @s minecraft:trial_key
```

The cage scans for players every 20 ticks, staggered by location. It checks line of sight and works in whole blocks from the player's feet. It allows 40 ticks after registration before the next spawn. More participants can increase the total and the simultaneous limit. The cage tracks individual creatures by UUID. Once the quota is reached and those creatures are gone, the cage opens after 40 ticks and ejects rewards on a 30-tick schedule. Spawn profiles use the supported cage species and their placement constraints. The equipment table applies to supported undead. Extra entity fields, unsupported species and unsupported loot functions can prevent a spawn or payout. A cage can remain waiting for a suitable site.

Bad Omen converts to Trial Omen for 18,000 ticks per level at an eligible encounter. The ominous cage can suspend an item above a participant or one of its creatures. The model uses a weighted selection and fits the observed height, delay and launch ranges. It does not reproduce the exact regional item grouping, random draw order or every obstruction and collision case. A missing profile or reward table can leave the associated operation pending.

Use a matching key on an active vault to reserve the reward once per player. The default vault checks for eligible players within four blocks and stays active out to 4.5 blocks. The server keeps up to 128 rewarded identities. A wrong key or repeat user triggers a sound no more than once every 15 ticks. A successful unlock starts a 14-tick opening delay, followed by one ejection every 20 ticks. The last item in the pending list is shown and ejected first. A vault sends only its display item, connected players and particle range to the client. Key and egg actions can commit while frozen when the entire pending input permits it. Spawning, unlocking timers and ejection wait for world ticks.

The command `/summon minecraft:ominous_item_spawner ~ ~4 ~ {item:{id:"minecraft:egg",count:1},spawn_item_after_ticks:80L}` suspends an egg for 80 active entity ticks. The position stays fixed even with a saved velocity. An audible holder warns with 36 ticks remaining. At release a projectile uses one item and flies downwards, while a regular drop keeps its stack. An empty holder disappears. Anonymous arrows have pickup disabled. Supported launch types include arrows, eggs, snowballs, fire charges, splash and lingering potions, experience bottles, rockets and tridents. Wind charges require the corresponding entity support. A release with an unsupported potion payload stays queued to preserve the item.

### Conduits

In v15 a conduit checks its frame every 40 ticks. All 27 inner cells must contain water, including the core itself. The three intersecting square rings accept prismarine, prismarine bricks, dark prismarine and sea lanterns. Each position counts once. At 16 blocks a working frame grants wet players Conduit Power I for 13 seconds. The range starts at 32 blocks and rises by 16 at 21, 28, 35 and 42 frame blocks. The player’s foot cell must be strictly inside the radius. The effect supports underwater breathing and the mining speed bonus.

A complete frame can deal four points of magic damage per check to a nearby hostile creature. Acquisition checks water or exposed rain and the creature’s collision box in the surrounding 17-block cube. A lock survives drying, but it ends when the creature’s foot cell reaches eight blocks from the core. Candidate selection and short ambient sounds use the simulation random stream. Both releases use the same timing windows. Random choices can differ from an official server.

Placement in source or falling water, seagrass or a bubble column starts waterlogged. Shallow flows and lava leave the core dry. Mining a waterlogged core leaves water. With current chunk projection, a frozen server can place the core against the same surfaces as a copper bulb. It sends the placement sound to bystanders and preserves each target update when play resumes.

### Sculk sensors

In v15 ordinary sensors listen within eight blocks. Calibrated sensors reach sixteen blocks and read the redstone signal on the side opposite their facing. A rear input of zero accepts any frequency. Other values require a match. That side carries no output from the sensor. Both variants power their support below. Comparators read the detected frequency while the sensor is active.

A listener selects the closest offer from a tick and prefers the higher frequency at equal distance. The particle travels for the whole number of blocks between the source and listener. Wool blocks can occlude this path. Once activated, an ordinary sensor emits a 30-tick pulse and a calibrated sensor emits a 10-tick pulse. Both spend ten more ticks cooling down. Waterlogged sensors omit their clicks. Adjacent amethyst blocks relay the frequency to other listeners.

Sources include supported block placement, breaking, switches, doors, notes, containers, buckets, player steps and swimming, food, equipment, goat horns, player damage, projectile launches and impacts, explosions and lightning. Sneaking suppresses footsteps. Some mob movement and item interaction sources remain outside this set. Each audible click draws its pitch from the level's random sequence.

### Sculk catalysts

In v15 the closest loaded catalyst within eight blocks can absorb experience from a supported creature or player death. Its bloom lasts eight ticks. A death worth zero experience can still trigger a bloom. The first charge starts half a block above the victim’s feet, rounded down to a block position. A catalyst can track up to 32 moving charges. Active charges can merge, coat nearby faces with veins, replace suitable blocks with sculk and grow sensors or shriekers. Players can add faces to existing veins. Losing the last support restores water on a waterlogged vein.

The simulation saves each charge and its next update. Random draws during play use the simulation stream. Exact locations can vary from an official server, particularly where several patches compete for the same faces. The horizontal limit of fifteen blocks applies to world generation.

### Sculk shriekers

In v15, an active player can step directly onto a shrieker or cause a nearby sensor to send a second vibration. That vibration travels up to eight blocks, carries the player's identity and can be blocked by wool. A switch that supplies no player identity still triggers a sensor but cannot start this second vibration.

A shriek lasts 90 world ticks. Replacing a block at the same position can leave an earlier scheduled end in place. On 1.21.4, even a replacement without drops can end an active warning early. On 1.21.8, early warnings require destructive removal. Ordinary placed shriekers, Peaceful difficulty and worlds with `doWardenSpawning` disabled allow shrieks without warnings.

When `can_summon` is true, an eligible activation shares one warning among the triggering player and nearby players within 16 blocks, excluding spectators. Any member's 200-tick cooldown blocks a new warning. The group receives one level above its highest prior warning, capped at four. A warning level decays after the counter reaches 12,000 and the player takes another turn. Frozen player turns advance the counter and can start a shriek while world timers stay paused.

The end of a warning applies 260 ticks of Darkness to eligible players within 40 blocks. Creative and spectator players are exempt. The warning sound comes from a reproducible nearby position that can differ from the original recording. At level four the shrieker tries up to 20 positions within five blocks on each horizontal axis, searching for a supporting face and standing clearance up to six blocks above or below it. A successful arrival replaces the warning sound. Failure still applies Darkness. An existing live warden whose body overlaps the 48-block-wide box centered on the shrieker suppresses new warnings.

### Witches and cats

In a v15 world, use `/summon witch` or `/summon cat`, place a spawn egg, dispense one, or configure an ordinary spawner. Summoning without a compound rolls a profile. A literal `{}` creates a black cat or a witch with raid eligibility clear. With an explicit compound, a cat accepts `variant`, `Age`, `ForcedAge`, `InLove`, `CollarColor`, `Sitting`, `Owner` and `LoveCause`. Each UUID uses four integers. A witch with `CanJoinRaid:1b` can join a nearby raid in progress. Witches in a raid can throw potions of healing or regeneration at raiders they see.

Witches throw splash potions at a visible target. Range, health and existing effects influence the choice of slowness, poison, weakness or harming. A witch may instead pause to drink water breathing, fire resistance, healing or swiftness. The last holding frame occurs at zero remaining ticks. Magic and sonic attacks deal 15% of their normal damage. Potion trajectories, selection probabilities, movement and extra ingredient rolls are approximations. Loot includes four to eight redstone. Dropping a held potion remains unsupported.

Raw cod and salmon can tame a wild cat. The owner can feed an injured cat, dye its collar, or change its sitting order. A second player can feed a tame adult to start courtship. Eligible mates produce a kitten that inherits an owner, coat and collar. Active cats can flee, approach food or follow their owner. Creepers try to avoid them. Exact steering, hunting small animals, sleeping beside a player and morning gifts remain incomplete.

With the corresponding natural spawning settings enabled, a swamp hut can select witches and cats from separate monster and creature pools. The initial persistent occupants come from the structure itself. Cats count toward the passive limit when wild and nonpersistent. A cat spawner needs bright grass and works on Peaceful. A witch spawner needs darkness and a difficulty above Peaceful.

### Breezes and wind charges

Under v15, use `/summon breeze`, place a breeze spawn egg, or dispense the egg. Ordinary cages and trial spawners can also select this creature. A breeze has 30 health. It can slide, inhale before a long jump, charge a shot at a visible player or iron golem, and recover before firing again. It deflects many incoming projectiles, including arrows and tridents. A player kill can drop breeze rods.

Throw a wind charge from either hand or launch it from a dispenser. A direct hit can deal one point of damage. A burst pushes nearby entities without dealing additional radial damage or breaking supporting blocks. Wind can activate buttons and levers, ring bells, extinguish lit candles and toggle unpowered wooden or copper openings. Iron doors and iron trapdoors do not respond. With `mobGriefing` off, a breeze's burst leaves these blocks alone.

Use `/summon wind_charge` or `/summon breeze_wind_charge` to create the projectile directly. A player can bat back a breeze's shot immediately. An ordinary wind charge needs five turns before a swing can redirect it. Charges fly without the water drag of fireballs. A command-supplied acceleration that pushes a velocity beyond the simulation limit retires the charge.

The movement controller samples a bounded set of landing sites. It can choose a different route or shot time on crowded terrain. The client receives the breeze pose, attack sounds and the corresponding wind burst. Block sound pitch uses a local presentation seed.

### Blazes, ghasts and directional fireballs

In v15, summon a `blaze` or `ghast` by name, use the corresponding spawn egg, or configure a cage with that species. Blazes need block light 11 or below for a spawning attempt. Ghasts have a separate random check. Circuit uses one success in twenty attempts, an estimate from repeated cage observations. Natural spawning also needs a matching entry in the world's population table.

A blaze can strike nearby players. At range it charges for 60 ticks, fires three small fireballs at six-tick intervals, then recovers. A ghast chooses a course through open space and charges a large fireball when it has a clear shot. Its `ExplosionPower` defaults to one. Supported values range from zero through eight. Larger values are rejected.

The `dragon_fireball`, `small_fireball` and `fireball` summons accept directional projectile data. Initial motion determines the acceleration direction. A small fireball can ignite a target or a surface. A large fireball explodes on impact and can be redirected. A dragon fireball instead releases an expanding cloud. Its initial radius is three blocks. The dragon's perched attack produces a separate cloud with an initial radius of five blocks. A bottle can collect dragon breath.

### Wardens

In v15, use `/summon minecraft:warden`, a spawn egg or an eligible fourth shrieker warning. A shrieker arrival starts underground and emerges over 134 turns. Ordinary unconfigured summons start above ground with 1,200 turns on the dig timer. Supplying even an empty entity compound skips this initialization. An explicit compound can supply the timer through `Brain.memories."minecraft:dig_cooldown"` with an empty compound value and a positive TTL up to 1,200.

Wardens listen for supported vibrations, investigate disturbances and track anger separately for each source. Wool can obstruct a vibration. The displayed anger updates every 20 turns. A warden can also react to a nearby body or an attacker, roar, pursue, disable a shield for 100 ticks and fire a sonic boom through obstacles. The beam ignores armor and shields. Resistance still applies. A live warden periodically applies Darkness within 20 blocks. When its dig timer expires without a target it can burrow and leave. Emerging and digging wardens have a reduced collision height and resist ordinary attacks.

This implementation uses the available ground navigation and vibration sources. Further parity work includes exact paths, unsupported game events and importing the full Brain and anger data from a vanilla entity region.

### Minecarts, mobile inventories and spawners

In v15, use an ordinary, chest, hopper, furnace or TNT minecart item on a rail or dispense it toward a rail. Slopes place the cart half a block higher. Interact with a chest or hopper cart to open its 27 or 5 slots. The window follows the cart and closes when it disappears, changes dimension or moves out of range. A window refers to the particular vehicle, so another cart in the same cell cannot take its place. During a freeze, placement, menu actions, fueling and attacks can commit in the player command prefix. Motion, suction, spawner clocks, fuel consumption by the engine and fuse countdowns wait for a world tick.

A powered activator rail switches off a hopper cart. An unpowered activator switches it back on. A collecting cart can take one item per tick from a container above it, or pick up an item stack in its collection volume. An ordinary hopper below can extract from the moving inventory. Cargo fullness affects rolling resistance and the comparator output of detector rails. On destruction the cargo falls out first. Survival attacks also drop the vehicle when `doEntityDrops` is true. A broken spawner cart yields an ordinary minecart. Creative attacks and direct removal leave only the cargo. This rule coverage concerns minecarts.

Chest and hopper minecarts can carry a supported `LootTable` until an inventory read or destruction. A nonzero `LootTableSeed` selects a private roll. With no seed or a zero seed, the table and slot shuffle share the named sequence or the level random stream. A comparator reading a detector rail can reveal the cargo before a player opens the cart.

For example, these operator commands create a loaded cart, a cart with collection disabled and a mobile pig spawner.

```text
/summon minecraft:chest_minecart ~ ~ ~ {Items:[{Slot:0b,id:"minecraft:stone",count:16}]}
/summon minecraft:hopper_minecart ~ ~ ~ {Enabled:0b}
/summon minecraft:spawner_minecart ~ ~ ~ {Delay:20s,SpawnData:{entity:{id:"minecraft:pig"}}}
```

The mobile spawner uses the nearby-player check and mob placement rules of a stationary spawner. An empty spawner resets its delay without producing a mob. Supported data includes one spawn choice, the standard short timing and range fields, custom names and explicit item slots. Weighted alternatives, arbitrary mob data, passengers, custom display blocks and riding controls are outside this scope. These rules use ordinary rail physics.

Use coal or charcoal in either hand to add 3,600 ticks of fuel to a furnace minecart. A charge must fit in full under the 32,000 tick limit. A cart with fuel takes its new push direction away from the player, even on an empty-hand interaction. The hot flag follows the fuel remaining after the next movement. On ordinary rails a furnace cart can travel up to 0.2 blocks per horizontal axis each tick, reduced to 0.15 in water. Its momentum can exceed this displacement limit.

A powered activator rail lights a TNT cart. The first turn lowers the fuse from 80 to 79. The cart explodes on the turn that starts at zero. A lethal survival strike drops a stationary TNT cart but gives one moving at least 0.1 blocks per tick horizontally a short fuse. A burning arrow, a hard landing or a collision with enough residual speed can trigger a blast directly. A blast from an armed cart protects rails and their supporting blocks. In 1.21.8, setting `tntExplodes` to false suppresses activation and explosions. An already ticking fuse still retires the cart at zero.

```text
/summon minecraft:furnace_minecart ~ ~ ~ {Fuel:200s,PushX:0.5d}
/summon minecraft:tnt_minecart ~ ~ ~ {fuse:60,explosion_power:2.0f,explosion_speed_factor:0.0f}
```

The fuse is a signed integer. Negative values leave the cart unlit. Explosion power and speed factor default to 4 and 1. The speed bonus uses a capped speed and a replayable random sample. Its distribution and the two draws for the short fuse are approximations based on observed outcomes. Matching the official random sequence for individual blasts remains unverified.

### Signs and hanging signs

In v15, place a sign and submit up to four plain text lines on either face. Right-click a face to edit it again. Only one player can edit a sign at a time. Sending text releases the lock. An unattended lock expires when the sign ticks and its editor is absent or out of range. During a freeze, moving away alone does not revoke an open editor.

Dye, glow ink and ordinary ink change the selected face if it has text. Honeycomb seals both faces. Clicking a sealed sign keeps the held item. Removing the supporting block breaks a standing sign, an ordinary wall sign or a ceiling-hung sign. A wall hanging sign can remain after losing a lateral support.

With the current chunk projection, frozen commands can place a sign against a plain support with empty space beside it, edit an existing sign, apply ink or dye and wax it. Hanging chains use the normal placement path on a world tick. Styled and filtered signs imported from Anvil retain their saved data for export. Their text is unavailable for plain editing and client updates. Sign commands, rich text editing and item-provided block entity data are outside this path.

### Scaffolding

In v15, click the top of a scaffold to extend it in the direction you face. Click another face to build upward. Sneaking selects the clicked face, reversed when the hit comes from inside the block. Either hand can place a segment. The scan stops at the first obstruction, at the world boundary or after seven horizontal steps. Vertical columns have no seven-block limit.

A sturdy floor supports a column. The distance to support increases by one for each horizontal step and stays the same up a column. Six blocks can hang beyond a supported column. The seventh can be placed by extending an existing scaffold, then falls if still unsupported on the next block tick. Previously supported segments break into items as updates propagate. Source water remains when a waterlogged scaffold falls or breaks.

During a freeze, the server can place scaffolding on an existing scaffold or on a plain stone, glass, obsidian or redstone block. Other clicks wait for a world tick. Nearby players hear the placement at the new block. Distance updates and falling wait for world time.

### Campfires

In v15, use either hand to put food into the first free slot of a campfire or soul campfire. The server uses the loaded campfire recipes. A campfire accepts four individual items, even while unlit or waterlogged. A creative player keeps the item in hand. Sneak to bypass insertion.

Each occupied slot advances independently while the fire is lit. When the recipe finishes, its result pops out at the fire. A saved ingredient without a matching recipe comes out unchanged. Putting out the fire cools positive progress by two ticks per tick. Breaking the block releases unfinished food. You can read the four positions and their clocks with `/data get block 0 64 0`.

A water source at placement leaves the fire unlit. Pouring water over a lit fire also puts it out. Removing the water leaves it unlit. A burning arrow can light a dry campfire. A hay bale directly below sets the signal fire state. Ordinary placement on a clear face and adding food can be committed while the simulation is frozen. The cooking clock waits for block entity ticks.

### Copper bulbs

With v15 rules, a copper bulb switches on or off each time its input goes from unpowered to powered. Removing power leaves the light unchanged. Placing a bulb or pushing one into a powered location samples the input there. An observer detects both changes in the input flag. A comparator reads 15 from a lit bulb and zero from an unlit one, including through a conducting block.

Fresh, exposed, weathered and oxidized bulbs emit light levels 15, 12, 8 and 4 respectively when lit. Waxing or scraping a bulb preserves its light state. The switch sound reaches nearby players including the person who placed the bulb. Other players also hear the placement sound.

During a freeze, the current chunk projection can place these bulbs into adjacent air against stone, glass, obsidian or a redstone block. Placements against other surfaces wait for a world tick.

### Bells

With v15 rules, mount a bell on a solid base, under a block with center support, or against a wall. An opposite wall gives a second anchor. Removing one anchor leaves the bell facing the remaining wall. Losing the final support drops the bell when tile drops are enabled.

Use the main hand on the lower part of a bell, at a height up to 0.8124 blocks from its base. On a floor stand, strike along the facing axis. On a wall bracket, strike across it. A hanging bell accepts either horizontal axis. Projectiles follow the same rule. Power rings a bell on a rising edge, in its facing direction. A newly placed bell samples power on a neighbor notification.

Each strike sounds within 32 blocks. Hits on the same side share a pending swing. During a freeze, ringing and placement on supported plain surfaces can commit immediately. The swing waits for the block event phase. A [villager](SIMULATION.md#villagers-under-v15) that hears its meeting bell heads for its remembered bed. Raid resonance is outside this interaction.

### Sponges

With v15 rules, a dry sponge on placement or a neighbor update searches connected water up to six faces away. Each pass drains at most 64 blocks. An update during placement can trigger a second pass. Absorption turns the sponge wet. The search removes flowing and source water, bubble columns, seagrass and kelp. Kelp drops respect `doTileDrops`. Draining a waterlogged block preserves its other properties and contents. Waterlogged barriers keep their water.

Placing a wet sponge in the Nether dries it immediately. The drying sound uses a separate deterministic draw in the observed pitch range. Its pitch can differ from an official server. Players hear absorption and drying, and nearby observers also hear the placement sound. While frozen, immediate hand placement is limited to supported plain surfaces with empty space at the destination. Other placements wait for the world to advance.

### Tripwire

In v15, place two hooks facing each other on sturdy walls with 1 to 40 strings between them. A hand-placed hook checks the line immediately. A raw hook block-state write waits for a string update. A taut line senses contact from supported entities and players, including creative players. Spectators do not trigger it. At a crossing a single contact can power both lines. Each active hook gives strength 15 to its neighbors and strongly powers the block it hangs on.

An occupied string checks again every ten game ticks. Breaking a taut string can power the hooks until the next hook check. Use shears to disarm the string before it breaks. Removing a supporting block breaks the hook and releases the line.

During a freeze, a player can place a string or hook into air against stone, glass, obsidian or a redstone block when the pending command batch permits immediate actions. Other placements and player breaks wait for a normal world tick. Hook detachment uses a reproducible pitch in the observed range. Its random sequence may differ from the official server.

### Decorated pots

In v15, use an item on a decorated pot to add one to its single stack. The item, damage and components must match the existing stack. Creative players keep the item in hand. Sneak with either hand occupied to bypass the pot. An empty or incompatible main hand or a full pot produces a failed wobble. An unsuccessful offhand use produces no pot sound.

A successful click plays a sound whose pitch rises as the pot fills and sends seven dust particles. A hopper or dropper feeds compatible items silently. A hopper below can take them out. A comparator reads the fraction of a full stack, from zero for empty to 15 for full. When the world is frozen and an immediate click is admitted, the sound and particles appear at once. The pot wobbles when the world advances. Several successes on one pot in one tick make it wobble once. Failures in that tick share a separate wobble.

Use `/give Bob decorated_pot[pot_decorations=["minecraft:angler_pottery_sherd","minecraft:brick","minecraft:miner_pottery_sherd","minecraft:heart_pottery_sherd"]]`. Faces are ordered back, left, right and front. Omitted trailing faces use bricks. A pot item with a `container` component may carry its stack in slot zero. Placement refuses an occupied later slot to avoid losing its contents. Read the placed stack with `/data get block 11 -60 6 item`. A stack beyond the component inspection codec remains in the inventory even if the client tile omits it.

A survival break by hand drops the pot with its decorations. The active tool and enchantment tags determine whether it shatters into four pieces instead. An arrow, trident, snowball, egg or firework impact can shatter it. The contents spill separately. A creative break drops only the contents. A waterlogged pot leaves water behind on a player break.

### Flower pots

With v15, place an empty flower pot and use a suitable plant in either hand. The two supported registries each have 37 potted plants, including the two azaleas, bamboo, cactus and saplings. Survival takes one plant. Creative keeps the held stack. Removing the support leaves the pot in place.

Use your main hand to remove the plant. An empty hand receives it directly. With another item in hand it goes into your inventory, or drops by you if there is no room. A plant that fits a pot cannot replace an existing one. Sneaking with either hand occupied bypasses the interaction. A pot stores its plant species in the block state, so the returned item has no custom stack data. A normal survival break with block drops enabled releases the pot and the plant.

### Jukeboxes

With v15 and the current chunk projection, use a music disc on an empty jukebox. While the song plays, the block supplies redstone power 15 to its neighbors and produces a colored note every second. A comparator reports the song's own strength. Playback ends after the song length plus 20 ticks. The comparator keeps its reading until the disc leaves the slot.

A hopper or dropper can insert a playable item. A hopper below can take it once playback stops. Use the full jukebox with your main hand to eject the item earlier. A survival insertion takes one item, while a creative insertion keeps its source. Sneaking with an occupied hand bypasses the block interaction. A frozen world can accept a hand interaction when the pending commands support an immediate commit. The playback clock advances only on world ticks.

Use `/data get block 11 -60 6 RecordItem` to inspect the inserted stack. During playback, `ticks_since_song_started` gives the elapsed time. To replace the record directly, use `/item replace block 11 -60 6 container.0 with music_disc_11`. Replacing it with an ordinary item stops playback. Use `with air` to clear the slot.

The song must belong to the active registry. For example, Java 1.21.4 accepts `/give Bob paper[jukebox_playable={song:"minecraft:cat",show_in_tooltip:0b}]`. Java 1.21.8 uses `/give Bob paper[jukebox_playable="minecraft:cat"]`. Removing the component disables the item's default song. Inline songs and state-only writes that would hide or synthesize a record are unsupported. A `fill` inside `execute store` that meets such a cell is refused before it changes any block.

### What players see and hear of each other

Players near you hear your steps, and you hear theirs and those of animals and monsters. The sound follows the floor, a carpet sounds on top of it, and under water steps are faint. Sneaking players are silent. Some creatures have steps of their own, others sound like the block they walk on. Players, creatures, items, boats and projectiles that fall into water splash, louder after a longer fall, and creatures that swim are heard.

Whoever falls farther than is safe raises dust from the floor, more of it after a longer fall, and everybody within 32 blocks sees it. A fall that hurts is heard together with its floor. Horses and camels are heard after any fall of more than a block. Goats, cats and golems land unhurt and unheard, and creatures that fly raise no dust.

Moving bodies send a short relative packet in the turns of the table of moving bodies. The full position follows after a jump of more than eight blocks, a change between ground and air, leaving a vehicle and a long series of short packets. Bodies at rest cost next to nothing.

A client works out the light of most block changes itself. The server sends changed light only for the outermost columns of a player's view, whose neighbors the client lacks.

### Dispensers and droppers

With v15 and the matching server data, load a dispenser with arrows, spectral arrows, tipped arrows, snowballs, eggs, experience bottles, both types of throwable potion and firework rockets. A redstone pulse fires one item from the selected slot. The outlet can face any of the six directions. A solid block at the outlet can stop the projectile immediately. In 1.21.8, brown and blue eggs keep their type in flight.

Dispenser shots have no player owner. For example, an instant damage potion can hurt a player beside the machine without crediting another player for the hit. Potion color and effects come from the carried item. A dropper ejects ammunition as a loose item or transfers it into a container. A full container leaves the stack in the dropper. An empty dispenser or dropper clicks once when triggered.

Point a dispenser at water or a full beehive or bee nest to fill a glass bottle. A water bottle turns dirt, coarse dirt or rooted dirt into mud. Shears collect honeycomb from a full hive. Honeycomb waxes eligible copper blocks, and glowstone charges a respawn anchor up to four times.

Dispensers can also collect and place water, lava and powder snow with buckets. Water evaporates in the Nether. A powder snow bucket needs an air block in front of the dispenser. An empty bottle or bucket left after a successful use goes back into the dispenser when there is room. A full dispenser ejects the returned item through its outlet.

Buckets of cod, salmon, tropical fish and pufferfish release one fish in the outlet cell and return an empty bucket. A dry slab takes the water. An already waterlogged slab or a patch of seagrass stays in place. In the Nether the water evaporates and the fish still appears. If a solid block prevents the pour, the dispenser ejects the intact bucket.

A dispenser places a shulker box with its color, contents and supported item components. Leave the cell below the outlet empty for the lid to face the direction of travel. Any block below the outlet, including water, makes the lid face up. A blocked placement clicks and leaves the box in the dispenser. A dropper transfers or ejects the intact box or bucket.

### Tridents and Riptide

With v15 and matching item data, try `/give Bob trident[enchantments={loyalty:3}]`. Use either hand and hold for ten player ticks before releasing. A trident with only one durability point left cannot be thrown. After a hit or a short wait in a block, Loyalty brings the trident back toward its thrower. Leave space in your inventory to collect it.

To try Riptide, stand in water or out in the rain and use `/give Bob trident[enchantments={riptide:2}]`. Release to spin in the direction you are facing. A wall or a hit can stop the spin before twenty player ticks. A survival hit can wear the spinning hand's trident a second time, including when the other hand holds a sword. During an Overworld freeze, charging and spinning continue on the player clock. Thrown tridents wait for the world to advance.

Only the thrower can recover a player's trident. An arrow or trident loaded without an owner follows its saved pickup setting. Ordinary pickup adds the item even in Creative. Creative-only pickup removes the projectile without adding an item. Disabled pickup leaves it in place.

A spinning player carries vertical momentum between movement reports. Ground contact resets it. Water and air slow a fall at different rates. A native save retains this momentum during a spin and while waiting to release.

### Channeling and lightning

Use `/give Bob trident[enchantments={channeling:1}]` in an Overworld thunderstorm. Wait for the storm to reach full strength. Hit a creature in the open or the exposed end of a lightning rod. A roof can prevent the strike. The trident hits first, so a target can catch fire even if its recent damage protects it from a second health loss.

A struck rod supplies power for eight ticks. Lightning can clear oxidation on the copper supporting the rod and reduce weathering nearby. Waxed copper keeps its finish.

With v15, natural lightning can strike during a thunderstorm even when `randomTickSpeed` is zero. An exposed rod within 128 blocks can divert the strike. Keep a roof off the rod itself. An enabled `doFireTick` allows strikes to start fires on Normal and Hard.

### Local weather

The server checks the saved biome and the sky above the player before allowing Riptide in the rain. Glass blocks the rain. Snowfall and desert weather do not count, but direct contact with water still works in either climate. Exposed farmland regains moisture in rain. Rain can also put out a burning creature, dropped item or arrow.

Set `snowAccumulationHeight` to a value between 0 and 8 to control snow depth. A zero cap prevents new layers and still permits a cauldron to collect powder snow. An empty cauldron collects water in rain. A partially filled cauldron accepts more of the same material. These checks and the freezing of cold surface water follow `randomTickSpeed`.

Local temperature accounts for height and warmer patches in frozen oceans. In a thunderstorm, natural lightning can produce a skeleton horse trap when mob spawning is enabled. The chance depends on regional difficulty.

### Summoning thrown items

With v15, local commands and the current chunk projection, try `/summon egg ~ ~2 ~ {Motion:[0.0d,0.2d,0.8d],Tags:["trial"]}` at a loaded position. The supported types are `snowball`, `egg`, `experience_bottle`, `ender_pearl` and the splash potion entity. Use `potion` for the last one in Java 1.21.4 and `splash_potion` in Java 1.21.8. For example, use this Java 1.21.8 command with matching server data.

```text
/summon splash_potion ~ ~2 ~ {Item:{id:"minecraft:splash_potion",components:{"minecraft:potion_contents":{potion:"minecraft:swiftness"}}}}
```

The optional compound accepts `Motion`, `Rotation`, `OnGround`, `HasBeenShot`, `LeftOwner`, `Tags` and `Item`. For portable input use three doubles for motion and two floats for rotation. The entity carries one item of the matching type. Blue and brown eggs are also available in Java 1.21.8. Unsupported fields and incompatible items fail before spawning. These projectiles have no owner. A summoned pearl cannot teleport a player or renew a chunk ticket.

### Summoning arrows, tridents and fireworks

With v15, local commands and the current chunk projection, use these examples at loaded positions.

```text
/summon arrow ~ ~2 ~ {Motion:[0.0d,0.1d,1.25d],damage:14.125d,pickup:1b,crit:1b}
/summon spectral_arrow ~ ~2 ~ {Duration:100,pickup:2b}
/summon trident ~ ~2 ~ {item:{id:trident,components:{"minecraft:damage":7}},pickup:1b}
/summon firework_rocket ~ ~2 ~ {LifeTime:23,Tags:["up"]}
```

All four types have no owner. They accept `Motion`, `Rotation`, `OnGround`, `HasBeenShot`, `LeftOwner`, `Tags` and `Fire`. For an arrow or trident, use lowercase `item`. A normal arrow may carry a tipped arrow. A spectral arrow takes a spectral arrow, and a trident takes a trident. A custom potion needs matching server data. `pickup` defaults to 0. Use 1 for normal recovery or 2 for Creative removal without receiving an item. Values from 1 through 99 in `count` survive when pickup is disabled or restricted to Creative. Normal recovery requires a stack that fits the inventory and retains its wear.

An arrow accepts a bow in `weapon`, `crit`, and finite `damage` from 0 through 1024. A spectral arrow also accepts `Duration` in ticks, with −1 for indefinite glowing. Arrows and tridents accept `shake` from 0 through 7 and `inGround` with optional `life` from 0 through 32767. A trident accepts `DealtDamage`. The command rejects nonzero piercing, an explicit owner, a custom trident base damage or other unsupported state.

A rocket uses `FireworksItem` for its stack. `ShotAtAngle` selects angled flight. Both `Life` and `LifeTime` default to zero and accept 0 through 2571. A plain summon expires on its first turn. Give it a positive lifetime for a longer flight. Use matching server data for custom fireworks.

### Ground movement and pursuit

In v15, endermites, zombies, husks, drowned, zombified piglins, skeletons, wither skeletons, strays, bogged, creepers, spiders, silverfish, endermen and iron golems can wander over loaded ground. A player target interrupts wandering. An obstacle can hide the player from a strike while the creature continues to follow a route around it. Replacing a block on a diagonal path can also force a detour.

The shared ground search checks body width, headroom, one-block climbs and drops of up to three blocks. It avoids magma blocks and uses dry, full-block supports. It leaves unloaded columns alone. The search has a fixed work limit, so a long detour may end at a nearer reachable cell. Partial shapes and fluids still constrain where this search can find a route. The timing and destination of idle walks use a deterministic approximation.

### End fights and gateways

Under v15 an eligible player near the central End island activates the fight. The central ticket expires when its audience leaves. The fight tracks one dragon by UUID even if other dragons are present. The exit fountain, crystal beams, protected spikes, subsequent gateway choices and boss bar are tied to that fight.

Use four End crystals on the cardinal rim of an open fountain to start resummoning. Removing an offering interrupts it. A normal first victory awards more experience than a repeat victory when mob loot is enabled. An administrative removal of the tracked dragon bypasses the death animation and its experience drops.

For a separate encounter, summon a dragon with `/summon minecraft:ender_dragon ~ ~10 ~ {DragonPhase:10}`. The part numbers used by the client refer to one actor. Attacks on the head and the other seven parts have distinct damage rules. A perched dragon deflects arrows. A glass bottle can collect a nearby dragon's breath even before its cloud starts dealing damage.

A gateway can point to an exact destination or search nearby for a landing. An unlinked gateway in the End searches outward and constructs a return gate. The gateway's pulse and a visitor's portal cooldown have separate clocks. Spectators do not trigger the gate. A pearl traverses as a projectile and still has to land to bring its owner.

The current steering and outer-island search are models. Flight paths, obstacle handling, random choices and landing coordinates on arbitrary seeds still need comparison with both standard servers.

### Summoning endermen

In v15, try `/summon enderman ~ ~ ~5`. Look directly at its face for several ticks, then look away. An unobstructed gaze can provoke it in survival or adventure mode. A carved pumpkin worn on the head prevents this. Endermen can also attack endermites. Water, rain and projectile hits can trigger a teleport. A destination needs loaded terrain, support and enough dry room for the 2.9-block body.

Use `/summon enderman ~ ~ ~5 {carriedBlockState:{Name:"minecraft:dirt"},AngerTime:90}` to set a carried block and an anger timer. An optional `AngryAt` takes a nonzero UUID as four integers and requires a positive timer. Circuit accepts carried states it can map exactly in the selected release. With `mobGriefing` enabled, ordinary pickups consult the loaded `minecraft:enderman_holdable` tag and skip block entities. Placement requires a clear destination and a solid support other than bedrock. Carrying a block prevents ordinary distance despawning. Loot can include the carried block and an ender pearl.

With `spawn-monsters=true`, the Overworld fallback table assigns ten slots to endermen. Nether and End attempts require a population entry for the dimension. Teleport destinations, gaze timing, sunlight avoidance and the timing of block changes can differ from Java Edition.

### Summoning zombies, drowned and zombified piglins

With v15 and local commands enabled, try `/summon zombie ~ ~ ~ {NoAI:1b,PersistenceRequired:1b}` at a loaded position. Use `drowned` for a drowned. To target another dimension, use a command such as `/execute in minecraft:the_nether run summon drowned ~ 60 ~ {IsBaby:1b}`. Relative coordinates use the origin in the target dimension.

Omit the data compound to request the normal spawn rolls. An explicit `{}` uses the default values for the supported fields. You can set `Health`, `Fire`, `Rotation`, `Motion`, `IsBaby`, `NoAI`, `NoGravity`, `LeftHanded`, `PersistenceRequired`, `CanPickUpLoot` and `CanBreakDoors`. The last two flags can be stored, but their presence does not guarantee pickup or door breaking.

Use `/summon husk ~ ~ ~4` for a desert zombie. Daylight does not ignite it. A successful empty-hand attack inflicts Hunger for seven seconds per whole point of [regional difficulty](https://minecraft.wiki/w/Difficulty#Regional_difficulty). This uses the total daytime, lunar brightness and accumulated time players spent in the attacker's chunk. Early on Easy, the effect can appear and expire immediately. Holding an item or hitting a raised shield prevents Hunger.

After about 30 seconds of submerged eyes a husk starts a 15-second conversion. Once started it continues out of water. A new zombie replaces the husk at full health and retains the age class, equipment and handedness. A submerged zombie can then start a separate conversion into a drowned.

A zombified piglin summoned with `/summon zombified_piglin ~ ~ ~4` carries a golden sword. Add `{}` to summon one with empty hands. You can use the fields above to give it equipment or make it a baby. This command does not accept an anger timer or a target.

Lightning can turn a live pig into a persistent zombified piglin on Easy, Normal or Hard. The new creature keeps the pig’s position, age group and custom name. It starts with full health and a golden sword, and the next lightning pulse can hurt it. Attacking an adult can make it move faster and draw nearby zombified piglins into the fight.

Use the equipment syntax for your release. These examples equip a sword and a helmet.

- Java 1.21.4 uses `{HandItems:[{id:iron_sword},{}],ArmorItems:[{},{},{},{id:iron_helmet}]}`.
- Java 1.21.8 uses `{equipment:{mainhand:{id:iron_sword},head:{id:iron_helmet}}}`.

Unknown fields, an equipment layout from the other release and unsupported item stacks cause the summon to fail.

### Slimes and magma cubes

Use `/summon slime ~ ~ ~3 {Size:2}` for a slime with size multiplier three, or `/summon magma_cube ~ ~ ~4 {Size:3,NoAI:1b}` for a stationary magma cube with multiplier four. Both support spawn eggs and configured spawners. A summon without a compound rolls one, two or four. For an explicit compound, the server clamps `Size` to 0 through 126 and adds one. Use `wasOnGround` to set the previous landing state.

Width and height are 0.52 blocks per multiplier. Maximum health is the square of the multiplier, up to 1,024. For an explicit summon without `Health`, 1.21.4 starts with 20 and applies the size cap on the first update. Version 1.21.8 starts at the cap. An egg that changes size can retain the originally rolled health until its first update.

Both species jump toward targets and can hurt players or iron golems on contact. Disabling AI suppresses that attack. The smallest ordinary slime does no contact damage. Magma cubes can hurt at every size and resist fire and falls. At the end of the death animation, a multiplier of two or more produces two to four children at half the multiplier rounded down. Splitting works even with mob loot disabled. With loot enabled, the smallest slimes can drop slimeballs and larger magma cubes can drop magma cream.

### Silverfish and iron golems

Use `/summon silverfish ~ ~ ~3` or `/summon iron_golem ~ ~ ~4 {PlayerCreated:1b}` in a v15 world. Both also support spawn eggs and configured spawners. A cage can spawn a silverfish in darkness without a floor. A golem needs support and space for its body. It can appear in daylight, in shallow water and on Peaceful difficulty.

A disturbed silverfish can call others from infested blocks within ten blocks horizontally along each axis and five vertically. With `mobGriefing` off, the call restores the host blocks. Otherwise the blocks break and, when `doTileDrops` is on, release silverfish. Mining without a tool can also release one. Silk Touch preserves the host. The supported hosts are stone, cobblestone, ordinary, mossy, cracked and chiseled stone bricks, and deepslate. Silverfish can hide in these blocks, and a player kill can yield five experience points.

To build a golem, place four iron blocks in an upright T and add a carved pumpkin or jack o'lantern on top of the center. Leave both spaces above the arms and both spaces below them empty. A golem built this way defends against nearby monsters and ignores player provocation. A golem without `PlayerCreated` can retaliate against a player. Golems avoid attacking creepers. Use an iron ingot in either hand to restore up to 25 health, to a maximum of 100. With mob loot on, a golem can drop three to five iron ingots and up to two poppies.

Five calm [villagers](SIMULATION.md#villagers-under-v15) who slept recently can call a golem when they talk. Flower offering is outside this scope.

### Summoning spiders

In a v15 world, try `/summon spider ~ ~ ~3` or `/summon cave_spider ~ ~ ~3 {NoAI:1b,Health:8f}`. An ordinary spider has 16 health and a cave spider has 12. You can set `Health`, `Fire`, `Motion`, `Rotation`, `NoAI`, `NoGravity`, `LeftHanded`, `PersistenceRequired`, `Invulnerable`, `Silent`, `Glowing`, `CustomName`, `CustomNameVisible` and `Tags`. Omitting the entire compound rolls a follow-range modifier and handedness.

Both forms can climb after horizontal contact. When looking for a new player target, a spider checks for light below 12 at its feet. Retaliation bypasses this initial check. A spider can give up a chase in brighter light. On level ground both forms can leap toward a player from two through four blocks away. Circuit approximates the random timing of jumps and disengagement, including how long a recent hit preserves the target. A cave spider's unblocked bite can inflict Poison I for 7 seconds on Normal and 15 seconds on Hard. The spiders themselves resist poison.

A weapon carrying only Bane of Arthropods in its enchantments component can deal additional damage and apply Slowness IV to spiders, silverfish and endermites. A sweeping attack checks each victim separately. With mob loot enabled, both spiders can drop string. A player kill can also yield a spider eye and five experience points.

Both forms support hand placement, dispensers and configured spawners. Only ordinary spiders join natural packs. Spider jockeys and spontaneous group potion effects are outside this scope.

### Summoning and lighting creepers

With v15 and local commands enabled, try `/summon creeper ~ ~ ~2 {NoAI:1b,Fuse:60s,ExplosionRadius:0b}` on a loaded surface outside Peaceful difficulty. Use flint and steel or a fire charge in either hand. The creeper hisses and disappears after 60 world ticks. The zero radius lets you see the explosion without damaging nearby blocks or players.

A normal creeper has 20 health points, a 30-tick fuse and an explosion radius of 3. Getting within three blocks of a creeper that sees and targets you starts the countdown. Breaking its line of sight or moving more than seven blocks away lets the fuse wind down. Lighting it by hand commits it to exploding even with `NoAI:1b`. Each successful use in survival consumes a charge or applies tool wear, including repeated uses during the countdown. Creative players keep their items. While the world is frozen, you can light the creeper and use `tick step 1` in the server console to advance the fuse one tick at a time.

Use `powered:1b` for a charged creeper or `ignited:1b` to start the fuse at spawn. Lightning also charges a creeper. Charging doubles the configured radius. Circuit accepts `ExplosionRadius` values from 0 through 8 before doubling. Disabling `mobGriefing` protects terrain while nearby players and creatures can still take damage. A raised shield facing the explosion can block damage while the blast still pushes the player.

The summon command also accepts `Health`, `Fire`, `Motion`, `Rotation`, `NoAI`, `NoGravity`, `LeftHanded`, `PersistenceRequired`, `Silent`, `Glowing`, `Invulnerable`, `CustomName`, `CustomNameVisible` and `Tags`. Use the selected version's text format for custom names. A native save retains the countdown and charge of a loaded creeper. If its column unloads, fuse progress resets when the creeper returns. A manually ignited creeper then starts a fresh countdown.

When a creeper explodes with active effects, each effect's current level passes to a stationary cloud at its feet. The cloud starts with a radius of 2.5 blocks and a height of half a block. Starting on tick 10 it shrinks each tick and checks for targets every five ticks. Each accepted contact immediately costs another half block of radius and imposes a 20-tick wait for that target. The cloud disappears below a half-block radius.

For timed effects, 1.21.4 uses the remaining duration at the explosion. Version 1.21.8 uses one quarter of that duration, rounded down to at least one tick. Infinite effects stay infinite. Instant healing and harm use half strength and reverse on undead targets. Disabling creature loot does not suppress the cloud.

### Summoning skeletons, strays and bogged

With v15 and local commands enabled, try `/summon skeleton ~ ~ ~4` at night on a loaded surface. Use `stray` for an archer whose arrows inflict Slowness or `bogged` for one whose arrows inflict Poison. Use the data packs for the selected release to supply the arrow effects and tipped arrow drops. The three species have 20, 20 and 16 health points respectively.

Omit the data compound to give the archer a bow through its normal spawn routine. An explicit `{}` starts it with empty hands. For an offhand bow, use `{HandItems:[{},{id:bow}]}` in Java 1.21.4 or `{equipment:{offhand:{id:bow}}}` in Java 1.21.8. The same equipment, position and dimension rules apply as for zombies. The supported common fields are `Health`, `Fire`, `Rotation`, `Motion`, `NoAI`, `NoGravity`, `LeftHanded`, `PersistenceRequired` and `CanPickUpLoot`.

Use `/summon wither_skeleton ~ ~ ~4` for a wither skeleton with a stone sword. Its prepared base attack is four points. Giving it an explicit compound starts it with a two-point base and only the supplied equipment. Its successful melee hits inflict Wither for ten seconds. With a bow it fires burning arrows. It resists fire and Wither and can drop coal and bones. A credited kill can also drop a wither skeleton skull. A charged creeper can produce one through the shared head-drop rule.

A skeleton that stays in powder snow starts converting after about seven seconds at 20 ticks per second. After another 15 seconds it becomes a stray with a new identity and its original equipment. Leaving the snow early interrupts conversion. A skeleton with `NoAI:1b` cannot start the countdown.

To try shearing, use `/summon bogged ~ ~ ~2 {NoAI:1b}`. Use shears in either hand, or dispense them toward the bogged. A successful cut drops two mushrooms, each independently red or brown. Shears lose one use in survival or in a dispenser. The shorn state survives a restart. Only bogged accept the lowercase field `sheared`, which can also be set at summon time with `{sheared:1b}`.

### Summoning raiders

The ground actor interface accepts pillagers, vindicators, evokers, ravagers, vexes and illusioners. Plain summoning gives a pillager a crossbow, a vindicator an iron axe, a vex an iron sword and an illusioner a bow. With an explicit compound, including an empty one, the actor takes the specified equipment. A pillager can pick up loot even when summoned with an empty compound. An illusioner has no spawn egg.

For example, use `/summon pillager ~ ~ ~2 {NoAI:1b,PatrolLeader:1b,patrol_target:[I;2,64,-8]}` to create a stationary patrol leader with a saved destination. A patrol flag alone does not supply a banner or start a raid.

### Leads and fences

Use a lead on a supported creature or boat. Click a fence to tie the attached group. On 1.21.4 an empty-hand click on the knot releases the group. On 1.21.8 it transfers the group back when the player is holding no other leads. Secondary use on a knot only attaches leads. Shears can cut attachments on either end on 1.21.8. Secondary use on another eligible mob or boat transfers the in-range members of the group to that holder. A creature that turns into another one stays on its lead. As on the official servers, a converting zombie, husk, skeleton or zombie villager also drops a lead. A mob that such a creature held is let go and drops its lead, unless `doEntityDrops` is off. The same happens when the holder goes through a portal, also as a passenger, and the mob does not follow. A player who visits another dimension keeps the leads of the mobs that stay behind.

A happy ghast on 1.21.8 can carry four players with a harness. It can tow a boat or a large adult horse, donkey, mule or camel from four attachment points. Its leash limit is 16 blocks. Other leashed actors have a limit of 12 blocks on this release and 10 blocks on 1.21.4.

### Brushing

On v15, hold a brush on suspicious sand or gravel. Ten effective strokes reveal the find through the first side brushed. Progress retreats after a pause. Breaking a block or removing its support can destroy the find. Desert wells and ocean ruins assign separate loot seeds to their finds.

With local commands enabled, try `/setblock ~ ~ ~2 suspicious_sand{LootTable:"minecraft:archaeology/desert_pyramid",LootTableSeed:555L}` on a supported surface. The configured table must be available to the server. This also works with an explicit item such as `suspicious_gravel{item:{id:"minecraft:emerald",count:1}}`. Java 1.21.4 refuses the command when it would change only the contents of the same block. Java 1.21.8 replaces them.

### Fish and water buckets

With v15 and local commands enabled, try `/summon salmon ~ ~ ~2 {type:"large",Tags:["shoal"]}` in water. The other species are `cod`, `tropical_fish` and `pufferfish`. All four have 3 health points and lose air on land. Use `/summon pufferfish ~ ~ ~3 {NoAI:1b,PuffState:2}` for a stationary, fully inflated fish. A nearby player in Survival can take contact damage and poison even with the fish's AI disabled. `Silent:1b` suppresses the warning but leaves the sting active.

Omit the data compound to sample a variant. An explicit `{}` gives a medium salmon. The salmon `type` accepts `small`, `medium` or `large`. A tropical fish accepts an integer `Variant`. Java 1.21.4 preserves the packed value. Java 1.21.8 resets an invalid pattern and each invalid color to their defaults. The pufferfish `PuffState` accepts a nonnegative byte, short or int and caps the value at 2.

Use a water bucket in either hand on a living fish to catch it. Use the filled bucket on a block to release it, even if the bucket also has an equipment component. In the Nether the water evaporates and the fish still appears. Survival returns an empty bucket after release. Creative keeps the held bucket and adds a catch to available inventory space. With no room, a Creative catch still removes the fish without dropping an item. The bucket component examples above list the traits that survive capture. While frozen, catch and release are available in the overworld.

Fish swim in open water. Cod, salmon and tropical fish can follow an older fish of the same species. Pufferfish stay solitary. A survival or adventure player within eight blocks can trigger an escape. On land, a fish can flop into nearby water. Fish do not breed. The path search and school formation use bounded local rules, so individual routes and group membership can differ from a Java server.

An ordinary fish can disappear immediately beyond 64 blocks from the nearest non-spectator player, even with AI disabled. A fish with active AI can also disappear beyond 32 blocks after 600 ticks away from players. A closer player clears the timer. Releasing a fish from a bucket or marking it persistent protects it from both removals. Native restart preserves active paths. A full column unload followed by a return gives the fish a new runtime ID and clears its path and school link.

## Data and world tools

Use your own official server jar for the selected release. See [data packs](DATA_PACKS.md) for precedence and supported resources. Repeat the same data options for a server, import or export that uses these packs.

```bash
"$server" --data-report --game-version java-1.21.8 --vanilla-jar /path/to/server.jar
"$server" --compatibility --game-version java-1.21.4
```

Select `--game-version java-1.21.4` for DataVersion 4189 or `--game-version java-1.21.8` for 4440. Interchange covers the [supported overworld subset](PERSISTENCE.md#anvil-import-and-export) of the matching version. The newer release also [opens worlds of 1.21.4](PERSISTENCE.md#anvil-import-and-export). Stop both servers before conversion. Use a copy of the Java world and separate, non-overlapping destinations. Import accepts an empty or missing directory. Export requires a missing destination and an unused sibling path ending in `.partial`.

```bash
"$server" --import-anvil /path/to/java-copy --world "$PWD/worlds/imported"
"$server" --export-anvil /path/to/new-java-world --world "$PWD/worlds/imported"
```

With `--player-rules=v15` and a world namespace, `--import-anvil` can activate configured spawners. This includes the Nether and the End when you import those dimensions. Choose `--activate-passive-spawners` for cows, white sheep, chickens and pigs, or `--activate-mob-spawners` for all eighteen supported species. If you supply both options, the broader choice applies. By default the imported block data stays opaque and the clock stays inactive.

Activation requires a complete record without extra components. `--activate-passive-spawners` takes one unmodified species with one matching alternative of weight one. The broader option also takes several candidates with the fields listed under the `setblock` command. Unsupported or incomplete records stop the default import. With substitution an empty spawner stands in their place. The selected species and remaining delay survive export. Finish pending block actions first. Living entities in the same world must separately meet the Anvil export requirements.

With v15, Anvil import and export preserve the world default mode in `level.dat` (`Data.GameType`, an integer from 0 through 3). If no mode has been set, the server exports the configured `game-mode`. Starting play reapplies the server configuration. Recovering or exporting a stopped world does not start play. Personal modes belong to player records and are separate from this field.

The importer reports unsupported content. Opting into `--substitute-unsupported` can replace blocks and discard unsupported entities or items. The report counts them by kind, and `import-losses.txt` in the new world directory lists each with its position. Review both. Export covers a subset of saved state and leaves lighting and heightmaps for the game to compute. Keep the original world.

An item that has no saved form does not stop an export. Circuit takes out the component that cannot be saved, first from the items inside the item and only then from the item itself, and writes the rest. Empty slots at the end of a container component are dropped. The report names every such item with its dimension, position and slot, its entity, or its player and slot, together with what was left out. Other state that cannot be represented still stops the export, and nothing is left behind.

Export writes only what import accepts: at most 512 levels of nested data in a file or chunk (496 within one item), 64 MiB of data in a chunk, 16 MiB in each file under `data/` and in `level.dat`, 256 MiB in a region file and 65,536 chunks. Chunks that would make a region file too large go to `.mcc` files beside it.

### Player saves

Use `--player-rules=v15` and the same `--entity-namespace` on every open to convert supported Java player files. The player UUID is independent of the world namespace. Import creates offline players. Login resumes their position, dimension, inventory, equipment, ender chest, health, hunger and experience. Use the matching game version and packs for item components, recipes and advancement criteria. Check the [player file limits](PERSISTENCE.md#anvil-import-and-export) before converting.

For a single-player world with `Data.Player` in `level.dat`, supply `--local-player` with the local player's nonzero lower-case UUID. Set `player_uuid` and `world_uuid` first.

```bash
"$server" --import-anvil /path/to/single-player-copy --world "$PWD/worlds/solo" \
  --player-rules=v15 --entity-namespace "$world_uuid" --local-player "$player_uuid"
"$server" --export-anvil /path/to/new-single-player-world --world "$PWD/worlds/solo" \
  --player-rules=v15 --entity-namespace "$world_uuid" --local-player "$player_uuid"
```

Omit `--local-player` on export to produce separate multiplayer files for everyone. If the local key disagrees with the embedded UUID, conversion stops. An independent file of the local player is a second copy, and `level.dat` holds the one in use. Unsupported player fields stop the default conversion. With `--substitute-unsupported` such a player is left out and named. Close open menus before export.

### Player statistics

With v15, open the Statistics screen to request your own counters. The first request on a connection returns all stored entries. Later requests send changed values, including resets to zero. An unchanged request receives an empty response. Reconnecting starts a new baseline.

The server records play time, time since death and rest, departures and deaths. A living player turn advances the personal clocks even while the world is frozen. Movement counters use accepted displacements rounded to centimetres. An airborne horizontal step must exceed 25 cm to count as flight. Landing contributes to recorded fall distance in 1.21.8. In 1.21.4 the last segment ends before touchdown.

Other sources include mining, crafting and furnace output, menu openings, item pickup and voluntary drops, selected tool and projectile uses, fishing, melee damage, kills and incoming damage. The damage counters use tenths of a health point. A lethal hit can contribute more than the remaining health. Coverage varies by action. Loading a counter preserves its value even when the server has no action that increments it.

Import and export pair each `stats/<uuid>.json` file with its player UUID, including a local player. Use the same game version for both operations, or open files of 1.21.4 with 1.21.8. Unknown counters and unpaired files stop the default conversion. With `--substitute-unsupported` they are left out and named.

### Custom generator packs

A vertical or spatial density preset can travel with a world. Use a single, self-contained directory pack with standard `pack.mcmeta` and JSON worldgen resources. Set `data-pack` and `level-type` in the configuration file. For example, with the `lab:hollow` preset above, run these commands on stopped worlds.

```bash
"$server" --config shelves.properties --world worlds/shelves --export-anvil worlds/java-copy
"$server" --config shelves.properties --world worlds/returned --import-anvil worlds/java-copy
```

For a multi-dimension preset, use v15 for both export and import. Each dimension retains its settings identifier and biome source in `level.dat`. Saved biome changes override only their own column and dimension. Continued exploration requires all the original pack resources, including settings for dimensions you have yet to visit.

Export includes the external worldgen JSON and any referenced fossil templates under `datapacks/`. It keeps the original `pack.mcmeta` bytes for a plain pack with just the matching `pack_format` and a string description. For other supported metadata it writes a fresh description for the selected release. Keep the pack directory name and resources unchanged. Import checks them against your configured pack and restores the seed from the Java world before generating new columns. A changed spawn or heading, an experiment, a mismatch in the generator or a different fixed biome stops conversion. Archive packs, overlays, filters, links and packs with additional resource kinds are outside this conversion path.

### Built-in experiments

For either supported release, select any of `minecart_improvements`, `redstone_experiments` and `trade_rebalance` when creating a world or importing an experimental Anvil world. Use the unmodified server jar of the same release. Name each one in `initial-enabled-packs` of `server.properties`, in a `builtin-pack` line of the configuration or with `--builtin-pack`. External packs can lie above them. Conversion commands refuse external packs with this option.

```bash
"$server" --serve --offline --vanilla-jar /path/to/server.jar --builtin-pack trade_rebalance --world "$PWD/worlds/trade"
"$server" --export-anvil "$PWD/worlds/trade-copy" --world "$PWD/worlds/trade" --vanilla-jar /path/to/server.jar
"$server" --import-anvil "$PWD/worlds/trade-copy" --world "$PWD/worlds/trade-imported" --vanilla-jar /path/to/server.jar --builtin-pack trade_rebalance
```

Stop the server before exporting. When you restart or export a Circuit world, supply the same jar. Circuit restores the selection from the save. It refuses a different experiment, a change from a regular save to an experiment, or an import without a matching selection. Checking `--data-report` has no effect on the world.

The selection controls the [data stack, feature flags, client registries and Anvil identity](DATA_PACKS.md#inspecting-a-built-in-experiment). A world keeps the experiments it was created with. `/datapack` and `/reload` work on its external packs.

- `minecart_improvements` changes cart placement and motion. Use `/gamerule minecartMaxSpeed` to read the speed limit or supply a value from 1 to 1,000 blocks per second to change it. The default is 8. In v15, viewers receive movement steps along the track.
- `redstone_experiments` changes how dust propagates power and notifies nearby blocks. The recordings cover dust shapes, steps and quasi-connectivity. The order of random draws remains open.
- In v15, `trade_rebalance` changes librarian books and armorer equipment by village type. On 1.21.4 it also changes cartographer maps and wandering trader stock. On 1.21.8 Circuit already uses the new map and stock tables in ordinary worlds. The [merchant tests](../tests/view/resident_cases.cpp) check the offers sent to the customer. Comparison with official rebalance prices and restocking is still open.

Use a copy of your world. Experimental gameplay is incomplete on both releases.

## Trace fixtures

The server's fixture commands exercise the strict runtime. The separate `circuit-fixture` program uses the sequential oracle. A recording made by either tool describes Circuit's own behavior. Only independently observed traces can establish compatibility. Choose one fixture command per invocation. You may repeat `--check-fixture` to test several files. For `--diff-fixtures`, the optional `--tolerance` accepts a finite value from 0 through 1 block.

```bash
"$server" --check-fixture tests/fixtures/harness-1.21.4/lever_attachment.ctrace
"$server" --record-fixture tests/fixtures/skeletons/hopper_chain.ctrace --output /tmp/hopper.ctrace
"$server" --diff-fixtures /tmp/hopper.ctrace tests/fixtures/reference/hopper_chain.ctrace
```
