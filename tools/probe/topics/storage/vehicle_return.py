# SPDX-License-Identifier: AGPL-3.0-only
"""The seats of a boat that a player shares with a creature.

The first passenger sits in front and steers. A client that comes back gets no list, so the server is asked.
"""
import time

from probekit import ProbeError

PLAYER = "alice"
HULL, BIRD = "@e[tag=hull,limit=1]", "@e[tag=bird,limit=1]"


def run(context):
    server = context.server
    species = {name: number for number, name in context.reports.names("entity_type").items()}

    def seats():
        """Who sits in the boat, from the front."""
        deadline = time.monotonic() + 60
        while time.monotonic() < deadline:
            if any("Test passed" in line for line in server.ask(f"execute if entity {HULL}")):
                lines = server.ask(f"execute as {HULL} on passengers run data get entity @s Health")
                riders = ["player" if PLAYER in line else "creature" for line in lines if "entity data" in line]
                if len(riders) == 2:
                    return riders
            time.sleep(0.5)
        raise ProbeError("the boat does not have two riders")

    def share(order):
        client = server.join(PLAYER)
        server.setup(f"tp {PLAYER} 8.5 -60 9.5", "summon oak_boat 8.5 -60 8.5 {Tags:[hull]}",
                     "summon chicken 8.5 -60 6.5 {Tags:[bird],NoAI:1b}")
        # Both bodies are known to the client before anyone gets in.
        known, deadline = {}, time.monotonic() + 60
        while not {species["oak_boat"], species["chicken"]} <= known.keys():
            if time.monotonic() > deadline:
                raise ProbeError("the client does not see the boat")
            known |= {params["type"]: params["entityId"] for kind, packet, params in client.rows()
                      if kind == "rx" and packet == "spawn_entity"}
        for one in order:
            if one == "click":
                client.send("use_entity", target=known[species["oak_boat"]], mouse=0, hand=0, sneaking=False)
                client.request(op="settle")
            else:
                server.setup(f"ride {PLAYER if one == 'player' else BIRD} mount {HULL}")
        names = {client.entity: "player", known[species["chicken"]]: "creature"}
        lists = [[names.get(rider, "other") for rider in params["passengers"]] for kind, packet, params in client.rows()
                 if kind == "rx" and packet == "set_passengers"]
        value = {"passengers": lists[-1] if lists else None, "before": seats()}
        client.quit()
        deadline = time.monotonic() + 30
        while not any("Test failed" in line for line in server.ask(f"execute if entity {HULL}")):
            if time.monotonic() > deadline:
                raise ProbeError("the boat stays without its player")
        client = server.join(PLAYER)
        value["after"] = seats()
        server.setup("?kill @e[type=!player]")
        client.quit()
        return value

    for case in context.data["cases"]:
        context.case(case["name"], lambda: share(case["order"]), case.get("requires", ()))
