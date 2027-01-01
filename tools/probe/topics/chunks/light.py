# SPDX-License-Identifier: AGPL-3.0-only
"""Compare the two clients' masks and nibble arrays with the first full column
after a return. Light only on the first connection suggests missing resends.
Persistent differences after rejoin point to storage or relighting. Seed 1729,
two heights, two viewers. Keep the complete light payload for columns 0 and 1.
"""
from probekit import ProbeError
from probekit.scene import passed, samples

WANT = ("map_chunk", "level_chunk_with_light", "update_light", "light_update", "unload_chunk")


def light(rows):
    result = []
    for way, name, p in rows:
        if way != "rx" or name not in WANT:
            continue
        x, z = p.get("chunkX", p.get("x")), p.get("chunkZ", p.get("z"))
        if x in (0, 1) and z == 0:
            # Keep bitsets, heightmaps and every byte of the light arrays. Drop section blocks.
            result.append([name, {k: v for k, v in p.items() if k not in ("chunkData", "blockEntities", "biomes")}])
    return result


def run(context):
    s = context.server
    s.setup("tick rate 100")

    def join(name):
        c = s.join(name, want=WANT)
        s.setup(f"gamemode spectator {name}", f"tp {name} 16.5 80 8.5")
        c.look(0, 0)
        s.step(30)
        return c

    def one(y):
        # A forced ticket in column 3 keeps column 1 at the border without 0.
        s.load(0, 0, 63, 15)
        ceiling = min(319, y + 3)
        s.setup(f"?fill 12 {y} 4 20 {ceiling} 12 air")
        viewers = [join(name) for name in ("alice", "bob")]

        def read(t):
            return [light(c.rows()) for c in viewers]
        result = {"initial": read(0)}
        if any(not any(name in WANT[:2] for name, _ in rows) for rows in result["initial"]):
            raise ProbeError("no initial columns with light")
        for action, command in (("on", f"setblock 15 {y} 8 glowstone"),
                                ("roof", f"fill 12 {ceiling} 4 20 {ceiling} 12 stone replace air"),
                                ("off", f"setblock 15 {y} 8 air"),
                                ("clear", f"fill 12 {ceiling} 4 20 {ceiling} 12 air"),
                                ("return", f"setblock 15 {y} 8 glowstone")):
            s.setup(command)
            result[action] = samples(s, 6, read)
        for c in viewers:
            c.quit()
        s.setup("forceload remove 0 0 47 15")
        s.step(400)
        result["retained"] = [passed(row) for row in s.answers(["execute if loaded 0 0 0", "execute if loaded 16 0 0"], asking=True)]
        s.load(0, 0, 31, 15)
        viewers = [join(name) for name in ("alice", "bob")]
        result["rejoin"] = read(0)
        s.setup(f"setblock 15 {y} 8 air")
        result["after"] = samples(s, 6, read)
        for c in viewers:
            c.quit()
        return result

    for y in (-64, 319):
        context.case(f"height {y}", lambda: one(y))
