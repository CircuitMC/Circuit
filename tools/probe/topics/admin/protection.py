# SPDX-License-Identifier: AGPL-3.0-only
"""An accepted start followed by refusal on de-op needs a completion check. Moving spawn
without changing permission distinguishes cached from current geometry. A successful
control establishes editability. Bucket results on each side of the radius distinguish
strict and inclusive protection, dimension scope and creative or spectator exemptions.
"""
from probekit.views import BLOCK, BODY, CHAT, WINDOW, View, check, inventory, wire

KEEP = BLOCK | BODY | CHAT | WINDOW | {"open_sign_entity", "acknowledge_player_digging", "block_changed_ack"}


def run(context):
    server, view = context.server, View(context)
    alice, bob = server.join("alice"), server.join("bob")
    server.setup("tick rate 100", "op bob", "gamemode creative bob", "tp bob 0.5 -60 2.5")
    server.step(4)

    def read():
        return view.both((alice, bob), KEEP)

    def delayed(sign, change):
        server.setup("?deop alice", "gamemode survival alice", "?clear alice", "?kill @e[type=item]",
                     "tp alice 2.5 -60 2.5 180 40", "?setblock 2 -60 0 air",
                     "setworldspawn 30 -60 0" if change == "move" else "setworldspawn 0 -60 0")
        if change != "move":
            server.setup("op alice")
        if sign:
            server.setup("give alice oak_sign")
        else:
            server.setup("give alice stone_pickaxe", "setblock 2 -60 0 stone")
        server.step(3)
        read()

        def dig(status):
            alice.sequence += 1
            alice.send("block_dig", status=status, location={"x": 2, "y": -60, "z": 0}, face=1, sequence=alice.sequence)

        if sign:
            alice.use_on(2, -61, 0)
        else:
            dig(0)
        result = {"start": read()}
        server.step(2)
        if change == "move":
            server.setup("setworldspawn 0 -60 0")
        if change == "deop":
            server.setup("deop alice")
        server.step(20)
        result["before finish"] = read()
        if sign:
            pos = (2 << 38 | (-60 & 4095)).to_bytes(8, "big")
            wire(alice, "sign_update", pos + b"\x01\x04edit\x00\x00\x00")
        else:
            dig(2)
        result["finish"] = read()
        server.step(3)
        result["after"] = [read(), inventory(server, "alice"), check(server, "execute if block 2 -60 0 air",
                           "execute if block 2 -60 0 stone", "data get block 2 -60 0")]
        return result

    for action in ("break", "sign"):
        for change in ("control", "deop", "move"):
            context.case(f"{action} {change}", lambda: delayed(action == "sign", change))

    server.setup("?deop alice", "setworldspawn 0 -60 0")

    def bucket(level, mode, x, y):
        at = f"execute in {level} run "
        server.setup(f"gamemode {mode} alice", f"item replace entity alice weapon.mainhand with lava_bucket",
                     f"?{at}fill 4 {y} 0 6 {y} 0 air", f"{at}tp alice {x + .5} {y} 2.5 180 39")
        server.step(3)
        read()
        alice.use_on(x, y - 1, 0)
        alice.use(180, 39)
        result = [read()]
        server.step()
        return [*result, read(), check(server, at + f"execute if block {x} {y} 0 lava", "data get entity alice Inventory")]

    for level, y in (("overworld", -60), ("the_nether", 150)):
        server.setup("gamemode creative alice", f"execute in {level} run tp @a 5.5 {y} 2.5")
        server.step(10)
        server.setup(f"?execute in {level} run fill 3 {y - 1} 0 7 {y - 1} 4 stone",
                     f"execute in {level} run tp bob 3.5 {y} 1.5")
        for mode in ("survival", "creative", "spectator"):
            for x in (4, 5, 6):
                context.case(f"{level} {mode} x={x}", lambda: bucket(level, mode, x, y))
