# SPDX-License-Identifier: AGPL-3.0-only
"""At x=512 compare unloaded supports with the same removals while both sides tick.
A changed far cell on the first read vs a later wave distinguishes immediate neighbour
work from deferred checks. Recheck loaded status after every removal: a synchronous load
invalidates an assumption of isolation. Hook release time bounds the pending check.
For the second yard compare clock, tool and cracks, crafter input/output, replaced
ingredient and fuel, song position and time in hive before leaving and upon return.
A completed action before departure cannot prove persistence. The six extra ticks of
a longer countdown are a control for the last-tick hive. Seed 173, one course per
deterministic boundary. Random growth and natural spawns are off.
"""
from probekit import ProbeError
from topics.survival.scene import Scene, changes, dig


def run(context):
    s = Scene(context)
    server = s.server

    def scaffold():
        s.clear()
        s.hold('scaffolding[block_state={distance:"7"}]')
        s.flush()
        s.alice.use_on(8, -61, 8, cursor=(.5, 1, .5))
        s.alice.request(op="settle")
        log = []
        for tick in range(6):
            if tick:
                s.step()
            log.append([s.blocks("8 -60 8 scaffolding[distance=7]", "8 -60 8 scaffolding[distance=0]",
                                 "8 -60 8 air"), s.watch(), s.items()])
        return log
    context.case("supplied distance seven", scaffold)

    def unloaded(x):
        for tick in range(201):
            if not s.check(f"loaded {x} -60 8"):
                return tick
            s.step()
        raise ProbeError(f"column {x} never left")

    def line(away):
        server.load(480, 0, 527, 15)
        s.setup("?fill 482 -60 0 520 -54 15 air", "setblock 486 -60 1 stone", "setblock 515 -60 1 stone",
                "setblock 487 -60 1 tripwire_hook[facing=east]", "setblock 514 -60 1 tripwire_hook[facing=west]",
                "fill 488 -60 1 513 -60 1 tripwire", "setblock 511 -60 4 jungle_log",
                "setblock 512 -60 4 cocoa[facing=west,age=2]", "setblock 511 -60 6 stone",
                "setblock 512 -60 6 vine[west=true]", "setblock 511 -60 8 oak_log",
                "fill 512 -60 8 517 -60 8 oak_leaves[distance=7,persistent=false]",
                "setblock 511 -60 11 scaffolding", "setblock 511 -59 11 scaffolding",
                *(f"setblock {x} -59 11 scaffolding[distance={x - 511},bottom=true]" for x in range(512, 518)))
        s.step(25)
        s.setup('summon armor_stand 490.5 -60 1.5 {NoGravity:1b,Tags:["occupant"]}')
        s.step(3)
        s.require("block 487 -60 1 tripwire_hook[powered=true]")
        s.require("block 514 -60 1 tripwire_hook[powered=true]")
        s.require("block 512 -60 4 cocoa")
        s.require("block 512 -60 6 vine")
        s.require("block 512 -60 8 oak_leaves[distance=1]")
        s.require("block 517 -59 11 scaffolding")

        def state():
            checks = []
            for x in range(487, 515):
                name = "tripwire_hook" if x in (487, 514) else "tripwire"
                checks += [f"{x} -60 1 {name}[{key}=true]" for key in ("attached", "powered")]
            spans = [f"{x} {y} {block}" for x in range(512, 518)
                     for y, block in (("-60 8", "oak_leaves"), ("-59 11", "scaffolding"))]
            return {"attached, powered from west": s.blocks(*checks),
                    "cocoa, vine": s.blocks("512 -60 4 cocoa", "512 -60 6 vine"),
                    "leaves, scaffolding": s.blocks(*spans),
                    "distance seven": s.blocks(*(f"{cell}[distance=7]" for cell in spans)),
                    "drops": s.items()}

        out = {"before": state(), "loaded": [], "return": []}
        if away:
            s.setup("forceload remove 496 0 527 15")
            # Where loaded includes the border ring, move the remaining ticket one
            # column farther west. Never probe the far blocks themselves while away.
            for tick in range(41):
                if not s.check("loaded 512 -60 8"):
                    break
                s.step()
            else:
                server.load(464, 0, 479, 15)
                s.setup("forceload remove 480 0")
                tick = 41 + unloaded(512)
            out["left after"] = tick
            s.require("loaded 511 -60 8")
        s.setup("tp @e[tag=occupant] 490.5 -60 14.5")
        for z in (4, 6, 8, 11):
            out["loaded"].append(s.check("loaded 512 -60 8"))
            s.setup(f"setblock 511 -60 {z} air")
        out["loaded"].append(s.check("loaded 512 -60 8"))
        out["near"] = []
        for tick in range(12):
            if not away:
                changes(out["return"], tick - 12, state())
            s.step()
            out["near"].append([s.check("loaded 512 -60 8"), s.check("block 487 -60 1 tripwire_hook[powered=true]")])
        if away:
            server.load(496, 0, 527, 15)
        for tick in range(31):
            if tick:
                s.step()
            changes(out["return"], tick, state())
        s.setup("?kill @e[type=item]", "forceload remove 464 0 527 15")
        return out

    # Separate copies of the remote yard. Release the prior tickets before loading again.
    context.case("across the line loaded", lambda: line(False))
    context.case("across the line unloaded", lambda: line(True))

    def machines(away):
        s.clear("setblock 8 -60 8 stone", "setblock 9 -60 9 jukebox",
                "setblock 11 -60 8 crafter[orientation=east_up]{Items:[{Slot:0b,id:\"minecraft:oak_log\",count:1}]}",
                "setblock 12 -60 8 chest",
                'setblock 14 -60 8 brewing_stand{Fuel:3b,Items:[{Slot:0b,id:"minecraft:potion",count:1,'
                'components:{"minecraft:potion_contents":{potion:"minecraft:water"}}},{Slot:3b,id:"minecraft:nether_wart",count:1}]}')
        s.hold("music_disc_cat")
        s.alice.use_on(9, -60, 9, face=3, cursor=(.5, .5, 1))
        s.alice.request(op="settle")
        s.step(20)
        s.require("block 9 -60 9 jukebox[has_record=true]")
        brewing = s.data("block 14 -60 8")
        s.hold("wooden_pickaxe")
        if away:
            server.load(1600, 1600, 1615, 1615)
            s.setup("forceload remove -16 -16 31 31")
        s.setup("tick rate 20", "item replace block 14 -60 8 container.3 with sugar",
                "setblock 10 -60 8 redstone_block",
                *(f'setblock {x} -60 10 beehive[facing=south]{{bees:[{{entity_data:{{id:"minecraft:bee"}},'
                  f'min_ticks_in_hive:600,ticks_in_hive:{age}}}]}}' for x, age in ((12, 599), (14, 593))))

        def read():
            targets = ("11 -60 8", "12 -60 8", "14 -60 8", "9 -60 9", "12 -60 10", "14 -60 10")
            return {**{at: s.data(f"block {at}") for at in targets},
                    "bee": s.check("entity @e[type=bee]"), "air": s.check("block 8 -60 8 air"),
                    "tool": s.data("entity alice Inventory")}
        s.require("block 11 -60 8 crafter[triggered=true]")
        out = {"before ingredient replacement": brewing, "before": read(), "return": []}
        s.flush()
        s.alice.batch(dig(s.alice, 0), dig(s.alice, 2))
        s.alice.request(op="settle")
        cracks = ("block_break_animation", "block_destruction")
        if away:
            s.setup("tp @a 1600.5 -60 1600.5", "tp bob 1602.5 -60 1602.5")
            for player in s.players:
                player.look(0, 0)
            out["departure"] = s.watch(*cracks)
            s.setup("tick rate 200")
            # A block read could reload the very column being tested. Keep observing the
            # hand and cracks even while no block answer is available.
            out["away"] = []
            for tick in range(231):
                loaded = s.check("loaded 8 -60 8")
                if not loaded:
                    out.setdefault("left after", tick)
                air = s.check("block 8 -60 8 air") if loaded else None
                changes(out["away"], tick, [air, s.fields("entity alice", "Pos", "Inventory"), s.watch(*cracks)])
                if "left after" in out and tick >= out["left after"] + 30:
                    break
                s.step()
            else:
                raise ProbeError("machine column did not leave in time")
            s.require("loaded 1600 -60 1600")
            server.load(-16, -16, 31, 31)
            s.setup("tp alice 8.5 -60 11.5", "tp bob 8.5 -57 14.5")
            for player in s.players:
                player.look(180, 20)
        else:
            s.setup("tick rate 200")
        for tick in range(411):
            if tick:
                s.step()
            changes(out["return"], tick, [read(), s.watch(*cracks) if tick < 40 else None])
        return out
    for away in (False, True):
        context.case(f"active machines and mining leave {away}", lambda: machines(away))
