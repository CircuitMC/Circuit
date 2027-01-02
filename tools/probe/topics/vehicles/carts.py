# SPDX-License-Identifier: AGPL-3.0-only
"""A second passenger tree after contact establishes automatic pickup. Compare
that tree after unload, restart and travel. Reverse insertion and straddle the
0.8 cosine threshold to distinguish order from angle. Fire and velocity fields
separate immediate clamping from a save-time change. Seed 1729, one copy per
geometry, eight of the TNT setup. Replay only inputs of the three machine cases.
These observations cannot recover intra-tick writes or the level RNG stream.
"""
from itertools import permutations
from pathlib import Path

from probekit.film import Film
from probekit.scene import HEARD, RIDING, load, packets, passed, portal, restart

FIXTURES = Path(__file__).resolve().parents[4] / "tests/fixtures"
KEYS = "Tags Pos Motion Rotation Fire fuse Fuel PushX PushZ PortalCooldown Passengers".split()


def identity(entity):
    return {k: [identity(p) for p in v] if k == "Passengers" else v
            for k, v in entity.items() if k in KEYS or k == "id"}


def machine(name):
    """Flat floor followed by the fixture's individual rails and obstructions."""
    tnt = name == "tnt_carts"
    source = next(iter(sorted(FIXTURES.glob(f"machines*/{name}.ctrace"))))
    lines = source.read_text().splitlines()
    _, x, _, z, end, _, south = next(line.split() for line in lines if line.startswith("area "))
    floor = "obsidian" if tnt else "stone"
    build = [f"?fill {x} 0 {z} {end} 0 {south} {floor}"]
    summons = []
    for line in lines:
        if line.startswith("at 0 set "):
            a, b, c, state = line.split()[3:]
            if b != "0" or state != "minecraft:" + floor:
                build.append(f"?setblock {a} {b} {c} {state}")
        elif line.startswith("at 2 command summon "):
            command, _, tag = line[13:].partition("{")
            tag = "," + tag if tag else "}"
            summons.append(f'{command.rstrip()} {{Tags:["probe","n{len(summons)}"]{tag}')
    return build, summons


def prepare(context):
    context.film = Film(context.server, "@e[tag=probe]")


def run(context):
    s = context.server
    s.setup("tick rate 200")
    viewer = s.join("bob")
    s.setup("gamemode spectator bob", "tp bob 42.5 6 15.5")
    s.step(3)

    def watch(ticks):
        return context.film.follow(ticks, lambda t: {"seen": packets(context, viewer.rows(), RIDING + HEARD + ("explosion",))},
                                   lambda rows: [identity(row) for row in rows])

    def clear():
        s.setup("?kill @e[type=!player]", "?fill 0 1 0 101 6 45 air")
        s.step(22)
        s.setup("?kill @e[type=!player]")
        viewer.rows()

    def replay(name):
        clear()
        build, summons = machine(name)
        for start in range(0, len(build), 100):
            s.setup(*build[start:start+100])
        s.step(2)
        viewer.rows()
        s.setup(*summons)
        return watch(120 if name == "tnt_carts" else 40)

    for name in ("own_kinds_in_carts", "own_kinds_stop_carts", "tnt_carts"):
        context.case(name, lambda: [replay(name) for _ in range(8 if name == "tnt_carts" else 1)])

    def meet(order, angle):
        clear()
        s.setup("?fill 2 0 6 25 0 10 stone", "fill 2 1 8 25 1 8 rail[shape=east_west]")
        for index in order:
            s.setup(f'summon minecart {9.5 + index} 1.0625 8.5 {{Tags:["probe","n{index}"],'
                    f'Rotation:[{angle if index == 1 else 0}f,0f],Motion:[{(.3, 0, -.3)[index]}d,0d,0d]}}')
        return watch(10)
    for order in permutations(range(3)):
        for angle in (36.8, 36.9):
            context.case(f"{order} yaw {angle}", lambda: meet(order, angle))

    def fire():
        clear()
        s.setup("fill 3 0 2 9 0 2 netherrack", "fill 3 1 2 9 1 2 fire",
                "summon minecart 3.5 1 2.5 {Tags:[probe],Motion:[0.3d,0d,0d]}")
        result = watch(6)
        s.setup("?fill 3 1 2 9 1 2 air")
        return [result, watch(24)]
    context.case("consecutive fire contacts", fire)

    def nested():
        nonlocal viewer
        clear()
        # Two side-by-side tracks, each ending against an obsidian stop.
        for i, z in enumerate((3, 11)):
            s.setup(f"fill 0 1 {z} 12 1 {z} rail[shape=east_west]", f"setblock 13 1 {z} obsidian",
                    f"summon minecart 2.5 1.0625 {z}.5 {{Tags:[probe,cart{i}],Motion:[0.39d,0d,0d]}}",
                    f"summon oak_boat 7.5 1 {z}.5 {{Tags:[probe,boat{i}]}}")
        s.setup("summon chicken 9.5 1 11.5 {NoAI:1b,Tags:[probe,bird]}")
        s.step(1)   # Circuit finds a body one tick after it was summoned
        s.setup("ride @e[tag=bird,limit=1] mount @e[tag=boat1,limit=1]")
        result = {"pickup": watch(42)}
        s.setup("forceload remove all", "tp bob 512.5 -60 0.5")
        viewer.look(0, 0)
        s.step(400)
        result["unloaded"] = not passed(s.ask("execute if loaded 7 1 3"))
        s.load(0, 0, 31, 31)
        s.setup("tp bob 10.5 6 7.5")
        s.step(10)
        result["back"] = watch(0)[0][1]
        s.setup("summon oak_boat 18.5 300 2.5 {Tags:[probe,fast],Motion:[0d,-64d,0d]}",
                "fill 16 1 9 28 1 9 rail[shape=east_west]",
                "summon furnace_minecart 18.5 1.0625 9.5 {Tags:[probe,hot],Fuel:200s,PushX:128d,PushZ:0d}")
        result["extremes"] = watch(1)
        restart(s)
        viewer = s.join("bob")
        s.step(3)
        result["restart"] = watch(0)[0][1]
        load(s, "the_nether", -16, -16, 15, 15)
        s.setup("execute in minecraft:the_nether run fill -5 63 -4 10 73 6 air", *portal(0, 64, 0, "the_nether"))
        for i in range(2):
            s.setup(*portal(19, 1, 14 + 5*i), f"?tp @e[tag=cart{i}] 20.5 1.1 {14 + 5*i}.5")
        result["portal"] = watch(6)
        return result
    context.case("boats, extreme motion and restart", nested)
