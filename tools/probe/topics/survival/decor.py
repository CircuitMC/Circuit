# SPDX-License-Identifier: AGPL-3.0-only
"""Compare the stored profile with Bob's live update, chunk data after a verified
unload and chunk data on dimension return. Missing data on just one path isolates
that writer. Compare each listener's block action and custom sound after use,
strike and power with the bare instrument. A missing sound and a fallback harp
are distinct outcomes. One of each setup, seed 173, synthetic texture property.

On a cross at x=15 with room for either two-wide or two-high art, count variants
and attachment positions across 48 placements. Both shapes imply a tie to sample.
Only small variants would argue against a largest-fit rule. Compare eight explicit
kebabs per supported notation. Any other variant means that notation did not force
the choice. Watch for immediate vs delayed detachment, drops and retained components.
"""
from base64 import b64encode

from probekit import ProbeError
from probekit.client import simple
from topics.survival.scene import Scene, changes, dig, travel

SKIN = '{"textures":{"SKIN":{"url":"http://textures.minecraft.net/texture/' + 'a' * 64 + '"}}}'
HEAD = ('player_head[profile={name:"Scene",id:[I;1,2,3,4],properties:[{name:"textures",value:"'
        + b64encode(SKIN.encode()).decode() + '"}]},note_block_sound="minecraft:block.bell.use"]')
CHUNK = ("map_chunk", "level_chunk_with_light")
UPDATE = ("tile_entity_data", "block_entity_data")


def head_packets(rows):
    result = []
    for way, packet, params in rows:
        if way != "rx":
            continue
        if packet in CHUNK and params["x"] == params["z"] == 0:
            result.append([packet, simple(params["blockEntities"])])
        if packet in UPDATE:
            result.append([packet, simple(params)])
    return result


def run(context):
    s = Scene(context, chunks=True)

    def notes(custom):
        s.clear("setblock 8 -60 8 note_block")
        if custom:
            s.hold(HEAD)
            s.alice.sneak(True)
            s.alice.use_on(8, -60, 8, cursor=(.5, 1, .5))
            s.alice.sneak(False)
            s.alice.request(op="settle")
            s.require("block 8 -59 8 player_head")
        s.flush()
        result = {}
        for action in ("use", "strike", "power"):
            if action == "use":
                s.alice.use_on(8, -60, 8, face=3, cursor=(.5, .5, 1))
            elif action == "strike":
                s.alice.batch(dig(s.alice, 0), dig(s.alice, 1))
            else:
                s.setup("setblock 7 -60 8 redstone_block")
            s.alice.request(op="settle")
            result[action] = [s.watch()]
            for _ in range(3):
                s.step()
                result[action].append(s.watch())
        return result

    for custom in (False, True):
        context.case(f"custom sound {custom}", lambda: notes(custom))

    def chunk():
        packets = []
        for _ in range(15):
            s.step(4)
            packets.extend(head_packets(s.bob.rows()))
            if any(packet in CHUNK for packet, _ in packets):
                return packets + head_packets(s.bob.rows())
        raise ProbeError("Bob never saw chunk 0 0")

    def display(wall):
        s.clear("setblock 8 -59 7 stone" if wall else "setblock 8 -60 8 stone")
        s.hold(HEAD)
        s.flush()
        if wall:
            s.alice.use_on(8, -59, 7, face=3, cursor=(.5, .5, 1))
        else:
            s.alice.use_on(8, -60, 8, cursor=(.5, 1, .5))
        s.alice.request(op="settle")
        s.step(3)
        s.require("block 8 -59 8 " + ("player_wall_head" if wall else "player_head"))
        out = {"placed": s.data("block 8 -59 8"), "live": head_packets(s.bob.rows())}
        s.server.load(1600, 1600, 1615, 1615)
        s.setup("forceload remove -16 -16 31 31", "tp @a 1600.5 -60 1600.5")
        for player in s.players:
            player.look(0, 0)
        for _ in range(50):
            s.step(4)
            if not s.check("loaded 8 -60 8"):
                break
        else:
            raise ProbeError("head chunk still loaded")
        s.flush()
        s.server.load(-16, -16, 31, 31)
        s.setup("tp alice 8.5 -60 11.5", "tp bob 8.5 -57 14.5")
        s.bob.look(180, 20)
        out.update(reloaded=chunk(), stored=s.data("block 8 -59 8"))
        travel(s, s.bob, "the_nether", "8.5 150 14.5")
        s.bob.rows()
        s.setup("execute in minecraft:overworld run tp bob 8.5 -57 14.5")
        # Keep any chunk delivered with the teleport itself.
        if s.version.can("player_loaded_packet"):
            s.bob.send("player_loaded")
        s.bob.look(180, 20)
        out["return"] = chunk()
        return out

    for wall in (False, True):
        context.case(f"head on {'wall' if wall else 'floor'}", lambda: display(wall))

    def paint(item, follow):
        s.clear("fill 14 -59 7 16 -59 7 stone", "fill 15 -60 7 15 -58 7 stone",
                "tp alice 15.5 -60 11.5 180 0")
        s.hold(item)
        s.flush()
        s.alice.use_on(15, -59, 7, face=3, cursor=(.5, .5, 1))
        s.alice.request(op="settle")
        s.step(2)
        out = {"placed": s.watch("entity_metadata"), "hand": s.data("entity alice Inventory")}
        if not s.check("entity @e[type=painting]"):
            return out
        art = s.data("entity @e[type=painting,limit=1]")
        out["painting"] = {key: val for key, val in art.items() if key not in ("UUID", "Motion", "Air", "Fire")}
        s.setup("setblock 15 -59 7 air")
        log = []
        for tick in range(106) if follow else (0, 105):
            if tick:
                s.step(1 if follow else tick)
            alive = s.check("entity @e[type=painting]")
            changes(log, tick, [alive, s.watch("entity_destroy")])
            if not alive:
                break
        return {**out, "removal": log, "drops": s.items()}

    items = ["painting", 'painting[entity_data={id:"minecraft:painting",variant:"minecraft:kebab"}]']
    if s.version.can("painting_variant_component"):
        items.append('painting[painting/variant="minecraft:kebab"]')
    for item in items:
        context.case(item, lambda: [paint(item, i == 0) for i in range(48 if item == "painting" else 8)])
