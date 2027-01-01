# SPDX-License-Identifier: AGPL-3.0-only
"""Use the cube of editor_block_cases at seed zero. Eight copies per depth and flag
distinguish rotation from retention. Compare connector positions, orientation and complete
records with the lapis and oak replacements. An unchanged root without dirt means no build,
distinct from a build that retained only its root.
"""
from probekit.views import BLOCK, CHAT, View, check, template, wire


def prepare(context):
    palette = [{"Name": "minecraft:dirt"}]
    blocks = []
    ends = {0: ("west_up", "t:in", "minecraft:empty", "minecraft:empty", "lapis_block"),
            2: ("east_up", "t:out", "t:in", "t:next", "oak_planks")}
    for y in range(3):
        for x in range(3):
            for z in range(3):
                block = {"pos": [x, y, z], "state": 0}
                if x in ends and y == 0 and z == 1:
                    facing, name, target, pool, final = ends[x]
                    block["state"] = len(palette)
                    palette.append({"Name": "minecraft:jigsaw", "Properties": {"orientation": facing}})
                    block["nbt"] = {"id": "minecraft:jigsaw", "name": name, "target": target, "pool": pool,
                                    "joint": "aligned", "final_state": "minecraft:" + final}
                blocks.append(block)
    context.server.pack("joints", {
        "structure:t/next.nbt": template(context.version, [3, 3, 3], palette, blocks),
        "worldgen/template_pool:t/next.json": {"fallback": "minecraft:empty", "elements": [
            {"weight": 1, "element": {"element_type": "minecraft:single_pool_element", "location": "t:next",
                                      "projection": "rigid", "processors": []}}]}})


def run(context):
    server, view = context.server, View(context)
    client = server.join("alice")
    server.setup("tick rate 100", "op alice", "gamemode creative alice", "tp alice 20.5 5 22.5", "setblock 20 4 22 stone")
    server.step(5)

    def build(depth, keep):
        server.setup("?fill 8 0 8 32 12 32 air", "setblock 20 4 22 stone",
                     'setblock 20 5 20 jigsaw[orientation=east_up]{name:"t:me",target:"t:in",pool:"t:next",'
                     'joint:"aligned",final_state:"minecraft:glass"}')
        server.step(2)
        client.rows()
        position = (20 << 38 | 20 << 12 | 5).to_bytes(8, "big")
        wire(client, "jigsaw_generate", position + bytes([depth, keep]))
        events, connectors = [], {(20, 5, 20)}
        for tick in range(5):
            if tick:
                server.step()
            rows = view.read(client, BLOCK | CHAT)
            events.append(rows)
            for packet, cells in rows:
                if packet in ("block_change", "multi_block_change"):
                    connectors.update((x, y, z) for x, y, z, state in cells if state.startswith("jigsaw"))
        return {"ticks": events, "records": check(server, *(f"data get block {x} {y} {z}" for x, y, z in sorted(connectors)))}

    for depth in (1, 2):
        for keep in (False, True):
            for i in range(8):
                context.case(f"depth {depth} keep {keep} copy {i}", lambda: build(depth, keep))
