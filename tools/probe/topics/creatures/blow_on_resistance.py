# SPDX-License-Identifier: AGPL-3.0-only
"""One blow with an empty hand at a creature without Resistance, with its first level and with its fifth, which
takes all damage it applies to. The value is the health before and after, and the hurt time the blow left."""
import re

from probekit import ProbeError


def run(context):
    server = context.server
    client = server.join("alice")
    server.step(2)
    server.setup("time set midnight", "tp alice 8.5 -60 8.5", "effect give alice resistance infinite 4")

    def read(kind, field):
        match = re.search(r"data: (-?[\d.]+)", " ".join(server.ask(f"data get entity @e[type={kind},limit=1] {field}")))
        return float(match.group(1)) if match else None

    def one(mode, kind, level):
        server.setup("?kill @e[type=!player]")
        server.step(21)
        server.setup("?kill @e[type=!player]", f"gamemode {mode} alice", "tp alice 8.5 -60 8.5")
        client.rows()
        server.setup(f"summon {kind} 8.5 -60 10.5 {{NoAI:1b,PersistenceRequired:1b}}")
        if level is not None:
            server.setup(f"effect give @e[type={kind},limit=1] resistance infinite {level}")
        server.step(20)
        spawned = [params["entityId"] for _, packet, params in client.rows() if packet == "spawn_entity"]
        if not spawned:
            raise ProbeError("the creature never appeared")
        before = read(kind, "Health")
        client.send("use_entity", target=spawned[-1], mouse=1, sneaking=False)
        client.rows()
        server.step(1)
        return [before, read(kind, "Health"), read(kind, "HurtTime")]

    for case in ({**context.data["defaults"], **case} for case in context.data["cases"]):
        for kind in case["kinds"]:
            for level in case["levels"]:
                name = "no Resistance" if level is None else f"Resistance {level + 1}"
                context.case(f"{case['name']}: {kind}, {name}", lambda: one(case["mode"], kind, level))
