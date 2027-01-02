# SPDX-License-Identifier: AGPL-3.0-only
"""Bob watches bodies that move by themselves. As in seen/cadence a score gives each packet its tick.
Creatures wander at random, so a row of a kind does not hold their way but the rule behind it: the
turn of a body is its most frequent tick modulo the interval. `turn` counts the moves in it, `with
data` those out of it that came in one tick with data or attributes, `leaves ground`, `lands` and `alone` the
others. Bodies in a pen push each other, those with the word alone have it for themselves. `orders` counts which
packets one tick brought, in their order, and `distances` the ticks between two moves of a body. The falls, blows
and pushes are the same each time and hold their packets. A killed body pushes for another second.
"""
import itertools
import time
from collections import Counter

from probekit import Unsupported
from probekit.bare import Bare, Packets, f64, unvar

MOVES = ("move_entity_pos", "move_entity_pos_rot", "move_entity_rot", "entity_position_sync")
SEEN = {*MOVES, "rotate_head", "teleport_entity", "set_entity_motion", "set_entity_data", "update_attributes", "hurt_animation",
        "damage_event", "set_passengers", "move_minecart_along_track", "entity_event"}
WALKERS = ("pig", "cow", "sheep", "chicken", "rabbit", "horse", "wolf", "goat", "villager", "iron_golem", "zombie", "skeleton", "creeper", "spider",
           "enderman", "slime", "endermite", "pillager", "bat", "bee", "allay", "parrot", "vex", "blaze", "ghast", "phantom", "squid", "cod", "dolphin", "turtle",
           "pig in water", "zombie in water", "villager in water", "drowned in water",
           "pig alone", "cow alone", "horse alone", "goat alone", "villager alone", "zombie alone", "skeleton alone", "ghast alone", "allay alone", "blaze alone")
SWIMMERS = {"squid", "cod", "dolphin", "pig in water", "zombie in water", "villager in water", "drowned in water"}
STONE = 'Item:{id:"minecraft:stone",count:1}'


def run(context):
    server = context.server
    packets = Packets(context.reports)
    server.setup("fill -3 -61 -3 30 -61 40 stone", "scoreboard objectives add beat dummy", "scoreboard objectives setdisplay sidebar beat",
                 '?setblock 0 -62 -3 repeating_command_block{auto:1b,Command:"scoreboard players add now beat 1"}', "time set 18000",
                 "fill 9 -60 9 23 -57 23 glass", "fill 10 -60 10 22 -57 22 air")
    alice, bob = (Bare(server, packets, name) for name in ("alice", "bob"))
    server.clients += [alice, bob]
    server.setup("gamemode creative alice", "gamemode creative bob", "?tp alice 0.5 -60 0.5", "?tp bob 7.5 -60 16.5")
    for player, x, z in ((alice, .5, .5), (bob, 7.5, 16.5)):
        player.send("move_player_pos", f64(x, -60, z) + b"\1")

    # Every scene has UUIDs of its own.
    scene = itertools.count(1)
    here = lambda n: f"UUID:[I;0,0,{current},{n}]"
    current = 0

    def watched(ticks, action=lambda: None):
        """Rows of [tick, packet, entity number, fields] and the numbers of what appeared, by the last byte of its UUID."""
        begin, numbers = len(bob.rows), {}
        action()
        time.sleep(ticks / 20)
        bob.fence()
        now, first, rows = None, None, []
        for _, name, fields in bob.rows[begin:]:
            if name == "set_score" and fields[1:4] == b"now":
                size, rest = unvar(fields[4:])
                now = unvar(rest[size:])[0]
                first = now if first is None else first
            elif name == "add_entity":
                number, rest = unvar(fields)
                if rest[:8] == bytes(8) and int.from_bytes(rest[8:12]) == current:
                    numbers[rest[15]] = number
                    rows.append([(now or 0) - (first or 0), name, number, ""])
            elif name in SEEN and now is not None:
                number, rest = unvar(fields)
                rows.append([now - first, name, number, rest.hex()])
        return rows, numbers

    def rule(rows, number, interval=3):
        ticks, ground, steps = {}, {}, {}
        for tick, name, who, fields in rows:
            if who == number and name != "add_entity":
                ticks.setdefault(tick, []).append(name)
                if name in MOVES:
                    now = int(fields[-2:], 16)
                    steps[tick] = "alone" if now == ground.get("at") else "lands" if now else "leaves ground"
                    ground["at"] = now
        # The first two ticks belong to the appearance.
        born = next((tick for tick, name, who, _ in rows if who == number and name == "add_entity"), -9)
        ticks = {tick: names for tick, names in ticks.items() if tick > born + 2}
        moving = [tick for tick, names in ticks.items() if any(name in MOVES for name in names)]
        turn = Counter(tick % interval for tick in moving).most_common(1)[0][0] if moving else 0
        found = Counter()
        for tick, names in ticks.items():
            told = {"move": any(name in MOVES for name in names), "motion": "set_entity_motion" in names, "head": "rotate_head" in names}
            urgent = "set_entity_data" in names or "update_attributes" in names
            for what, present in told.items():
                if present:
                    found[f"{what} {'turn' if tick % interval == turn else 'with data' if urgent else steps.get(tick, 'alone')}"] += 1
            found["full"] += names.count("entity_position_sync")
        return found, Counter(" ".join(names) for names in ticks.values()), Counter(b - a for a, b in itertools.pairwise(moving))

    for name in WALKERS:
        kind, current = name.split()[0], next(scene)
        water = name in SWIMMERS
        server.setup(f"fill 10 -60 10 22 -57 22 {'water' if water else 'air'}")

        def appear():
            for n in range(1 if "alone" in name else 5):
                server.ask(f"summon {kind} {12 + 2 * n}.5 {-59 if water else -60} {14 + n % 2 * 3}.5 {{PersistenceRequired:1b,{here(n + 1)}}}")
        rows, numbers = watched(260, appear)
        found, orders, distances = Counter(), Counter(), Counter()
        for number in numbers.values():
            one, order, distance = rule(rows, number)
            found += one
            orders += order
            distances += distance
        context.case(f"walking {name}", lambda: {"bodies": len(numbers), "moves": dict(sorted(found.items())),
                                                "distances": sorted(distances.items())[:12], "orders": dict(orders.most_common(14))})
        server.ask("kill @e[type=!player]")
        time.sleep(1.4)
    server.setup("fill 10 -60 10 22 -57 22 air")

    def told(name, ticks, *commands, bodies=(1,)):
        nonlocal current
        current = next(scene)
        commands = [command.replace("UUID:[I;0,0,0,", f"UUID:[I;0,0,{current},") for command in commands]
        rows, numbers = watched(ticks, lambda: server.setup(*commands))
        who = {numbers[n]: n for n in bodies if n in numbers}
        first = next((tick for tick, _, number, _ in rows if number in who), 0)
        mark = (lambda number: [who[number]]) if len(bodies) > 1 else (lambda number: [])
        context.case(name, lambda: [[tick - first, *mark(number), what, fields[:160]] for tick, what, number, fields in rows if number in who][:80])
        server.ask("kill @e[type=!player]")
        time.sleep(1.4)

    for name, kind, extra in (("pig", "pig", ""), ("zombie", "zombie", ""), ("armor_stand", "armor_stand", ""),
                              ("sand", "falling_block", 'BlockState:{Name:"minecraft:sand"},Time:1,'),
                              ("anvil", "falling_block", 'BlockState:{Name:"minecraft:anvil"},Time:1,'), ("oak_boat", "oak_boat", ""),
                              ("minecart", "minecart", ""), ("item", "item", STONE + ","), ("tnt", "tnt", "fuse:200,"), ("snowball", "snowball", ""),
                              ("arrow", "arrow", ""), ("experience_orb", "experience_orb", "Value:1,"), ("egg", "egg", ""),
                              ("firework_rocket", "firework_rocket", ""), ("ender_pearl", "ender_pearl", ""), ("wind_charge", "wind_charge", "")):
        told(f"falling {name}", 60, f"?summon {kind} 16.5 -45 16.5 {{{extra}UUID:[I;0,0,0,1]}}")
    server.setup("fill 10 -60 16 22 -60 16 powered_rail[shape=east_west]", "fill 10 -61 16 22 -61 16 redstone_block")
    told("rolling minecart", 90, "?summon minecart 11.5 -59.9375 16.5 {UUID:[I;0,0,0,1],Motion:[0.3d,0.0d,0.0d]}")
    server.setup("fill 10 -60 16 22 -60 16 air", "fill 10 -61 16 22 -61 16 stone", "setblock 10 -60 16 water")
    time.sleep(3)
    told("drifting oak_boat", 90, "?summon oak_boat 11.5 -59.5 16.5 {UUID:[I;0,0,0,1]}")
    told("drifting item", 90, f"?summon item 11.5 -59.5 16.5 {{{STONE},UUID:[I;0,0,0,1]}}")
    server.setup("fill 10 -60 10 22 -57 22 air")
    # A cow on a pig in a boat, at rest and moved by commands.
    seat = lambda kind, n: f'?summon {kind} {12 + n}.5 -60 16.5 {{NoAI:1b,Tags:["s{n}"],UUID:[I;0,0,0,{n}]}}'
    stack = (seat("oak_boat", 1), seat("pig", 2), seat("cow", 3), "?ride @e[tag=s2,limit=1] mount @e[tag=s1,limit=1]", "?ride @e[tag=s3,limit=1] mount @e[tag=s2,limit=1]")
    told("stack at rest", 140, *stack, bodies=(1, 2, 3))
    told("stack moved", 60, *stack, "?say wait", "?tp @e[tag=s1,limit=1] ~3 ~ ~", "?tp @e[tag=s1,limit=1] 15.5 -60 16.5 90 0", "?say wait",
         "?tp @e[tag=s1,limit=1] 15.5 -60 18.5", bodies=(1, 2, 3))
    # Whether the rhythm goes on in a frozen world, for a body at rest and for one that a command moves.
    current = next(scene)
    begin = len(bob.rows)
    server.setup(f'?summon cow 16.5 -60 16.5 {{NoAI:1b,Tags:["it"],{here(1)}}}')
    time.sleep(1)
    bob.fence()
    number = next(unvar(fields)[0] for _, name, fields in bob.rows[begin:] if name == "add_entity" and unvar(fields)[1][8:12] == current.to_bytes(4))

    def during(seconds, *commands):
        begin = len(bob.rows)
        server.setup(*commands)
        time.sleep(seconds)
        bob.fence()
        return [[name, unvar(fields)[1].hex()[:160]] for _, name, fields in bob.rows[begin:] if name in SEEN and unvar(fields)[0] == number]
    context.case("cow at rest in a frozen world for 10 seconds", lambda: during(10, "tick freeze"))
    context.case("cow moved in a frozen world", lambda: during(1, "?tp @e[tag=it,limit=1] ~1 ~ ~"))
    context.case("cow after the frozen world", lambda: during(4, "tick unfreeze"))
    server.ask("kill @e[type=!player]")
    time.sleep(1.4)
    body = 'attributes:[{id:"minecraft:movement_speed",base:0.0}],UUID:[I;0,0,0,1],Tags:["it"]'
    for kind in ("cow", "zombie", "villager", "horse"):
        spawn = f"?summon {kind} 16.5 -60 16.5 {{{body}}}"
        for name, event in (("hurt", "?damage @e[tag=it,limit=1] 1"),
                            ("pushed", "?data modify entity @e[tag=it,limit=1] Motion set value [0.4d,0.0d,0.0d]"),
                            ("thrown up", "?data modify entity @e[tag=it,limit=1] Motion set value [0.1d,0.5d,0.0d]")):
            # Three tries meet other ticks of the interval.
            for n in range(3):
                told(f"{kind} {name} {n}", 50, spawn, "?say wait", event)
