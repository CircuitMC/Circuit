# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 42, eight shots per source and setting. Change one rule at a time from no decay.

Compare identical craters before counting drops. Intact blocks indicate griefing protection,
fewer stacks per broken block identify the decay rule. Sticks without chest drops separate
container scatter from loot. Watch the central nine floor cells for ignition and compare the
wider packet footprint with later spread. Only the dimension of the shot counts.
A bed or anchor still there after use is a missed explosion, never evidence of immunity.
"""
from probekit import ProbeError, encounter

BASE = dict(tile_drops=True, mob_decay=False, block_decay=False, mob_griefing=True, fire_tick=True)


def prepare(context):
    checks = {}
    for dimension in ("overworld", "the_nether"):
        for key, at in (("stone", "7 64 8 stone"), ("wool", "9 64 8 white_wool"), ("chest", "8 64 7 chest"),
                        ("bed", "8 64 8 red_bed"), ("anchor", "8 64 8 respawn_anchor")):
            checks[f"{dimension}_{key}"] = f"in {dimension} if block {at}"
        for x in range(7, 10):
            for z in range(7, 10):
                checks[f"{dimension}_fire_{x}_{z}"] = f"in {dimension} if block {x} 64 {z} fire"
    encounter.prepare(context, "item creeper fireball", checks=checks)


def run(context):
    watch = encounter.Watch(context)
    server, alice = context.server, watch.players["alice"]
    server.setup("effect give alice resistance infinite 4 true", "effect give alice fire_resistance infinite 0 true",
                 "time set midnight", "execute in the_nether run forceload add 0 0 15 15")
    encounter.loaded(server, "the_nether", 0, 0, 15, 15)
    server.step(80)

    def one(kind, dimension):
        def place(command):
            return f"?execute in {dimension} run {command}"

        server.setup(place("fill 0 64 0 15 71 15 air"), place("fill 0 63 0 15 63 15 obsidian"),
                     "?kill @e[type=!player]", "?clear alice", place("tp alice 8.5 64 11.5 180 25"),
                     place("setblock 7 64 8 stone"), place("setblock 9 64 8 white_wool"),
                     place('setblock 8 64 7 chest{Items:[{Slot:0b,id:"minecraft:stick",count:13}]}'))
        if kind == "bed":
            server.setup(place("setblock 8 64 9 red_bed[part=foot,facing=north]"),
                         place("setblock 8 64 8 red_bed[part=head,facing=north]"))
        if kind == "anchor":
            server.setup(place("setblock 8 64 8 respawn_anchor[charges=1]"))
        server.step(2)
        watch.discard()
        if kind in ("bed", "anchor"):
            alice.use_on(8, 64, 9 if kind == "bed" else 8, cursor=(.5, 1., .5))
        elif kind == "creeper":
            server.setup("summon creeper 8.5 64 8.5 {ignited:1b,Fuse:1s,NoAI:1b}")
        else:
            server.setup("summon fireball 8.5 64.5 8.5 {Motion:[0d,-1d,0d],ExplosionPower:3b}")
        result = watch.take(24)
        events = result["views"]["alice"]["events"]
        if not any("explosion" in row[1] for row in events):
            raise ProbeError(f"no {kind} explosion packet")
        return result

    for kind in ("creeper", "fireball", "anchor", "bed"):
        dimension = "the_nether" if kind == "bed" else "overworld"
        if kind == "bed":
            server.setup("?execute in the_nether run fill 0 64 0 15 71 15 air")
            encounter.travel(watch, "alice", dimension, "8.5 64 11.5")
        for rule in ("baseline", *BASE):
            server.rules(**(BASE if rule == "baseline" else BASE | {rule: not BASE[rule]}))
            for n in range(8):
                context.case(f"{kind} {rule} {n + 1}", lambda: one(kind, dimension))
