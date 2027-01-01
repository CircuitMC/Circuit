# SPDX-License-Identifier: AGPL-3.0-only
"""A warning with a changed spawn binds even on refusal. Compare the two occupied
bits to the sleeping player. Equal cutoffs through stone rule out a sight test.
At death the first position and charge count distinguish rejected landings from
paid returns. Close each chosen cell in turn to expose the next preference.
One fixed layout per obstruction, seed 1729. The bed head is just across x=16.
"""
import math

from probekit import ProbeError
from probekit.scene import RIDING, body, load, packets, passed

BED = ("setblock 15 -60 8 red_bed[part=foot,facing=east]", "?setblock 16 -60 8 red_bed[part=head,facing=east]")
SEEN = RIDING + ("action_bar", "system_chat", "block_change", "multi_block_change")
SLEEP = "Pos SleepingX sleeping_pos SleepTimer SpawnX SpawnY SpawnZ respawn"


def run(context):
    s = context.server
    s.setup("tick rate 100", "setworldspawn 0 -60 0")
    alice = s.join("alice")
    s.step(3)

    def observe():
        return packets(context, alice.rows(), SEEN)

    def bed():
        s.setup("?kill @e[type=zombie]", "?fill 9 -60 2 26 -53 14 air", "?fill 9 -61 2 26 -61 14 stone",
                "time set noon", "spawnpoint alice 0 -60 0", "tp alice 15.5 -60 6.5 0 30", *BED)
        s.step(3)
        observe()

    def sleep(distance, dy=0, wall=False):
        bed()
        s.setup("time set midnight")
        if wall:
            s.setup("fill 18 -60 6 18 -56 10 stone")
        if dy:
            s.setup(f"fill 17 {-61 + dy} 7 19 {-61 + dy} 9 stone")
        if distance:
            s.setup(f"summon zombie {16.5 + distance} {-60 + dy} 8.5 {{NoAI:1b,PersistenceRequired:1b}}")
        s.step()
        before = body(s, "alice", SLEEP)
        observe()
        alice.use_on(15, -60, 8, face=2)
        reply = observe()
        s.step()
        bits = [passed(row) for row in s.answers([f"execute if block {x} -60 8 red_bed[occupied=true]"
                                                   for x in (15, 16)], asking=True)]
        result = {"before": before, "after": body(s, "alice", SLEEP), "occupied": bits, "seen": reply + observe()}
        s.setup("time set noon", "setblock 15 -60 8 air")
        s.step(2)
        return result

    for dx in (0, 4, 7, 8, 8.5, 9, 10):
        context.case(f"zombie {dx} east" if dx else "quiet night", lambda: sleep(dx))
    context.case("zombie behind stone", lambda: sleep(4, wall=True))
    for dy in (2, 3, 4, 5):
        context.case(f"zombie {dy} higher", lambda: sleep(2, dy))

    load(s, "the_nether", 0, 0, 31, 15)
    for anchor in (False, True):
        y, level = (100, "the_nether") if anchor else (-60, "overworld")
        prefix = f"execute in minecraft:{level} run "

        def bind():
            if anchor:
                s.setup(prefix + "fill 10 99 2 22 106 14 stone", prefix + "fill 10 100 2 22 105 14 air",
                        prefix + "setblock 16 100 8 respawn_anchor[charges=4]", prefix + "tp alice 16.5 100 6.5 0 30")
                s.step(3)
                observe()
                alice.use_on(16, y, 8, face=2)
            else:
                s.setup("execute in minecraft:overworld run tp alice 0.5 -60 0.5")
                bed()
                alice.use_on(15, y, 8, face=2)
            seen = observe()
            return {"spawn": body(s, "alice", SLEEP), "reply": seen}

        def return_to(material):
            result = {"bound": bind(), "returns": []}
            if material:
                height = y + (1 if material == "ceiling" else 0)
                block = "stone" if material in ("ceiling", "wall") else material
                top = y + 4 if material == "wall" else height
                s.setup(f"{prefix}fill 13 {height} 6 18 {top} 10 {block} replace air")
            for _ in range(1 if material else 4):
                observe()
                s.setup("kill alice")
                alice.rows()
                alice.send("client_command", actionId="perform_respawn")
                alice.request(op="settle")
                s.step(3)
                state = body(s, "alice", "Pos Dimension Health")
                if not state["Health"]:
                    raise ProbeError("player did not respawn")
                if anchor:
                    charges = s.answers([f"execute in minecraft:the_nether if block 16 100 8 respawn_anchor[charges={n}]"
                                         for n in range(5)], asking=True)
                    state["charges"] = [n for n, row in enumerate(charges) if passed(row)]
                result["returns"].append([state, observe()])
                x, h, z = map(math.floor, state["Pos"])
                if material or abs(x - 16) > 3 or abs(h - y) > 1 or (x in (15, 16) and z == 8):
                    break
                s.setup(f"{prefix}fill {x} {h} {z} {x} {h + 2} {z} stone")
            return result

        for material in ("", "stone_slab[type=bottom]", "stone_stairs[facing=north]", "lava", "ceiling", "wall", "water"):
            if anchor and material == "water":
                continue
            context.case(f"{'anchor' if anchor else 'bed'} {material or 'order'}", lambda: return_to(material))
