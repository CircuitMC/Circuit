# Survival recordings

Each row starts a fresh world at seed 1729 on both releases, in sequence. The four ghast scenes require 1.21.8. Minutes are estimates per applicable release, excluding cold report generation and retries. The script beside each JSON file gives the trial counts, additional loot salts and the outcomes to distinguish. A control shares code with its experiment and starts its own server.

From the repository root, use the jars from the worktree environment and set `CIRCUIT_PROBE_NODE_MODULES` to the directory containing `minecraft-protocol` as in the [setup instructions](README.md). Run the following once in Bash, then use any row independently.

```bash
source ./.circuit-worktree.env
export CIRCUIT_PROBE_WORK="$CIRCUIT_WORK/probe"
export CIRCUIT_PROBE_RECORDINGS="$CIRCUIT_WORK/recordings"
record_scene() {
    nice -n 10 python3 -B tools/probe/probe.py run --server official "$@"
}
```

| Command | What to compare | Minutes |
| --- | --- | ---: |
| `record_scene travel/shelter` | Zombie range and obstruction, binding, bed exit order, anchor charges | 4 |
| `record_scene travel/spawn` | First login, death and End return on four surfaces and near the border | 7 |
| `record_scene travel/nether` | New portals over different terrain, ties, border and crossing depth | 6 |
| `record_scene travel/bedside` | Blocks in, under and above the first place beside a bed or an anchor | 6 |
| `record_scene travel/carried` | Items, vehicles, creatures, riders and leashes through a Nether portal, an End portal and a gateway | 8 |
| `record_scene travel/gateways` | Ground that a gateway finds around its exit, the rest between two bodies, and players in a vehicle | 6 |
| `record_scene travel/contact` | NoAI animals, interaction after arrival, spit, float, frame and interrupted contact | 4 |
| `record_scene travel/closed` | Arrow, trident and falling sand motion with Nether travel disabled | 3 |
| `record_scene travel/shut` | Cooldowns of bodies, vehicles and players in a lit frame with Nether travel disabled | 4 |
| `record_scene travel/end` | Mounted credits, reconnect, forced End spawn, death drops, island and border links | 6 |
| `record_scene travel/ground` | Floors, plants, room, height and scattered slabs for a new Nether frame | 6 |
| `record_scene travel/links` | Reach, order and scale of searches among lit exits | 6 |
| `record_scene travel/back` | The column of a new Overworld frame for entries at parts of a block | 3 |
| `record_scene travel/loading` | Protection and ignored input before the game reports a loaded world | 4 |
| `record_scene travel/neighbors` | Creatures, distances, covers and hours that refuse a bed | 6 |
| `record_scene travel/passage` | Packets to a traveller and two watchers for portals, commands, new bodies and seats | 5 |
| `record_scene travel/landing` | New bodies over water, slabs, roofs, nothing and narrow borders | 8 |
| `record_scene vehicles/boats` | Occupied collisions, passenger pickup, bubble launch, submersion and portal entry | 6 |
| `record_scene vehicles/exits` | Preferred and fallback dismounts at walls, slabs, lava, low roofs and chunk edges | 4 |
| `record_scene vehicles/tack` | Hand and dispenser equipment, occupied seats, shearing, special stacks and saddle slot | 5 |
| `record_scene vehicles/carts` | Nested pickups, collision order and angle, fire, extreme velocity, TNT and restart | 7 |
| `record_scene structloot/cargo` | Spectator and shared vehicle windows, dimension change, unloading and full-inventory break | 7 |
| `record_scene structloot/access` | Seeded single and double chests, Luck, blocked lid, spectator, missing half, hopper and break | 6 |
| `record_scene structloot/seeds` | Missing, zero and fixed seeds on paired chests, barrels and pots opened across restart | 7 |
| `record_scene structloot/brush` | Use counts, durability and visible loot through release, alternate faces, death, fall and reload | 6 |
| `record_scene structloot/maps` | Wreck and ruin chests, absent, distant and repeated targets, map pixels and cartographers | 9 |
| `record_scene structloot/vaults` | State-only and chamber vaults, both keys, two identities, mode, death and interrupted ejection | 8 |
| `record_scene structloot/boxes` | TNT-dropped box through placement, opening, mining and piston break | 4 |
| `record_scene structloot/merge` | Repeated name, sign and contents merges, command scores and state bits | 2 |
| `record_scene structloot/tables` | Contents and slots of every container table for seven fixed seeds | 5 |
| `record_scene structloot/asked` | Commands that ask for the items or the data of a sealed container, and what is left of its table | 2 |
| `record_scene structloot/levels` | One random sequence used by values and seedless chests in three dimensions, resets and restart | 2 |
| `record_scene chunks/waking` | First entity, hopper and repeater turns on generation, promotion, reload and spawn changes | 5 |
| `record_scene chunks/view` | Two walkers and spectator tickets with view 2 and simulation 4 | 5 |
| `record_scene chunks/simulation` | Same routes with view 4 and simulation 2 | 5 |
| `record_scene chunks/light` | Glowstone, roof, masks, nibbles and heightmaps after unload and reconnect | 3 |
| `record_scene chunks/pearls` | Portal and underwater pearl suspension, owner death and renewed portal tickets | 6 |
| `record_scene ghast/hatching` | Dry and wet placement, four hydration stages, tick speed, unloading, clearance and sounds | 8 |
| `record_scene ghast/growing` | Snowball rounding, forced age, rain, altitude, AI and healing | 4 |
| `record_scene ghast/flight` | Four riders, a fifth attempt, driver succession, ceiling and travel | 5 |
| `record_scene ghast/towing` | Boat, horse and foal leads, transfer, tension, boost, shear, unloading, death and travel | 6 |
| `record_scene experiments/trades` | Rebalanced biome stock, prices, exhaustion, customers, restocking and restart | 7 |
| `record_scene experiments/trades_control` | Ordinary biome stock and customer trials | 7 |
| `record_scene experiments/careers` | Rebalanced promotions at all 13 workstations, gossip, refills and dawn | 7 |
| `record_scene experiments/careers_control` | Ordinary promotions and dawn | 7 |
| `record_scene experiments/cartography` | Rebalanced master maps in the same normal preset as `structloot/maps` | 6 |
| `record_scene experiments/rails` | Minecart steps at 8, 40 and 1000, joining viewer, passenger death, boundary, portal and restart | 9 |
| `record_scene experiments/rails_control` | Ordinary movement and resumption | 4 |
| `record_scene experiments/dust` | Competing sources, vertical step, observer and piston pulse order across a seam | 6 |
| `record_scene experiments/dust_control` | Ordinary dust and reload | 6 |
| `record_scene experiments/packs` | Ordinary startup, enable and disable failures, stored scores and restart | 3 |
| `record_scene experiments/trade_dust` | Trade and redstone selection, negotiation and persistence | 3 |
| `record_scene experiments/trade_rails` | Trade and minecart selection, negotiation and persistence | 3 |
| `record_scene experiments/rails_dust` | Minecart and redstone selection, negotiation and persistence | 3 |

## Interpreting a run

* Tick histories start at zero before the first step. A missing consecutive sample in a change list means the value stayed the same. Tick functions sample at the beginning of the tick. A frozen world can still process player input. Use the server's positions, ticket witnesses, seat packets and table tags to check that the intended event occurred.
* Compare repeated trials as distributions. A seed identifies world generation and the explicit resets identify named sequences. Neither fixes all entity draws or async loading order. The tool's strict comparison can differ on entity numbers, random draws, sounds and packet order. Inspect the case rows.
* The official server supplies saved player, sequence, map, level and structure data. Map colors are the complete signed bytes converted to unsigned bytes, zlib-compressed and written in hex. Circuit has a different save format. Its normal-world runs use the matching `CIRCUIT_BIOME_REPORTS_*` directory. `feature_packs` with two names enables both built-in packs on either server.
* The chamber case copies an ominous vault found in a placed trial chamber. A failed search leaves that question open. Verify an unloaded witness before using any unload trial. Inspect initial velocity before inferring a speed cap from a summon.
* Block packets may combine writes inside one tick. Internal dust writes and the number of level random draws still need a recording of the same cross with those events visible. The three cart scenes reuse existing machine inputs. Their end-of-tick observations do not supply the harness's ordered trace.

Run `nice -n 10 python3 -B tests/tools/probe_scene_tests.py` for the Python-only checks. The tests match the recorded command branch digests, walk the declared paths, check the argument forms used here and verify representative recorded replies. The ordinary command tree omits the experimental speed rule, so the test checks its pack and range separately. Only a server run can verify the pack codecs, live client exchange and durations.
