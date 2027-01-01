# SPDX-License-Identifier: AGPL-3.0-only
"""Compare the last owner-visible tag and cooldown with the saved player record
and the first restored sample. An empty selector while logged out alone cannot
establish destruction. The owner waits in the other dimension. Two death-rule
settings, four independent throws per setting, eight portal renewals, seed 1729.
Loaded ticks after the last arrival bound ticket duration, not the time of a disk write.
"""
from probekit import ProbeError, nbt
from probekit.crossing import crossing, light
from probekit.scene import body, load, passed, restart, samples
from probekit.server import offline_uuid


def run(context):
    s = context.server
    s.setup("tick rate 100")
    load(s, "the_nether", -16, -16, 31, 15)
    nether = "execute in minecraft:the_nether run "
    s.setup(nether + "fill -5 63 -5 11 73 9 air", nether + "fill -5 63 -5 11 63 9 obsidian",
            "fill 4 50 0 31 76 10 glass", "fill 5 51 1 30 75 9 water", "fill 14 63 -10 20 63 -1 obsidian")
    light(s, 14, 64, -2)
    light(s, 1, 64, 0, "the_nether")

    def throw(c, wet):
        s.setup("?kill @e[type=ender_pearl]", f"item replace entity {c.name} weapon.mainhand with ender_pearl",
                f"execute in minecraft:overworld run tp {c.name} " + ("15.25 69 5.5 -90 0" if wet else "15.5 64 -3.5 0 0"))
        c.rows()
        c.use(-90 if wet else 0, 0)
        c.request(op="settle")
        s.setup("tag @e[type=ender_pearl] add crossing")
        if not passed(s.ask("execute if entity @e[tag=crossing]")):
            raise ProbeError("no thrown pearl")

    def read(t):
        return {"pearl": crossing(s, "crossing", "Tags Owner"), "loaded": [
            passed(row) for row in s.answers([f"execute if loaded {x} 64 5" for x in (-32, 0, 16, 32, 64)], asking=True)]}

    def away(wet):
        name = "water" if wet else "portal"
        c = s.join(name)
        s.load(0, -16, 31, 15)
        throw(c, wet)
        course = samples(s, 2 if wet else 1, read)
        if wet:
            s.setup(nether + f"tp {name} 5.5 64 5.5")
            c.look(0, 0)
        c.quit()
        s.setup("forceload remove all", "forceload add -512 0")
        waiting = samples(s, 41, read)
        path = s.world / "playerdata" / f"{offline_uuid(name)}.dat"
        saved = nbt.read(path).get("ender_pearls", []) if path.is_file() else None
        restart(s)
        c = s.join(name)
        after = samples(s, 12, read)
        state = body(s, name, "Pos Dimension")
        c.quit()
        return {"throw": course, "without owner": waiting, "saved": saved, "rejoined": after, "owner": state}

    for wet in (False, True):
        context.case("underwater restart" if wet else "portal cooldown restart", lambda: away(wet))

    def death(vanish):
        s.rules(pearl_death=vanish)
        s.load(0, -16, 31, 15)
        c = s.join("owner")
        throw(c, True)
        s.step(2)
        s.setup(nether + "tp owner 5.5 64 5.5", "forceload remove all", "forceload add -512 0")
        c.look(0, 0)
        c.request(op="settle")
        before = samples(s, 44, read)
        s.setup("kill owner")
        after = samples(s, 8, read)
        c.send("client_command", actionId="perform_respawn")
        c.rows()
        c.quit()
        return [before, after]
    for vanish in (True, False):
        context.case(f"death vanish {vanish}", lambda: [death(vanish) for _ in range(4)])

    def loader():
        load(s, "the_nether", 48, 0, 79, 15)
        s.setup(nether + "fill 60 63 0 70 70 8 air")
        light(s, 63, 64, 3, "the_nether")
        s.load(496, 16, 543, 31)
        light(s, 511, 64, 24)
        s.setup("forceload remove all", "forceload add -512 0")
        s.step(400)
        def active(t):
            return [passed(row) for row in s.answers([f"execute if loaded {x} 64 24" for x in (448, 496, 512, 528, 576)], asking=True)]
        result = []
        for _ in range(8):
            for delay in (290, 315):
                s.setup(nether + 'summon item 64 64.25 3.5 {Tags:[parcel],Item:{id:"minecraft:stick",count:1}}')
                arrival = samples(s, 5, lambda t: crossing(s, "parcel"))
                s.setup("?kill @e[tag=parcel]")
                s.step(270)
                result.append([arrival, samples(s, delay-275, active)])
        return result
    context.case("portal renewed then expired", loader)
