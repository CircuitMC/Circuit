# SPDX-License-Identifier: AGPL-3.0-only
"""One pass per geometry and key sequence, with an observer. The client has no automatic gravity.

Compare Motion, health, air, corrections and observer events against the requested path.
An impulse only at the air interface needs a surface rule. Compare crouching in each
column. Snow contact, frost buildup, extinguishing and support may have separate boot
and sneak tests. For honey, an offset threshold in fall reset, velocity or slide sound
locates the side contact, while top damage isolates landing cushioning. A correction
invalidates later requested positions until they are accepted again.
"""
from probekit.survival import Trial, move, passed


def run(context):
    server = context.server
    trial = Trial(context, "alice", "watch", rate=30)
    alice = trial.players["alice"]
    fields = ("Pos", "Motion", "Air", "OnGround", "Fire", "TicksFrozen", "Health",
              context.version.name("player_field", "fall_distance"))
    server.setup("gamerule naturalRegeneration false", "gamerule doFireTick false")

    def ready(where, *setup):
        alice.sneak(False)
        server.setup("tp alice 6.5 -60 0.5", "?clear alice", "?fill -3 -61 -2 4 -46 5 air",
                     "fill -3 -61 -2 4 -61 5 stone", "effect give alice instant_health 1 9", *setup)
        server.step(90)
        server.setup(f"tp alice {where} 0 0")
        alice.rows()

    def follow(path):
        server.setup("tick unfreeze")
        try:
            return trial.course(path, fields, optional=("TicksFrozen",))
        finally:
            server.freeze()

    def column(base, covered, crouch):
        ready("0.5 -59 0.5", "fill -1 -60 -1 1 -54 3 glass", "fill 0 -60 0 0 -55 0 water",
              "fill 0 -60 1 0 -55 1 water", f"setblock 0 -61 1 {base}",
              *(("setblock 0 -54 1 air",) if not covered else ()))
        active = [passed(server.ask(f"execute if block 0 {y} 1 bubble_column")) for y in range(-60, -54)]
        alice.sneak(crouch)
        path = [[move(.5, -59, z)] for z in (.75, 1., 1.25, 1.5)]
        path += [[] for _ in range(10)]
        path += [[move(.5, -59 + i / 4, 1.5)] for i in range(1, 23)]
        return {"bubble cells": active, **follow(path + [[] for _ in range(8)])}

    for base in ("soul_sand", "magma_block"):
        for lid in (False, True):
            for sneak in (False, True):
                context.case(f"{base} covered {lid} crouching {sneak}", lambda: column(base, lid, sneak))

    def snow(boots, fall, crouch):
        ready("0.5 -51 1.5" if fall else "0.5 -57 0.5", "fill -1 -60 1 1 -58 3 powder_snow",
              "fill -1 -60 0 1 -58 0 stone", "setblock 0 -60 4 fire",
              *(("item replace entity alice armor.feet with leather_boots",) if boots else ()))
        alice.sneak(crouch)
        if fall:
            path = [[move(.5, y, 1.5, y == -57)] for y in (-51.5, -52.5, -54, -56, -57)]
        else:
            path = [[move(.5, -57, z, True)] for z in (.7, .9, 1.1, 1.3, 1.5)]
        path += [[move(.5, -57 - i / 4, 1.5, i == 12)] for i in range(1, 13)]
        path += [[move(.5, -60, z, True)] for z in (2, 2.5, 3, 3.5)]
        entry = follow(path + [[], []])
        # A rejected descent in boots must not prevent the ignition trial. Start on
        # bare ground and walk through the fire before entering from the side.
        server.setup("tp alice 0.5 -60 5.5 180 0")
        alice.rows()
        path = [[move(.5, -60, z, True)] for z in (5, 4.5)]
        path += [[] for _ in range(24)]
        path += [[move(.5, -60, z, True)] for z in (4, 3.5)]
        path += [[] for _ in range(165)]
        path += [[move(x, -60, 3.5, True)] for x in (1., 1.5, 2., 2.5, 3.)]
        return {"entry": entry, "fire and exit": follow(path + [[] for _ in range(8)])}

    for boots in (False, True):
        for fall in (False, True):
            for sneak in (False, True):
                context.case(f"boots {boots} fall {fall} crouch {sneak}", lambda: snow(boots, fall, sneak))

    def honey(x, speed, top):
        ready(f"{x} -48 0.5", f"fill 0 -60 0 0 {-57 if top else -48} 0 honey_block")
        end = -56.0625 if top else -60
        y, path = -48, []
        while y > end:
            y = max(end, y - speed)
            path.append([move(x, y, .5, y == end)])
        return follow(path + [[], []])

    for speed in (.2, .9):
        for x in (1.24, 1.29, 1.31, 1.4):
            context.case(f"honey side x {x} speed {speed}", lambda: honey(x, speed, False))
        context.case(f"honey top speed {speed}", lambda: honey(.5, speed, True))
