# SPDX-License-Identifier: AGPL-3.0-only
"""Bob watches. A score that a command block raises every tick stands on the sidebar, so each packet can be
given its tick. `still` stands untouched, `carried` is moved a hundredth of a block by a command in
every tick. A row of a kind has how often each packet came, the distances between two of them in
ticks, the ticks of the full positions and the first ten packets. Alice is the player who moves.
"""
import time
from collections import Counter

from probekit import Unsupported
from probekit.bare import Bare, Packets, f32, f64, unvar

MOVES = {"move_entity_pos", "move_entity_pos_rot", "move_entity_rot", "entity_position_sync", "rotate_head", "teleport_entity", "set_entity_motion",
         "set_entity_data"}
KINDS = {"pig": "NoAI:1b", "zombie": "NoAI:1b", "villager": "NoAI:1b", "bat": "NoAI:1b", "squid": "NoAI:1b", "armor_stand": "", "oak_boat": "", "minecart": "",
         "item": 'Age:-32768,PickupDelay:32767,Item:{id:"minecraft:stone",count:1}', "experience_orb": "Value:1", "tnt": "fuse:32000",
         "arrow": "NoGravity:1b", "snowball": "NoGravity:1b", "fireball": "", "end_crystal": "",
         "item_display": "", "marker": "", "interaction": "", "area_effect_cloud": "Duration:30000,Radius:1f", "eye_of_ender": "", "shulker": "NoAI:1b",
         "evoker_fangs": "", "trident": "NoGravity:1b", "llama_spit": "NoGravity:1b"}


def run(context):
    server = context.server
    packets = Packets(context.reports)
    server.setup("fill -3 -61 -3 20 -61 40 stone", "scoreboard objectives add beat dummy", "scoreboard objectives setdisplay sidebar beat",
                 '?setblock 0 -62 -3 repeating_command_block{auto:1b,Command:"scoreboard players add now beat 1"}',
                 '?setblock 1 -62 -3 repeating_command_block{auto:1b,Command:"execute as @e[tag=carried] at @s run tp @s ~0.01 ~ ~"}')
    alice, bob = (Bare(server, packets, name) for name in ("alice", "bob"))
    server.clients += [alice, bob]
    server.setup("?tp alice 0.5 -60 0.5", "?tp bob 8.5 -60 20.5")
    step = lambda z, ground=1, x=.5: alice.send("move_player_pos", f64(x, -60, z) + bytes([ground]))
    step(.5)
    bob.send("move_player_pos", f64(8.5, -60, 20.6) + b"\1")

    def watched(ticks, action=lambda: None):
        """Rows of [tick, packet, entity number, fields], the ticks counted from the first one seen."""
        begin = len(bob.rows)
        action()
        time.sleep(ticks / 20)
        bob.fence()
        now, first, rows = None, None, []
        for _, name, fields in bob.rows[begin:]:
            if name == "set_score" and fields[1:4] == b"now":
                size, rest = unvar(fields[4:])
                now = unvar(rest[size:])[0]
                first = now if first is None else first
            elif name in MOVES and now is not None:
                number, rest = unvar(fields)
                rows.append([now - first, name, number, rest.hex()])
        return rows

    def summary(rows):
        ticks = {}
        for tick, name, _ in rows:
            ticks.setdefault(name, []).append(tick)
        return {"packets": {name: len(found) for name, found in ticks.items()},
                "distances": {name: sorted(Counter(b - a for a, b in zip(found, found[1:])).items()) for name, found in ticks.items()},
                "full": ticks.get("entity_position_sync", [])[:20], "first": rows[:10]}

    def of(rows, number):
        return [[tick, name, fields] for tick, name, who, fields in rows if who == number]

    def walk(count, pace=.05, **options):
        def go():
            for n in range(count):
                step(.5 + .1 * (n + 1), **options)
                time.sleep(pace)
        return go

    def nod():
        for n in range(20):
            alice.send("move_player_rot", f32(n * 9, n) + b"\1")
            time.sleep(.05)

    def hop():
        for n in range(12):
            step(.5, n // 3 % 2)
            time.sleep(.05)

    case = lambda name, ticks, action=lambda: None: context.case(name, lambda: summary(of(watched(ticks, action), alice.entity)))
    case("player still", 400)
    case("player walks", 20, walk(60))
    case("player back", 10, lambda: step(.5))
    case("player turns", 20, nod)
    case("player ground", 20, hop)
    for distance in (7.9997, 7.9999, 8):
        server.setup("?tp alice 0.5 -60 0.5")
        step(.5)
        time.sleep(.5)
        case(f"player moved {distance}", 15, lambda: server.ask(f"tp alice {.5 + distance} -60 0.5"))
        step(.5, x=.5 + distance)
    server.setup("?tp alice 0.5 -60 0.5")
    step(.5)
    case("player walks on", 20, walk(560))

    for mode, ticks in (("still", 500), ("carried", 1300)):
        numbers = {}
        begin = len(bob.rows)
        for n, (kind, extra) in enumerate(KINDS.items()):
            tag = f'Tags:["{mode}"],UUID:[I;0,0,0,{n + 1}]' + ("," + extra if extra else "")
            try:
                server.setup(f"?summon {kind} {1 + 2 * (n % 2)}.5 -60 {5 + 1.25 * n} {{{tag}}}")
            except Unsupported:
                continue
        time.sleep(1)
        bob.fence()
        for _, name, fields in bob.rows[begin:]:
            if name == "add_entity":
                number, rest = unvar(fields)
                if rest[:15] == bytes(15):
                    numbers[rest[15] - 1] = number
        rows = watched(ticks)
        for n, kind in enumerate(KINDS):
            context.case(f"{mode} {kind}", lambda: summary(of(rows, numbers[n])) if n in numbers else "never shown")
        server.ask(f"kill @e[tag={mode}]")
        time.sleep(1)

    def spawned(action):
        """The entity numbers of what an action adds, by the last byte of the chosen UUID."""
        begin, found = len(bob.rows), {}
        action()
        time.sleep(1)
        bob.fence()
        for _, name, fields in bob.rows[begin:]:
            if name == "add_entity":
                number, rest = unvar(fields)
                if rest[:15] == bytes(15):
                    found[rest[15]] = number
        return found

    # A vehicle with a rider, first at rest and then moved by a command in every tick.
    for kind, extra in (("oak_boat", ""), ("minecart", ""), ("pig", "NoAI:1b,"), ("camel", "NoAI:1b,")):
        for rider in ("alice", "@e[tag=guest,limit=1]"):
            if kind == "camel" and rider != "alice":
                continue
            numbers = spawned(lambda: server.setup(
                f'?summon {kind} 2.5 -60 8.5 {{{extra}Tags:["ridden"],UUID:[I;0,0,0,101]}}',
                '?summon zombie 4.5 -60 8.5 {NoAI:1b,Tags:["guest"],UUID:[I;0,0,0,102]}',
                f"?ride {rider} mount @e[tag=ridden,limit=1]"))
            who = "player" if rider == "alice" else "zombie"
            other = alice.entity if rider == "alice" else numbers.get(102)
            for state, ticks in (("still", 130), ("carried", 130)):
                if state == "carried":
                    server.setup("?tag @e[tag=ridden] add carried")
                rows = watched(ticks)
                context.case(f"{kind} under {who} {state}", lambda: summary(of(rows, numbers.get(101))))
                context.case(f"{who} on {kind} {state}", lambda: summary(of(rows, other)))
            server.setup("?ride alice dismount", "?kill @e[tag=ridden]", "?kill @e[tag=guest]", "?tp alice 0.5 -60 0.5")
            step(.5)
            time.sleep(1)

    # One command each, from a place at rest.
    for kind, extra in (("pig", "NoAI:1b,"), ("item", 'Age:-32768,PickupDelay:32767,Item:{id:"minecraft:stone",count:1},'), ("minecart", "")):
        for name, to in (("3 blocks", "~3 ~ ~"), ("7.99 blocks", "~7.99 ~ ~"), ("8.01 blocks", "~8.01 ~ ~"), ("3 blocks and turned", "~3 ~ ~ 90 20"),
                         ("turned", "~ ~ ~ 90 20"), ("up 2 blocks", "~ ~2 ~")):
            numbers = spawned(lambda: server.setup(f'?summon {kind} 1.5 -60 8.5 {{{extra}Tags:["sent"],UUID:[I;0,0,0,101]}}'))
            time.sleep(1)
            context.case(f"{kind} sent {name}", lambda: summary(of(
                watched(45, lambda: server.setup(f"?execute as @e[tag=sent] at @s run tp @s {to}")), numbers.get(101))))
            server.setup("?kill @e[tag=sent]")
