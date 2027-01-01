# SPDX-License-Identifier: AGPL-3.0-only
"""Straight replays of the selected static navigation corridors. Points are relative to each lane."""
from pathlib import Path

from . import ProbeError, field

SOURCE = Path(__file__).resolve().parents[3] / "tests/fixtures/behavior/navigation.txt"
STRIDE = 48


def trials(group):
    builds, starts, bodies = {}, {}, {}
    for line in SOURCE.read_text().splitlines():
        if line.startswith("body "):
            _, name, kind, body, target, other = line.split(" ", 5)
            bodies[name] = (kind, body, target, other)
        elif line.startswith("scene "):
            scene = line.split()[1]
            builds[scene] = []
        elif line.startswith("way "):
            starts[scene] = list(map(float, line.split()[1:]))
        elif line.startswith(("fill ", "setblock ", "after ")):
            builds[scene].append(line)
        elif line.startswith("try "):
            _, name, who, ticks, question, *rest = line.split()
            if "open:" not in line:
                continue
            if who == "fox":
                category = "pounces"
            elif question == "route" and "ring" in rest and who in ("cow", "pig", "rabbit", "strider"):
                category = "strolling"
            elif name.startswith(("shapes/climb3_ladder/", "shapes/scaffold_up3/", "water/pool_", "water/deep_bubble_up/")):
                category = "banks"
            else:
                continue
            if category == group:
                yield name, who, int(ticks), builds[name], starts[name], bodies[who]


def prepare(context):
    # An untagged newborn identifies the actual birth, independently of the parents' love timers.
    field.prepare(context, (*field.BODY, "Age", "InLove", "Fire", "Crouching", "Sitting"),
                  selectors=("@e[tag=subject]", "@e[tag=mate]", "@e[type=!player,tag=!known]"),
                  after=("tag @e[type=!player,tag=!known] add known",))


def shift(line, z):
    words = line.split()
    if words[0] not in ("fill", "setblock"):
        raise ProbeError("a changing corridor needs timed commands")
    for i in range(1, 7 if words[0] == "fill" else 4):
        words[i] = str(int(words[i]) + (8, 0, z)[(i - 1) % 3])
    return "?" + " ".join(words)


def summon(kind, data, position, z, role):
    # Use the original health as in creatures/ways. An invulnerable target prevents pursuit.
    fields = data[1:-1].replace("Invulnerable:1b,", "")
    x, y, offset = position
    return (f'summon {kind} {x + 8} {y} {z + offset} {{{fields},Tags:["{role}","known"],'
            'attributes:[{id:"minecraft:max_health",base:1024}],Health:1024f}')


def courses(rows, copies):
    result = [{"subject": [], "mate": [], "born": []} for _ in range(copies)]
    for row in rows:
        x, y, z = row["Pos"]
        lane = int((z + 8) // STRIDE)
        pos = [x - 8, y, z - 8 - lane * STRIDE]
        tags = row.get("Tags", [])
        role = "subject" if "subject" in tags else "mate" if "mate" in tags else "born"
        if role == "born" and row.get("Age", 0) >= 0:
            continue
        # Keep the start tick of each run of equal frames, and each age transition around birth.
        path = result[lane][role]
        frame = [pos, row["Motion"], row.get("OnGround"), row.get("Health"), row.get("HurtTime"),
                 row.get("Fire"), row.get("Crouching"), row.get("Sitting"), row.get("Age"), row.get("InLove")]
        if not path or path[-1][1:] != frame:
            path.append([row["t"], *frame])
    if any(not lane["subject"] or not lane["mate"] for lane in result):
        raise ProbeError("incomplete lanes")
    return result


def run(context):
    s = context.server
    copies = context.data["defaults"]["copies"]
    s.setup("tick rate 500", "time set midnight")

    def one():
        field.clear(s)
        build, mobs = [], []
        kind, data, target, other = pair
        for lane in range(copies):
            z = 8 + lane * STRIDE
            build += [f"?fill 0 -8 {z - 3} 30 10 {z + 20} air", *(shift(cmd, z) for cmd in commands)]
            mobs += [summon(target, other, points[3:], z, "mate"), summon(kind, data, points[:3], z, "subject")]
        s.setup(*build)
        s.step(3)
        s.setup("?kill @e[type=!player]", *mobs)
        log = field.measure(context, ticks, saved=True, subject=True)
        return {"ticks": ticks, "copies": courses(log["rows"], copies)}

    for name, who, ticks, commands, points, pair in trials(context.probe.id.split("/")[1]):
        context.case(f"{name} {who}", one)
