# SPDX-License-Identifier: AGPL-3.0-only
"""`waits` measures a client that stops in the configuration, with and without answers to the
questions of the server. `samples` counts the seconds in which samples of the tick arrive after one
request. `attack KIND` names the reason of the disconnect, null when there is none. The sizes of a
click action are found by halving, each for another shape of the value.
"""
import time

from probekit import ProbeError
from probekit.bare import Bare, Packets, i32, text, unvar, varint

KINDS = ("item", "experience_orb", "arrow", "spectral_arrow", "trident", "snowball", "egg", "ender_pearl", "fireball",
         "small_fireball", "wind_charge", "shulker_bullet", "llama_spit", "firework_rocket", "eye_of_ender", "falling_block", "tnt",
         "area_effect_cloud", "evoker_fangs", "end_crystal", "armor_stand", "interaction", "block_display", "text_display", "oak_boat",
         "minecart", "cow")
NOISE = {"keep_alive", "registry_data", "update_tags"}


def run(context):
    server, version = context.server, context.version
    packets = Packets(context.reports)
    modern = version.can("dialogs")

    def waits(answering):
        client = Bare(server, packets, "early", join=False, answer=False)
        client.hello()
        if not client.wait(lambda: any(row[1] == "login_finished" for row in client.rows), 90):
            raise ProbeError("no login")
        client.state = "configuration"
        client.send("login_acknowledged", state="login")
        start, questions, seen = time.monotonic(), [], 0
        while not client.ended and time.monotonic() - start < 75:
            client.wait(lambda: len(client.rows) > seen, 1)
            for state, name, fields in client.rows[seen:]:
                if name == "keep_alive":
                    questions.append(round(time.monotonic() - start))
                    if answering:
                        client.send("keep_alive", fields)
            seen = len(client.rows)
        return {"questions": questions, "ended": client.ended, "seconds": round(time.monotonic() - start),
                "last": client.since(0, NOISE)[-1:]}

    for answering in (True, False):
        context.case(f"configuration {'with' if answering else 'without'} answers", lambda: waits(answering))

    def enter(name):
        client = Bare(server, packets, name)
        server.clients.append(client)
        server.ask(f"tp {name} 0.5 -60 0.5")
        client.fence()
        return client

    def samples():
        client = enter("alice")
        begin, start = len(client.rows), time.monotonic()
        client.send("debug_sample_subscription", b"\0")
        count = lambda: sum(row[1] == "debug_sample" for row in client.rows[begin:])
        seconds = []
        for _ in range(100):
            before = count()
            client.wait(lambda: False, 1)
            seconds.append(count() - before)
        last = max((n for n, value in enumerate(seconds) if value), default=-1)
        client.quit()
        return {"last second with samples": last, "samples": sum(seconds), "seconds": round(time.monotonic() - start)}

    context.case("samples", samples)
    server.setup("fill -2 -61 -2 14 -61 14 stone")
    client = enter("alice")

    def attack(kind):
        nonlocal client
        if client.ended:
            client = enter("alice")
        before = len(client.rows)
        server.ask(f"summon {kind} 1.5 -59.5 2.5 {{NoGravity:1b,Tags:[\"target\"],Time:5,fuse:1000,Duration:1000,Warmup:1000,Value:3,LifeTime:1000,"
                   "ShotAtAngle:1b,Item:{id:\"minecraft:stone\",count:1},PickupDelay:32767,BlockState:{Name:\"minecraft:stone\"}}")
        added = lambda: [unvar(row[2])[0] for row in client.rows[before:] if row[1] == "add_entity"]
        if not client.wait(added, 20):
            return "not seen"
        begin = len(client.rows)
        client.send("interact", varint(added()[0]) + varint(1) + b"\0")
        result = client.result(begin)
        reason = next((row[1].get("translate") for row in result["got"] if row[0] == "disconnect"), None)
        server.ask("kill @e[tag=target]")
        return {"end": result["end"], "reason": reason}

    for kind in KINDS:
        context.case(f"attack {kind}", lambda: attack(kind))

    if not modern:
        return

    def accepted(data):
        nonlocal client
        if client.ended:
            client = enter("alice")
        begin = len(client.rows)
        client.send("custom_click_action", text("lab:act") + varint(len(data)) + data)
        return not client.result(begin)["end"]

    def largest(shape, top):
        low, high = 0, top
        if not accepted(shape(0)):
            return None
        while high - low > 1:
            middle = (low + high) // 2
            if accepted(shape(middle)):
                low = middle
            else:
                high = middle
        return low

    size = lambda n: bytes([n >> 8, n & 255])
    shapes = {
        "byte array": (lambda n: b"\x07" + i32(n) + bytes(n), 70000),
        "long array": (lambda n: b"\x0c" + i32(n) + bytes(8 * n), 9000),
        "string": (lambda n: b"\x08" + size(n) + b"a" * n, 65535),
        "list of bytes": (lambda n: b"\x09\x01" + i32(n) + bytes(n), 70000),
        **{f"list of {kind}": ((lambda tag, width: lambda n: b"\x09" + bytes([tag]) + i32(n) + bytes(width * n))(tag, width), top)
           for kind, tag, width, top in (("shorts", 2, 2, 30000), ("ints", 3, 4, 15000), ("longs", 4, 8, 8000), ("floats", 5, 4, 15000),
                                         ("doubles", 6, 8, 8000), ("empty strings", 8, 2, 30000), ("empty lists", 9, 5, 12000))},
        "int array": (lambda n: b"\x0b" + i32(n) + bytes(4 * n), 17000),
        "list of empty compounds": (lambda n: b"\x09\x0a" + i32(n) + bytes(n), 70000),
        "compound of bytes": (lambda n: b"\x0a" + b"".join(b"\x01\0\4" + b"%04x" % k + b"\0" for k in range(n)) + b"\0", 13000),
        "nested lists": (lambda n: b"\x09" + (b"\x09" + i32(1)) * n + b"\0" + i32(0), 1000),
    }
    for name, (shape, top) in shapes.items():
        context.case(f"click action, {name}", lambda: largest(shape, top))
