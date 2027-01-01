# SPDX-License-Identifier: AGPL-3.0-only
"""A constant facing means item defaults, a changing one maps the six look directions.
Compare auto and powered immediately and on the first two steps. A delayed change or
LastExecution without a command identifies an update independent of a command edit.
"""
from probekit.scene import BLOCK, CHAT, View, check

LOOK = {"south": (0, 0), "north": (180, 0), "east": (-90, 0), "west": (90, 0), "up": (0, -90), "down": (0, 90)}


def run(context):
    server, view = context.server, View(context)
    client = server.join("alice")
    server.setup("tick rate 100", "op alice", "gamemode creative alice", "tp alice 0.5 -60 2.5")
    server.step(4)

    def place(kind, look, power):
        server.setup("?fill 0 -60 0 1 -60 0 air", f"item replace entity alice weapon.mainhand with {kind}")
        if power:
            server.setup("setblock 1 -60 0 redstone_block")
        server.step(2)
        client.look(*LOOK[look])
        client.rows()
        client.use_on(0, -61, 0)
        result = []
        for tick in range(3):
            if tick:
                server.step()
            result.append({"packets": view.read(client, BLOCK | CHAT),
                           **check(server, "data get block 0 -60 0",
                                   *(f"execute if block 0 -60 0 {kind}[facing={face}]" for face in LOOK))})
        return result

    for kind in ("command_block", "repeating_command_block", "chain_command_block"):
        for look in LOOK:
            for power in (False, True):
                context.case(f"{kind} {look} power {power}", lambda: place(kind, look, power))
