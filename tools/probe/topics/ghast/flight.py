# SPDX-License-Identifier: AGPL-3.0-only
"""Compare seat positions and passenger order after each click and tick with a
sixth client watching. Corrections versus accepted Y isolate a build-height cap.
The new lead passenger's first move tests succession. Track the group on both
sides of the portal. Seed 1729, fresh mount for each interruption.
"""
from probekit.film import Film, tagged
from probekit.scene import HEARD, RIDING, dismount, load, packets, portal, vehicle
from probekit.stage import Stage

NAMES = ("alice", "bob", "clara", "dan", "eve")
MOUNT = "@e[tag=flyer,limit=1]"


def prepare(context):
    context.film = Film(context.server, players={name: "Pos Rotation Dimension Health" for name in NAMES})


def run(context):
    s = context.server
    s.setup("tick rate 100")
    stage = Stage(context, *NAMES, "witness")
    players = stage.players

    def one(event):
        s.setup("gamemode creative @a", *(f"?ride {name} dismount" for name in NAMES), "?kill @e[type=!player]", "?clear @a",
                "gamemode spectator witness", "tp witness 14.5 321 14.5", "?fill 6 300 4 28 319 12 air",
                "?fill 6 315 4 18 315 12 stone")
        s.step(22)
        for i, name in enumerate(NAMES):
            s.setup(f"tp {name} {10.5+i} 316 5.5 0 0", f"gamemode survival {name}")
        who = stage.summon("happy_ghast", 12.5, 316, 8.5, "NoGravity:1b,Tags:[flyer]")
        s.step(2)
        target = stage.id(who)
        stage.hold("alice", "white_harness")

        def told():
            return {"seen": {name: packets(context, players[name].rows(), RIDING + HEARD)
                             for name in ("alice", "bob", "witness") if name in players}}

        def follow(ticks, send=lambda t: None):
            def act(t):
                seen = told()
                send(t)
                return seen
            return context.film.follow(ticks, act, lambda rows: tagged(rows, "Pos Motion Rotation PortalCooldown equipment"))

        def state():
            return follow(0)[0][1]

        result = {"ids": {name: client.entity for name, client in players.items()}, "mount": target, "board": []}
        for name in ("alice", *NAMES):
            c = players[name]
            c.send("use_entity", target=target, mouse=0, hand=0, sneaking=False)
            c.request(op="settle")
            s.step()
            result["board"].append([name, state()])
            stage.hold(name, "air")

        def climb(t):
            if t < 28:
                vehicle(players["alice"], 12.75 + t * .25, 316.5 + t * .5, 8.5, -90, -45)
        result["climb"] = follow(28, climb)
        if event == "portal":
            load(s, "the_nether", -16, -16, 15, 15)
            s.setup("execute in minecraft:the_nether run fill -5 63 -4 10 73 6 air",
                    *portal(0, 64, 1, "the_nether", 6), *portal(20, 306, 8, size=6))
            route = [(19.5 + i * .4375, 330, 8.5 - i * .5) for i in range(1, 9)]
            route += [(23, 330 - i * .5, 4.5) for i in range(1, 47)]
            route += [(23, 307, 4.5 + i * .5) for i in range(1, 9)]
            result["descent"] = follow(len(route), lambda t: vehicle(players["alice"], *route[t], 0, 60) if t < len(route) else None)
        elif event == "dismount":
            dismount(players["alice"])
        elif event == "disconnect":
            players.pop("alice").quit()
        else:
            s.setup(f"kill {'alice' if event == 'driver death' else MOUNT}")
        result["after"] = follow(6)
        pos = result["after"][-1][1]["bodies"].get("flyer", {}).get("Pos")
        if pos and event not in ("portal", "mount death"):
            vehicle(players["bob"], pos[0] + .25, pos[1], pos[2], -90)
            s.step()
            result["next driver"] = state()
        if "alice" not in players:
            players["alice"] = s.join("alice")
        if event == "driver death":
            players["alice"].send("client_command", actionId="perform_respawn")
        s.step(3)
        return result

    for event in ("dismount", "disconnect", "driver death", "mount death", "portal"):
        context.case(event, lambda: one(event))
