# SPDX-License-Identifier: AGPL-3.0-only
"""Start and send an early finish together. The first air sample or loss of stone bounds the delayed break.
Compare the witness's crack stages, the hand's damage component and the drops independently.
A continuing crack or a late break after interruption means the pending dig survived it.
Compare each wet course to air and ordinary water. A dry rate, air refill or lingering fire
isolates a missed fluid contact. Compare the helmet and fatigue pairs to separate the penalties.
A chest's contents can survive even when the block's own roll is suppressed.

One course per deterministic combination on seed 173. The next named draw is paired with
the untouched sequence at salt 5. It cannot measure unrelated level RNG. Players keep ticking
while frozen. The pack marks each running world tick before it runs, including the lead-in to
the dig. Packet group zero precedes the first marker. A block still present at the end gives
a lower bound only. The scripted player sends no client-side buoyancy or piston prediction.
"""
from probekit import ProbeError
from probekit.client import simple
from topics.survival.scene import Scene, changes, dig, enchanted, move, record_draw, sequence, travel, value

TARGET = "8 -60 8"
EYES = {"dry": "air", "water": "water", "seagrass": "tall_seagrass[half=upper]",
        "bubbles": "bubble_column", "slab": "stone_slab[type=top,waterlogged=true]",
        "stairs": "stone_stairs[half=top,facing=north,waterlogged=true]"}


def prepare(context):
    # Short records are read individually. The console can cut off the tail of a long list.
    log = "data modify storage lab:dig frames"
    context.server.pack("lab", {
        "function_tag:minecraft/tick.json": {"values": ["lab:tick"]},
        "function:lab/tick.mcfunction": "execute if score #run lab matches 1 run function lab:sample\n",
        "function:lab/sample.mcfunction": "\n".join([
            'tellraw @a "lab.tick"', f"{log} append value {{}}",
            "execute store result storage lab:dig frames[-1].time int 1 run time query gametime",
            f"execute if loaded {TARGET} store success storage lab:dig frames[-1].gone byte 1 if block {TARGET} air",
            f"execute if loaded {TARGET} store success storage lab:dig frames[-1].stone byte 1 if block {TARGET} stone",
            *(f"{log}[-1].{key} set from entity alice {key}"
              for key in ("Health", "Air", "Fire", "SelectedItem", "Pos", "OnGround", "Dimension"))]) + "\n"})


def run(context):
    s = Scene(context)
    server = s.server
    server.rules(natural_regeneration=False)
    s.setup("scoreboard objectives add lab dummy")

    def course(action, ticks):
        s.setup("tick rate 20", "?data modify storage lab:dig frames set value []", "scoreboard players set #run lab 1")
        s.flush()
        start = server.game_time()
        s.setup("tick unfreeze")
        try:
            action()
            server._reach(start + ticks, 45)
        finally:
            server.freeze()
            s.setup("tick rate 200")
        end = server.game_time()
        s.setup("scoreboard players set #run lab 0")
        result = {}
        for client in s.players:
            events, frame = [], 0
            for row in client.rows():
                way, packet, params = row
                if way == "rx" and packet == "system_chat" and "lab.tick" in str(simple(params["content"])):
                    frame += 1
                if way == "tx" and packet == "block_dig":
                    events.append([frame, packet, params["status"]])
                for event in s.packets([row], ("block_break_animation", "block_destruction", "entity_metadata",
                                              "update_health", "damage_event", "respawn", "position")):
                    events.append([frame, *event])
            result[client.name] = {"markers": frame, "events": events}
        frames, first_time = [], None
        for first in range(0, end - start, 64):
            replies = server.answers([f"data get storage lab:dig frames[{i}]"
                                      for i in range(first, min(end - start, first + 64))], asking=True)
            for i, reply in enumerate(replies, first):
                state = value(reply)
                time = state.pop("time")
                if first_time is None:
                    first_time = time
                if time != first_time + i:
                    raise ProbeError("gap in the mining clock")
                changes(frames, i + 1, state)
        if not frames or result["bob"]["markers"] != end - start:
            raise ProbeError("missing mining frames")
        return {"frames": frames, **result}

    def pool(kind):
        high = kind in ("slab", "stairs")
        if kind != "dry":
            # Leave the ray to the top of the stone unobstructed and allow the player's
            # back to extend beyond z=12 while standing clear of the stair's riser.
            s.setup("fill 7 -60 7 7 -58 13 glass", "fill 9 -60 7 9 -58 13 glass",
                    "fill 8 -60 7 8 -58 7 glass", "fill 8 -60 13 8 -58 13 glass",
                    "fill 8 -59 8 8 -58 12 water", "fill 8 -60 9 8 -60 12 water")
            if kind == "bubbles":
                s.setup("setblock 8 -61 11 soul_sand")
                s.step(24)
            elif kind == "seagrass":
                s.setup("setblock 8 -60 11 tall_seagrass[half=lower]", "?setblock 8 -59 11 tall_seagrass[half=upper]")
            elif high:
                s.setup("setblock 8 -60 11 stone_slab[type=bottom,waterlogged=true]", f"setblock 8 -58 11 {EYES[kind]}")
            s.require(f"block 8 {-58 if high else -59} 11 {EYES[kind]}")
        return -59.5 if high else -60.125 if kind == "bubbles" else -60

    def enter(y, z=11.81):
        s.setup(f"tp alice 8.5 {y} {z} 180 20")
        s.alice.request(op="settle")
        move(s.alice, 8.5, y, z)
        s.alice.request(op="settle")

    def mine(block, tool, ticks, water="dry", affinity=False, fatigue=False, mode="survival",
             interrupt=None, drops=True, full=False, torch=False):
        server.rules(tile_drops=drops)
        s.clear("effect give alice instant_health 1 9", f"?gamemode {mode} alice")
        if full:
            s.setup(*(f"item replace entity alice container.{i} with dirt 64" for i in range(1, 36)))
        s.hold(tool)
        if affinity:
            s.hold(enchanted(context.version, "iron_helmet", "aqua_affinity"), "armor.head")
        if fatigue:
            s.setup("effect give alice mining_fatigue infinite 0 true")
        if block == "bamboo":
            s.setup("setblock 8 -61 8 dirt")
        s.setup(f"setblock {TARGET} {block}")
        if torch:
            s.setup("setblock 8 -59 8 torch")
        s.step(3)
        if water != "dry":
            s.step(40)  # recover air from the preceding immersion
        enter(pool(water))
        s.require(f"block {TARGET} {block.split('{')[0]}")
        table = block.split("{")[0]
        tables = [table, "torch"] if torch else [table]

        def draws():
            result = {}
            for name in tables:
                s.setup(record_draw(name))
                result[name] = s.data("storage lab:draw next")
            return result

        resets = [sequence(name, 5) for name in tables]
        s.setup(*resets)
        untouched = draws()
        s.setup(*resets)

        def begin():
            s.alice.batch(dig(s.alice, 0), dig(s.alice, 2))
            if interrupt:
                s.alice.request(op="settle")
                s.setup(interrupt)

        out = course(begin, ticks)
        if interrupt == "kill alice":
            s.alice.send("client_command", actionId=0)
            s.alice.rows()
            if s.version.can("player_loaded_packet"):
                s.alice.send("player_loaded")
            s.step(5)
        if interrupt:
            travel(s, s.alice, "overworld", "8.5 -60 11.5")
            s.setup("?gamemode survival alice")
        out.update(target=s.blocks(f"{TARGET} air", f"{TARGET} {table}", f"{TARGET} water"),
                   inventory=s.data("entity alice Inventory"),
                   drops=s.items(), draws=[untouched, draws()])
        s.alice.batch(dig(s.alice, 1))
        s.alice.request(op="settle")
        return out

    for block, tool in (("stone", "iron_pickaxe"), ("oak_leaves", "shears"), ("bamboo", "iron_axe"),
                        ("cobweb", "shears")):
        for held in ("iron_sword", tool, "shield"):
            ticks = 430 if (block, held) == ("cobweb", "shield") else 165 if block == "stone" else 65
            context.case(f"{held} on {block}", lambda: mine(block, held, ticks))
        context.case(f"creative sword on {block}", lambda: mine(block, "iron_sword", 6, mode="creative"))
    for kind in ("dry", "water", "stairs", "seagrass", "bubbles"):
        for helmet in (False, True):
            for fatigue in (False, True):
                context.case(f"{kind} affinity {helmet} fatigue {fatigue}",
                             lambda: mine("stone", "diamond_pickaxe", 120 if fatigue else 45, kind, helmet, fatigue))

    chest = 'chest{Items:[{Slot:3b,id:"minecraft:apple",count:5}]}'
    for drops, full in ((True, False), (True, True), (False, False), (False, True)):
        for block, tool, torch in (("stone", "iron_pickaxe", False), ("stone", "iron_pickaxe", True),
                                   (chest, "iron_axe", False)):
            context.case(f"{block.split('{')[0]} torch {torch} drops {drops} full {full}",
                         lambda: mine(block, tool, 22, drops=drops, full=full, torch=torch))

    def burn(kind):
        s.setup("tick rate 20")
        s.clear("effect give alice instant_health 1 9", "setblock 6 -61 8 netherrack",
                "setblock 6 -60 8 fire", "tp alice 6.5 -60 8.5")
        floor = {"seagrass": "seagrass", "slab": "stone_slab[type=bottom,waterlogged=true]",
                 "bubbles": "bubble_column", "dry": "air"}.get(kind, "water")
        if kind == "bubbles":
            s.setup("setblock 8 -61 11 soul_sand")
        if kind != "dry":
            s.setup("fill 7 -60 10 9 -60 12 glass", f"setblock 8 -60 11 {floor}")
        s.step(25)
        s.require(f"block 8 -60 11 {floor}")
        before = s.fields("entity alice", "Fire", "Health", "Air")
        if before["Fire"] <= 0:
            raise ProbeError("player never caught fire")
        s.setup("?setblock 6 -60 8 air")
        feet_y = -59.5 if kind == "slab" else -60.125 if kind == "bubbles" else -60
        feet = course(lambda: enter(feet_y, 11.5), 10)
        s.setup("tp alice 6.5 -60 8.5", "?fill 7 -60 7 9 -58 13 air", "?setblock 8 -61 11 stone")
        eye_y = pool(kind)
        return {"burning": before, "feet": feet, "eyes": course(lambda: enter(eye_y), 30)}

    for kind in ("dry", "water", "slab", "seagrass", "bubbles"):
        context.case(f"burning into {kind}", lambda: burn(kind))
    for command in ("gamemode spectator alice", "execute in minecraft:the_nether run tp alice 8.5 150 8.5",
                    "kill alice"):
        context.case(f"early finish before {command}", lambda: mine("stone", "iron_pickaxe", 25, interrupt=command))
