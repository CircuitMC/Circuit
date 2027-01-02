# SPDX-License-Identifier: AGPL-3.0-only
"""What a client receives while new ground is generated around it, in order and with its time.

Every case starts on ground that nobody has seen, so the columns are not ready
when the player arrives. A row is [milliseconds since the case began, packet,
fields]. The times tell waiting from sending; only the order is a rule.
"""
import time

ORDER = ("login", "respawn", "position", "game_state_change", "spawn_position", "update_view_position", "map_chunk",
         "unload_chunk", "chunk_batch_start", "chunk_batch_finished", "level_chunk_with_light")
FIELDS = ("x", "y", "z", "chunkX", "chunkZ", "batchSize", "reason", "gameMode", "flags", "location")


def run(context):
    s = context.server
    begun = int(time.time() * 1000)
    origin = s.client_origin
    client = s.join("alice", want=ORDER, timed=True)
    read = 0

    def arrivals(since):
        # Done when nothing has come for fifteen seconds.
        nonlocal read
        size, still = -1, time.monotonic()
        while time.monotonic() - still < 15:
            time.sleep(.5)
            now = len(client.timeline(ORDER))
            if now != size:
                size, still = now, time.monotonic()
        rows = client.timeline(ORDER)
        fresh, read = rows[read:], len(rows)
        return [[at + origin - since, name, {k: v for k, v in fields.items() if k in FIELDS}]
                for at, way, name, fields in fresh if way == "rx"]

    def go(world, x, y, z):
        since = int(time.time() * 1000)
        s.setup(f"execute in minecraft:{world} run tp alice {x} {y} {z}")
        time.sleep(.3)
        step(x, y, z)
        return arrivals(since)

    def step(x, y, z):
        # A game client reports its place after every teleport. Within one
        # dimension the official server sends no column before that.
        client.send("position", x=x, y=y, z=z, flags={"onGround": False, "hasHorizontalCollision": False})

    context.case("first join", lambda: arrivals(begun))
    s.setup("gamemode creative alice")
    context.case("far teleport", lambda: go("overworld", 3000.5, 120, 3000.5))
    context.case("near teleport", lambda: go("overworld", 3040.5, 120, 3000.5))
    context.case("teleport to the nether", lambda: go("the_nether", 2000.5, 130, 2000.5))
    context.case("teleport to the end", lambda: go("the_end", 0.5, 120, 0.5))
    go("overworld", -4000.5, 200, -4000.5)
    frame = "execute in minecraft:overworld run fill "
    s.setup(frame + "-4003 199 -4001 -3999 204 -4001 obsidian", frame + "-4002 200 -4001 -4000 203 -4001 nether_portal[axis=x]")
    context.case("portal to the nether", lambda: go("overworld", -4000.5, 200, -4000.5))
