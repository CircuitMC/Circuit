# Recording the player scenes

Run from the project root with the jars, Java and the existing Node client described in
[the probe guide](README.md). Set `CIRCUIT_PROBE_NODE_MODULES` to the absolute path of the
`node_modules` directory containing `minecraft-protocol`. The worktree environment supplies
the two jar paths and the scratch directory.

```bash
source ./.circuit-worktree.env
record_player_scene() {
    nice -n 10 python3 tools/probe/probe.py run --server official \
        --work "$CIRCUIT_WORK/probe" --recordings "$CIRCUIT_WORK/recordings" --retries 0 "$@"
}
```

Each invocation below records both releases. A version missing the required capability gets
a `not-applicable` row. Each id starts its own world even when multiple ids are passed together.
For Circuit replace `--server official` with `--server circuit --circuit "$CIRCUIT_SERVER"`
where `CIRCUIT_SERVER` names the built executable. Keep the official jars available. Add
`--keep` to preserve the scratch world, console log and full client files locally during
diagnosis. The RCON world also contains temporary connection settings.

## Schedule

Times are estimates in minutes for one version, with one number per scene. Start with
the inventory and sleep scenes. Read the opening comment in each script before interpreting
its result. The commands and raw replies are observations. No new expected outcomes are
encoded in the scripts.

| Run | What to compare | Minutes |
| --- | --- | --- |
| `record_player_scene menus/handwork` | Repeated and Shift placement in both grids, mixed and missing wood, both flowers in stew, map swap totals | 4 |
| `record_player_scene menus/interrupted` | Movement and close, creative drag, broken trapped double chest, beacon payment on death | 4 |
| `record_player_scene menus/workshops` | Renaming, curses, enchantment costs, trims and spectator clicks. Custom trim materials require 1.21.8 | 3 |
| `record_player_scene menus/benches` | Every stonecutting choice, trim, netherite upgrade, loom pattern and sherd | 6 |
| `record_player_scene menus/book` | Every recipe of the book placed once at a crafting table | 8 |
| `record_player_scene progress/pickup` | Partial pickup, mining before collection, absorption, resistance, breakage, spyglass and book counters | 3 |
| `record_player_scene worlds/beds worlds/sleep` | Zombie danger, binding, eligible sleepers, thresholds and last-tick interruptions | 3, 5 |
| `record_player_scene worlds/sky worlds/border` | Weather timers and ramps, portal landings, spawn search and damage across restarts | 6, 4 |
| `record_player_scene worlds/spectators worlds/packs` | Spectator loading after death and fresh-column night spawns by difficulty and age | 4, 6 |
| `record_player_scene seen/tracking seen/events` | Entity cutoffs, resizing, unseen chest, piston and note audiences | 5, 3 |
| `record_player_scene seen/updates seen/voices` | Banner and beacon updates, calls, trades, shearing, spawn eggs and Warden distance | 3, 7 |
| `record_player_scene seen/targets seen/timers` | Beam, tongue and Wither links, digging, playing dead and mid-jump death | 6, 6 |
| `record_player_scene chat/teams` | Player and block messages, team changes, collision and friendly fire | 6 |
| `record_player_scene chat/locator chat/notices` | Waypoints, visibility, End return, dialogs, response and clear on 1.21.8 | 5, 2 |
| `record_player_scene join/returns join/latency` | Flight persistence, replacement, tab latency and play or configuration timeouts | 4, 4 |
| `record_player_scene join/registries join/required` | Matching, empty and mismatched pack selections, tags, required-pack replies and silence | 3, 2 |
| `record_player_scene join/transfer` | Source instruction, destination opt-in, server links, brand and unknown channel | 4 |
| `record_player_scene admin/admission admin/protection` | Capacity and access races, delayed break or edit, bucket use at spawn | 4, 4 |
| `record_player_scene admin/idle admin/listing` | Idle actions and freeze, server icon, profile consent and UDP Query | 5, 4 |
| `record_player_scene admin/console admin/remote` | Operator feedback on clock and save commands, RCON fragments, authentication and shutdown | 5, 2 |
| `record_player_scene cmdblocks/placement cmdblocks/carts` | Six directions and adjacent power, rail cadence and detector priority | 3, 4 |
| `record_player_scene cmdblocks/chain cmdblocks/joints` | Cross-column reactivation, retained jigsaws at depths one and two | 3, 3 |
| `record_player_scene commands/merges commands/slots` | Six block merges, horse.3 alias, fractional modifier rounding | 3, 2 |
| `record_player_scene commands/draw_control commands/draw_uniform commands/draw_chance` | Pairs of draws in three independent worlds | 3 each |
| `record_player_scene commands/shadow commands/traces` | Broken overrides and repairs, nested debug files, results and feedback | 3, 2 |
| `record_player_scene commands/tests commands/create` | Test permission and completion on both. Instance actions and pack creation on 1.21.8 | 4, 3 |

The next scenes speak the protocol directly (`probekit/bare.py`), which needs the packet report of the release, and keep what they receive as bytes. The dry run does not cover them.

| Scenes | What to compare | Minutes |
| --- | --- | --- |
| `join/early join/limits` | Broken, misplaced and repeated packets from the first byte to the game, silence in the configuration, samples of the tick, targets that end the connection and the largest click action | 4, 7 |
| `join/inputs` | The answer to some 180 unusual packets each from an operator and another player, and to damaged frames | 5 |
| `seen/particles` | Every particle with options, as bytes, and the errors of missing or wrong options | 3 |
| `seen/sessions seen/rare` | Every packet of an ordinary session of two players, and when the rarest packets come | 4, 3 |
| `seen/locks` | The lock of the difficulty across restarts with the same and another difficulty in the properties | 2 |
| `seen/standing` | What a player who joins and stands still is shown, and which movement ends it | 2 |
| `seen/cadence` | In which ticks and by which packets a viewer learns that a player, a rider, a vehicle or one of 24 other kinds moved | 7 |
| `seen/steps` | The footsteps and wounds of a player on each group of blocks, as another player hears them | 5 |
| `seen/treads` | The footsteps of every creature, grown and young | 10 |
| `seen/score` | What raises or clears the score of a player, and which entity data and experience packets show it | 3 |

## Reading the evidence

* Every world uses seed zero. Each draw scene resets with seeds 5 through 28, once each.
  Compare equal trial numbers. Repeat the control into a separate recording directory
  before attributing a shift to an intervening draw. An unnamed stream may vary between runs.
* The regional trial uses eight 60-tick windows for each of four difficulties and four days
  in newly visited areas. Weather chooses eight durations. The border has eight new players
  per fixed width. The jigsaw trial has eight copies for each depth and retention choice.
* The voice trial has eight copies per ambient species, eight shearings and eight Warden
  trials. The target trial has eight attempts per pair. The timer trial follows eight
  animals per species together. Count only trials that show the event and the viewer's
  presence. Missing activity during a bounded window gives no probability of zero.
* Admission races use eight pairs with alternating release order. Replacement uses four
  pairs per phase. Check login, disconnection and roster order on the shared millisecond
  clock. Client clocks are sampled on the same machine. Use differences from each login.
  The listing scene takes eight status readings per state. Cached responses may repeat.
* Use the stored result and success, including the untouched sentinel, together with the
  sender's chat and subsequent state. Raw times, entity numbers, identities, trace filenames,
  sampled calls and packet splits can differ across recordings. Compare the event sequence
  and controls before inferring a rule from a byte difference.
* Check the recorded loaded tests before claiming an unload. Player and neighboring tickets
  can keep a column resident. A missing sleep intervention or target link also leaves that
  timing question open. An unsupported Circuit command can prevent the setup of a case.
  Circuit has no RCON listener.

## Needs a recording beyond these controls

* **Authenticated chat and administration, both releases.** Use three verified players,
  including two operators. Exchange 25 public messages plus whispers and team messages,
  change visibility, renew keys, reconnect and record acknowledgement failures. Capture
  deletion before and after acknowledgement with cached signature references. Repeat
  signed Unicode kick, ban and address ban with sender, target, second operator and console,
  then restart and attempt re-entry. Capture verification failures and malformed login
  acknowledgements with the raw disconnect text. The scripted client here is offline.
* **Reconfiguration and cookies, both releases.** Move a player already in play back to
  configuration, change registry definitions and tags, offer two packs, remove one, refuse
  the other, then return to play. Record interrupted negotiation too. During a real handoff
  request an absent cookie, store a 5120-byte value and request it on the destination.
  The transfer probe uses sequential servers and replays the destination handshake.
  The required-pack probe simulates statuses without fetching files.
* **Dialogs, 1.21.8.** Show the styled notice during configuration and press Escape in a
  graphical client. Capture the response alongside explicit clear, reconnect and the
  receiving custom action handler. The scripted no-response control cannot identify Escape.
* **Regional difficulty, both releases.** Repeat the four difficulties at days 3, 63, 64
  and 68 in matched columns with inhabited times exactly 0 and 3,600,000. Record hostile
  packs, equipment and effects. Ordinary commands here cannot fix the inhabited counter.
  Command-side weather draws also leave the internal weather stream unidentified.
* **Failed GameTest, 1.21.8.** Use a registered, deliberately failing instance beside
  a passing one across x=15 and 16. Run, verify, stop, run failed tests, reset and clear.
  Include unload, dimension change and restart with a second operator and ordinary
  witness. Capture instance state, chat and stored results. Only `minecraft:always_pass`
  is in the recorded registry. Rejecting a missing id cannot establish failure tracking.
* **Timing controls, both releases.** If a requested boundary was missed, repeat the
  three-way login during the actual respawn or transfer, break the chest halfway through
  the drag with only the other half unloaded, remove the chain's neighbor between pulse
  and execution, or evict the activator cart exactly after vehicle tick three. Require
  affirmative evidence of the timing or eviction in each case.

## Dry checks

```bash
TMPDIR="$CIRCUIT_WORK" nice -n 10 python3 -B tests/tools/player_probe_tests.py
```

This drives the scripted branches with a Python console and simulated packet rows.
It checks the command declarations against the permission digests in
`tests/fixtures/commands/tree-*.txt`, checks literal paths, redirects, argument widths,
numeric limits and selected registry names, and replays recorded chat and score forms.
Bare or hidden test commands, missing ids and deliberately corrupt high-priority files
are negative controls. The declaration packets do not specify every component codec,
or prove that a particular packet will arrive. Live recordings decide those questions.
