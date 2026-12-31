# SPDX-License-Identifier: AGPL-3.0-only
"""Eight bodies stand around a blast on obsidian, one blast for each body. The value of a case names what became of
each: gone, hurt or unharmed, and whether it was pushed, with mobGriefing and without."""
import re


def run(context):
    server = context.server
    server.setup("time set midnight", "?gamerule doMobLoot false", "fill 0 -61 0 16 -61 16 obsidian")

    def read(path):
        for line in server.ask(f"data get entity @e[tag=v,limit=1] {path}".strip()):
            if match := re.search(r"entity data: (.*)$", line):
                return match.group(1)
        return None

    def one(case, kind, griefing):
        server.setup("?kill @e", f"?gamerule mobGriefing {str(griefing).lower()}")
        server.step(21)
        server.setup("?kill @e", "fill 6 -60 6 11 -58 11 air")
        if case.get("owner"):
            server.setup(f"summon {case['owner']} 14.5 -50 14.5 {{NoAI:1b,NoGravity:1b,UUID:[I;1,2,3,4]}}")
        data = {"item": ",Item:{id:\"minecraft:stick\",count:1}", "experience_orb": ",Value:1", "cow": ",NoAI:1b"}.get(kind, "")
        at = "8.5 -60 9.3"
        if kind in ("item_frame", "painting"):
            server.setup("setblock 8 -60 10 obsidian")
            data, at = {"item_frame": ",Facing:2b", "painting": ",facing:2b,variant:\"minecraft:kebab\""}[kind], "8 -60 9"
        server.setup(f"summon {kind} {at} {{Tags:[\"v\"]{data}}}")
        before = read("")
        if before is None:
            return "not there"
        start = float(re.search(r"([-\d.]+)d\]", read("Pos")).group(1))
        server.setup(f"execute positioned 8.5 -60 8.2 run summon {case['blast']}")
        server.step(4)
        after = read("Health")
        if read("") is None:
            return "gone"
        old = re.search(r"\bHealth: ([\d.]+)", before)
        moved = float(re.search(r"([-\d.]+)d\]", read("Pos")).group(1)) - start
        return ("hurt" if old and after and float(after.rstrip("sf")) < float(old.group(1)) else "unharmed") + \
            (" and pushed" if abs(moved) > 0.01 else "")

    for case in ({**context.data["defaults"], **case} for case in context.data["cases"]):
        context.case(case["name"], lambda: {"griefing" if on else "no griefing": {kind: one(case, kind, on) for kind in case["bodies"]}
                                            for on in (True, False)})
