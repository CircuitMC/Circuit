# SPDX-License-Identifier: AGPL-3.0-only
"""Compare both counters, LastExecution and comparator output at each step after template
placement. An immediate pulse and activation on the next tick are distinct. Reopen between
placement and stepping to force eviction of both halves. Only infer a one-sided unload if
the loaded tests actually show it. A ticking head with no tail distinguishes chain loss.
"""
from probekit.views import check, template


def prepare(context):
    palette, blocks = [], []
    for i, (name, holder) in enumerate((("repeating_command_block", "head"), ("chain_command_block", "tail"))):
        palette.append({"Name": "minecraft:" + name, "Properties": {"conditional": "true" if i else "false", "facing": "east"}})
        blocks.append({"pos": [i, 0, 0], "state": i, "nbt": {"id": "minecraft:command_block", "auto": True,
                       "powered": False, "TrackOutput": True, "Command": f"scoreboard players add {holder} lab 1"}})
    context.server.pack("pair", {"structure:lab/pair.nbt": template(context.version, [2, 1, 1], palette, blocks)})


def run(context):
    server = context.server
    server.setup("tick rate 100", "scoreboard objectives add lab dummy")

    def state():
        return check(server, "time query gametime", "execute if loaded 15 -60 0", "execute if loaded 16 -60 0",
                     "scoreboard players get head lab", "scoreboard players get tail lab",
                     *(f"data get block {x} -60 {z}" for x in (15, 16) for z in (0, 1)))

    def place(mode):
        server.setup("?fill 15 -60 0 16 -60 1 air", "scoreboard players set head lab 0", "scoreboard players set tail lab 0",
                     "setblock 15 -60 1 comparator[facing=north]", "setblock 16 -60 1 comparator[facing=north]")
        server.step(4)
        server.setup("place template lab:pair 15 -60 0")
        result = [state()]
        if mode != "loaded":
            server.setup("forceload remove 16 0")
            if mode == "restart":
                server.stop()
                server.start()
                server.freeze()
                server.setup("tick rate 100")
            result.append(state())
        for tick in range(10):
            if tick == 4 and mode != "loaded":
                server.load(16, 0, 16, 0)
            server.step()
            result.append(state())
        return result

    for mode in ("loaded", "ticket removed", "restart"):
        context.case(mode, lambda: place(mode))
