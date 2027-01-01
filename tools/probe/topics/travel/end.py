# SPDX-License-Identifier: AGPL-3.0-only
"""A fresh identity per vehicle prevents a previous credits acknowledgement
from deciding the next trial. Keep the packets before sending the response
separate from those afterwards. A missing passenger with a surviving mount
is a dismount. Compare links, surface and return gateway in opposite directions
with and without a constructed island. Test exact links on both sides of
the 48-block border margin. Seed 1729, one of each fixed setup.
"""
import math

from probekit.scene import RIDING, body, data, load, packets, samples

END = "execute in minecraft:the_end"
SEEN = RIDING + ("game_event", "set_slot", "window_items", "update_health", "player_info")


def run(context):
    s = context.server
    s.setup("tick rate 100", "setworldspawn 8 -60 8", "fill 0 -61 0 16 -61 16 stone")
    load(s, "the_end", 80, -16, 127, 15)
    s.setup(f"{END} run fill 94 79 -6 106 79 6 obsidian", f"{END} run fill 94 80 -6 106 85 6 air")
    watcher = s.join("watcher")
    home = s.join("home")
    s.setup("gamemode spectator @a", f"{END} run tp watcher 103.5 81 3.5", "tp home 10.5 -59 8.5")
    s.step(5)

    def leave(kind):
        s.setup(f"?{END} run setblock 100 80 0 air", "?kill @e[tag=mount]")
        client = s.join(kind, want=("player_info",))
        s.setup(f"gamemode survival {kind}", f"{END} run tp {kind} 100.5 80 0.5 0 0",
                f"item replace entity {kind} hotbar.1 with diamond 3")
        s.step(6)
        if kind != "walker":
            s.setup(f"{END} run summon {kind} 100.5 80 0.5 {{Tags:[mount],NoAI:1b}}")
            if kind == "pig":
                if context.version.can("equipment_field"):
                    s.setup('data merge entity @e[tag=mount,limit=1] {equipment:{saddle:{id:"minecraft:saddle",count:1}}}')
                else:
                    s.setup("data merge entity @e[tag=mount,limit=1] {Saddle:1b}")
            s.setup(f"ride {kind} mount @e[tag=mount,limit=1]")
        s.step(2)

        def read(t):
            return {"rider": body(s, kind, "Pos Dimension Rotation Inventory PortalCooldown seenCredits", optional=True),
                    "mount": body(s, "@e[tag=mount,limit=1]", optional=True),
                    "views": [packets(context, c.rows(), SEEN) for c in (client, watcher, home)]}
        before = read(0)
        s.setup(f"{END} run setblock 100 80 0 end_portal")
        first = samples(s, 6, read)
        client.send("client_command", actionId="perform_respawn")
        client.request(op="settle")
        after = samples(s, 6, read)
        client.quit()
        return {"before": before, "exit": first, "reply": after}

    for kind in ("walker", "oak_boat", "minecart", "pig"):
        context.case(f"first exit {kind}", lambda: leave(kind))

    def gateway(sign):
        # Use a 4 by 4 column window at the projected exit. Record the
        # actual linked coordinates even when the search goes past the window.
        center = 1024 * sign
        load(s, "the_end", center-32, -32, center+31, 31)
        for y in range(0, 128, 8):
            s.setup(f"?{END} run fill {center-32} {y} -32 {center+31} {y+7} 31 air")
        if sign > 0:
            s.setup(f"{END} run fill 1008 55 -16 1040 60 16 end_stone")
        x = sign * 96
        load(s, "the_end", x, 0)
        s.setup(f"{END} run setblock {x} 90 0 end_gateway", f"{END} run tp watcher {x}.5 92 3.5")
        s.step(3)
        s.setup(f'{END} run summon item {x}.5 90 0.5 {{Tags:[token],Item:{{id:"minecraft:apple",count:1}}}}')

        def read(t):
            return [data(s.ask(f"{END} run data get block {x} 90 0")),
                    body(s, "@e[tag=token,limit=1]", optional=True), packets(context, watcher.rows(), RIDING)]
        result = samples(s, 8, read)
        exit_ = result[-1][1][0].get("exit_portal")
        other = None
        if exit_:
            a, b, c = exit_
            load(s, "the_end", a, c)
            other = data(s.ask(f"{END} run data get block {a} {b} {c}"), optional=True)
        pos = result[-1][1][1]["Pos"]
        surface = []
        if pos:
            a, b, c = map(math.floor, pos)
            surface = s.answers([f"{END} if block {a} {b-1} {c} {block}" for block in ("air", "end_stone", "bedrock")], asking=True)
        s.setup("?kill @e[tag=token]")
        return {"ticks": result, "return": other, "surface": surface}
    context.case("west cleared window", lambda: gateway(-1))
    context.case("east built island", lambda: gateway(1))

    def exact(x):
        s.setup("?kill @e[tag=token]", f"?{END} run setblock 64 90 0 air",
                f"{END} run setblock 64 90 0 end_gateway{{exit_portal:[I;{x},90,0],ExactTeleport:1b}}",
                f'{END} run summon item 64.5 90 0.5 {{Tags:[token],Item:{{id:"minecraft:apple",count:1}}}}')
        return samples(s, 5, lambda t: [body(s, "@e[tag=token,limit=1]", optional=True),
                                         data(s.ask(f"{END} run data get block 64 90 0"))])
    load(s, "the_end", 64, 0, 127, 15)
    s.setup("worldborder set 256", f"?{END} run fill 64 90 0 120 91 0 air")
    for x in (79, 80, 81, 120):
        context.case(f"exact exit x={x}", lambda: exact(x))
