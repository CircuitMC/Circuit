# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 57. Search up to eight natural End cities for a loaded elytra frame. Record the
search origins and distances. A city without a visible frame is not a negative ship test.

Compare frame contents and identity, the item on the floor, inventory and nearby shulkers
before and after the hit and reload. A surviving empty frame differs from a despawn or a
second drop. Compare the two clients' tracking across the column boundary.
"""
from uuid import UUID

from probekit import ProbeError, encounter, nbt
from probekit.end import END


def prepare(context):
    encounter.prepare(context, "item_frame item shulker shulker_bullet")


def locate(server, x, z):
    # Use the stored result, avoiding localized chat and clickable coordinate text.
    server.setup("data modify storage watch:city ranges set value {}",
                 *(f"execute in the_end positioned {a} 80 {b} store result storage watch:city ranges.{key} int 1 "
                   "run locate structure minecraft:end_city" for key, a, b in
                   (("origin", x, z), ("east", x+96, z), ("south", x, z+96))))
    if server.kind == "official":
        server.setup("save-all flush")
        path = server.world / server.version.path("command_storage").format(namespace="watch")
        ranges = nbt.read(path)["data"]["contents"]["city"]["ranges"]
    else:
        ranges = encounter.data(server, "storage watch:city ranges")
    if len(ranges) != 3:
        raise ProbeError("missing End city search results")
    # Trilateration need only land inside simulation distance. If another city was
    # nearer from one of the offset origins the frame check below can reject the site.
    def delta(key):
        return round((ranges["origin"]**2 - ranges[key]**2 + 96**2) / 192)
    return (x + delta("east"), z + delta("south")), ranges


def run(context):
    watch = encounter.Watch(context)
    server = context.server
    server.setup("gamemode spectator alice", "gamemode spectator bob")
    origins = ((1600, 0), (0, 1600), (-1600, 0), (0, -1600), (1600, 1600), (-1600, 1600),
               (-1600, -1600), (1600, -1600))

    def ship():
        visits = []
        for origin in origins:
            (x, z), distances = locate(server, *origin)
            encounter.travel(watch, "alice", "the_end", f"{x+.5} 100 {z+.5}")
            encounter.travel(watch, "bob", "the_end", f"{x+16.5} 100 {z+.5}")
            encounter.loaded(server, "the_end", x-32, z-32, x+32, z+32)
            server.step(100)
            visit = watch.take(4)
            visits.append({"origin": origin, "distances": distances, "at": [x, z], "visit": visit})
            frame = next((f for f in visit["frames"][-1].get("item_frame", [])
                          if f.get("Item", {}).get("id") == "minecraft:elytra"), None)
            if frame:
                break
        if not frame:
            raise ProbeError("no framed elytra in the eight loaded city areas")
        x, y, z = frame["Pos"]
        # Choose the nearer side of the frame from its facing.
        dx, dz = {2: (0, -1), 3: (0, 1), 4: (-1, 0), 5: (1, 0)}.get(frame.get("Facing"), (0, 1))
        server.setup(END + f"tp alice {x+2*dx} {y-1} {z+2*dz}", END + f"tp bob {x+4*dx} {y} {z+4*dz}",
                     "gamemode survival alice", "?effect give alice resistance infinite 4 true")
        encounter.full(server, "alice")
        before = watch.take(8)
        identity = str(UUID(bytes=b"".join(n.to_bytes(4, "big", signed=True) for n in frame["UUID"])))
        target = next((v["entityId"] for part in (before, visit) for _, k, v, *_ in part["views"]["alice"]["events"]
                       if k == "spawn_entity" and v["objectUUID"] == identity), None)
        if target is None:
            raise ProbeError("frame not tracked by Alice")
        watch.players["alice"].send("use_entity", target=target, mouse=1, sneaking=False)
        hit = watch.take(18)
        saved = encounter.saved_entities(server, "item_frame", "item", "shulker", dimension="DIM1")
        watch.restart()
        return {"search": visits, "frame": frame, "before": before, "hit": hit, "saved": saved, "reload": watch.take(60)}

    context.case("framed elytra", ship)
