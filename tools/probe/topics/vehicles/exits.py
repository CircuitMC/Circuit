# SPDX-License-Identifier: AGPL-3.0-only
"""Position after the shift input gives the preferred exit. Obstruct that exact
side, then all sides. A still seated player is distinct from a fallback above
the mount. Compare the same relative layout in one chunk and straddling x=16.
Seed 1729, one dismount per fixed layout.
"""
from probekit.film import Film
from probekit.scene import RIDING, packets, shift


def prepare(context):
    context.film = Film(context.server, players={"alice": "Pos Rotation Health Fire RootVehicle"})


def run(context):
    s = context.server
    s.setup("tick rate 100")
    alice, bob = s.join("alice"), s.join("bob")
    s.setup("gamemode spectator bob", "tp bob 12.5 -54 12.5", "effect give alice resistance infinite 4 true")
    s.step(3)

    def ride(x, kind, block=None, side=None):
        s.setup("?ride alice dismount", "tp alice 2.5 -60 2.5", "?kill @e[type=!player]",
                "?fill 4 -60 4 20 -54 12 air", "?fill 4 -61 4 20 -61 12 stone")
        s.step(21)
        at = f"{x + .5} -60 8.5"
        s.setup(f"summon {kind} {at} {{NoAI:1b,Tame:1b,Rotation:[0f,0f],Tags:[mount]}}")
        s.step(1)   # Circuit finds a body one tick after it was summoned
        s.setup("ride alice mount @e[tag=mount,limit=1]")
        s.step(3)
        if block:
            low, high, state = {"ceiling": (-59, -59, "stone"), "wall": (-60, -56, "stone")}.get(block, (-60, -60, block))
            # Clear the central cell above the mount for the ordinary fallback.
            offsets = [side] if side else [(i, j) for i in range(-2, 3) for j in range(-2, 3) if i or j]
            s.setup(*(f"?fill {x+i} {low} {8+j} {x+i} {high} {8+j} {state}" for i, j in offsets))
        alice.rows()
        bob.rows()

        def act(t):
            if t < 2:
                shift(alice, t == 0)
            return {"seen": [packets(context, client.rows(), RIDING) for client in (alice, bob)]}
        frames = context.film.follow(3, act, lambda rows: [])
        for _, frame in frames:
            frame["seated"] = frame["alice"].pop("RootVehicle", None) is not None
        return frames

    for x in (8, 15):
        for kind in ("horse", "pig", "camel", "strider"):
            def layouts():
                clear = ride(x, kind)
                px, _, pz = clear[-1][1]["alice"]["Pos"]
                dx, dz = round(px - x - .5), round(pz - 8.5)
                first = (dx, dz) if dx or dz else (1, 0)
                return {"open": clear, "first": first, **{f"{block} {key}": ride(x, kind, block, side)
                        for block in ("wall", "stone_slab[type=bottom]", "ceiling", "lava")
                        for key, side in (("one", first), ("all", None))}}
            context.case(f"{kind} at {x}", layouts)
