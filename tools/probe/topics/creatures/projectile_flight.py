# SPDX-License-Identifier: AGPL-3.0-only
"""Every projectile without a player, sampled once a tick before entities move.

A case is one shot of one scene. Its value is the list of samples [t, position, motion, rotation,
on ground, in ground]; the shots at a target also give the target's health.
"""
from probekit.recorder import TickRecorder

FIELDS = {"P": "Pos", "M": "Motion", "R": "Rotation", "g": "OnGround", "b": "inGround", "H": "Health"}
ROW = 16   # blocks between two types


def prepare(context):
    context.recorder = TickRecorder(context.server, FIELDS)


def flight(rows, area):
    """The samples up to the first one outside the loaded columns, where an entity no longer moves."""
    result = []
    for row in rows:
        result.append([row["t"], row["P"], row["M"], row["R"], row.get("g"), row.get("b")])
        if not (area[0] <= row["P"][0] < area[2] + 1 and area[1] <= row["P"][2] < area[3] + 1):
            break
    return result


def shots(scene, types):
    """(case, type, place, data, target or None) of a scene, one or more rows of blocks for each type."""
    for index, kind in enumerate(types):
        row = index * scene.get("rows", 1) * ROW + scene["at"][2]
        for number, (label, motion) in enumerate(scene["motions"].items()):
            place = [start + number * shift for start, shift in zip((scene["at"][0], scene["at"][1], row), scene["shift"])]
            data = [f"Motion:[{','.join(f'{value:.10g}d' for value in motion)}]", kind.get("data", ""),
                    scene.get("data", {}).get(label, "")]
            yield f"{scene['name']} {kind['name']} {label}", kind, place, ",".join(filter(None, data)), None


def passes(scene, types):
    """Shots that pass a target at a growing distance from its box, arriving after 1 to 13 ticks."""
    for index, kind in enumerate(types):
        for arrive in range(1, scene["arrive"] + 1):
            lane = 8.5 + (index * scene["arrive"] + arrive - 1) * 4
            for number, beyond in enumerate(scene["beyond"]):
                height = 110 + 8 * number
                yield (f"{scene['name']} {kind['name']} arrives {arrive} beyond {beyond}", kind, [8.5, height, lane],
                       ",".join(filter(None, ["Motion:[1d,0d,0d]", kind.get("data", ""), "NoGravity:1b,acceleration_power:0d"])),
                       (8.5 + arrive + 0.5, height - 1, lane + 0.3 + beyond))


def run(context):
    server, version, recorder = context.server, context.version, context.recorder
    recorder.prepare()
    types = {kind["name"]: kind for kind in context.data["defaults"]["types"]}
    for scene in context.data["cases"]:
        wanted = [types[name] for name in scene.get("types", types)]
        cases = list((passes if "beyond" in scene else shots)(scene, wanted))
        block = lambda command: [command.replace("${z0}", str(index * ROW)).replace("${z1}", str(index * ROW + ROW - 2))
                                 .replace("${in0}", str(index * ROW + 1)).replace("${in1}", str(index * ROW + ROW - 3))
                                 for index in range(len(wanted))]
        build = [line for command in scene.get("build", []) for line in block(command)]
        clear = [line for command in scene.get("clear", []) for line in block(command)]
        server.setup("?kill @e")
        server.step(2)
        server.setup("?kill @e", *build)
        server.step(1)
        targets = [(1000000 + number, "minecraft:villager", case[4], context.data["defaults"]["target"])
                   for number, case in enumerate(cases) if case[4]]
        recorder.summon(targets)
        if targets:
            server.step(2)
        rows = {}

        def record():
            entities = [(number + 1, version.fill(kind.get("type", "minecraft:" + kind["name"])), place, data)
                        for number, (_, kind, place, data, _) in enumerate(cases)]
            rows.update(recorder.record(scene["ticks"], lambda: recorder.summon(entities)))
            return len(rows)
        context.case(f"{scene['name']}: entities seen", record)
        for number, (case, *_, target) in enumerate(cases):
            def value():
                samples = rows.get(number + 1, [])
                if target is None:
                    return flight(samples, context.data["world"]["load"])
                return {"ticks": len(samples), "health": [row["H"] for row in rows.get(1000000 + number, [])]}
            context.case(case, value)
        server.setup(*(f"?{line}" for line in clear), "?kill @e")
