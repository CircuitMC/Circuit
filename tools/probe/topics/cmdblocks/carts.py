# SPDX-License-Identifier: AGPL-3.0-only
"""The named cart can only increment its own score if it is the source. Compare its
first execution and spacing with a load gap after step three. Check loaded state before
calling the gap an unload. Chest-first and command-first at 0 and 26 distinguish priority,
insertion order, clipping and a stale comparator after one cart leaves.
"""
from probekit.scene import check

CART = "@e[type=command_block_minecart,limit=1]"
CHEST = "@e[type=chest_minecart,limit=1]"


def run(context):
    server, version = context.server, context.version
    server.setup("tick rate 100", "scoreboard objectives add calls dummy")

    def activation(gap):
        server.setup("?kill @e[type=command_block_minecart]", "?setblock 1024 -60 0 air", "?setblock 1024 -61 0 redstone_block",
                     "setblock 1024 -60 0 activator_rail[shape=east_west]",
                     'summon command_block_minecart 1024.5 -59.9375 0.5 {CustomName:' + version.text("Clock") +
                     ',TrackOutput:1b,Command:"execute if entity @s[type=command_block_minecart] run scoreboard players add @s calls 1"}')
        result = []
        for tick in range(16):
            if tick:
                server.step()
            result.append(check(server, "time query gametime", "execute if loaded 1024 -60 0",
                                f"scoreboard players get {CART} calls", f"data get entity {CART}"))
            if gap and tick == 3:
                server.setup("forceload remove 1024 0")
                for _ in range(400):
                    server.step()
                    state = check(server, "execute if loaded 1024 -60 0", f"scoreboard players get {CART} calls")
                    result.append(state)
                    if "Test failed" in state["execute if loaded 1024 -60 0"]:
                        break
                server.load(1024, 0, 1024, 0)
        server.setup("?kill @e[type=command_block_minecart]")
        return result

    for gap in (False, True):
        context.case("after unload" if gap else "continuous", lambda: activation(gap))

    def detector(success, chest_first, remove):
        server.setup("?kill @e[type=command_block_minecart]", "?kill @e[type=chest_minecart]", "?kill @e[type=item]",
                     "?fill 1024 -60 0 1024 -60 1 air", "?setblock 1024 -61 0 stone",
                     "setblock 1024 -60 0 detector_rail[shape=east_west]", "setblock 1024 -60 1 comparator[facing=north]")
        items = ",".join(f'{{Slot:{i}b,id:"minecraft:stone",count:64}}' for i in range(27))
        carts = [f"summon command_block_minecart 1024.5 -59.9375 0.5 {{SuccessCount:{success}}}",
                 f"summon chest_minecart 1024.5 -59.9375 0.5 {{Items:[{items}]}}"]
        result = []
        for cmd in [*(reversed(carts) if chest_first else carts), f"kill {remove}"]:
            server.setup(cmd)
            for _ in range(24):
                server.step()
                result.append(check(server, "data get block 1024 -60 1 OutputSignal",
                                    "execute if block 1024 -60 0 detector_rail[powered=true]",
                                    f"data get entity {CART} SuccessCount", f"data get entity {CART} Pos",
                                    f"data get entity {CHEST} Pos"))
        return result

    for count in (0, 26):
        for first in (False, True):
            for remove in (CART, CHEST):
                context.case(f"count {count} chest first {first} remove {remove}", lambda: detector(count, first, remove))
