# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 1. A first victory, one uninterrupted repeat kill, an interruption after the
first rebuild and a ritual with three restarts. Compare all ten pillars within each rebuild.

A surviving beam or protected crystal dates cleanup. The first new beam after loading
distinguishes a restarted phase, a resumed counter and an abort. Cow Health and Motion
beside the crystals separate damage from impulse. Compare orb values, egg and gateway
consumption with the first death. Absence of a second dragon leaves repeat rewards open.
"""
from probekit import ProbeError, end, encounter
from probekit.end import prepare


def run(context):
    watch = encounter.Watch(context)
    server = context.server
    context.case("entry", lambda: end.enter(watch))
    context.case("first death", lambda: end.kill(watch))
    x, y, z = end.portal(server)

    def offer():
        server.setup("?kill @e[type=experience_orb]", "?kill @e[type=end_crystal]",
                     end.END + f"tp bob {x+8.5} {y+1} {z+4.5}",
                     "item replace entity alice weapon.mainhand with end_crystal 4")
        for dx, dz in ((1, 0), (-1, 0), (0, 1), (0, -1)):
            server.setup(end.END + f"tp alice {x+.5+dx*5} {y+1} {z+.5+dz*5}")
            if server.kind == "official":
                watch.players["alice"].request(op="settle")
            watch.players["alice"].use_on(x+3*dx, y, z+3*dz, cursor=(.5, 1., .5))
            if server.kind == "official":
                watch.players["alice"].request(op="settle")
        server.setup(end.END + f"tp alice {x+8.5} {y+1} {z+.5}")
        start = watch.take(12)
        if len(start["frames"][-1].get("end_crystal", [])) < 4:
            last = start["frames"][-1]
            raise ProbeError(f"missing offering: {[gem['Pos'] for gem in last.get('end_crystal', [])]}, alice at "
                             f"{last['alice']['Pos']} holds {last['alice']['Inventory']}, ring "
                             f"{server.ask(end.END + f'execute if block {x+3} {y} {z} bedrock')}, above "
                             f"{server.ask(end.END + f'execute if block {x+3} {y+1} {z} air')}")
        return start

    def uninterrupted():
        result = {"offer": offer(), "stages": [watch.take(160) for _ in range(4)]}
        result["fight"] = end.saved(server)
        return result

    context.case("uninterrupted", uninterrupted)
    context.case("repeat death", lambda: end.kill(watch))

    def interrupt():
        result = {"offer": offer(), "rebuild": watch.take(155)}
        server.setup(f"execute in the_end positioned {x+3} {y+1} {z} run damage "
                     "@e[type=end_crystal,distance=..2,limit=1] 1 player_attack by alice")
        result["interrupted"] = watch.take(60)
        result["saved"] = end.saved(server)
        return result
    context.case("break an offering", interrupt)

    def rebuild():
        result = {"offer": offer()}
        for stage, ticks in (("preparation", 44), ("pillars", 180), ("closing", 225)):
            if stage == "pillars":
                # A target at the beam destination, just outside the pillar.
                result["aim"] = watch.take(66)
                for gem in result["aim"]["frames"][-1].get("end_crystal", []):
                    target = gem.get("BeamTarget", gem.get("beam_target"))
                    if isinstance(target, list) and len(target) == 3 and target[0] != 0:
                        a, b, c = target
                        server.setup(end.END + f"summon cow {a+6.5} {b+1} {c+.5} {{NoGravity:1b,NoAI:1b}}")
                        break
            result[stage] = watch.take(ticks)
            result[stage + " save"] = end.saved(server)
            watch.restart()
            result[stage + " load"] = watch.take(4)
        result["finish"] = []
        for _ in range(4):
            result["finish"].append(watch.take(180))
            if result["finish"][-1]["frames"][-1].get("ender_dragon"):
                break
        return result
    context.case("restart at each stage", rebuild)
