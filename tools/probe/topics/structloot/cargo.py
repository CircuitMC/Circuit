# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 1729. Use igloo seed 5 for opened vehicles and eight independent
unseeded transfers per kind with sequence salts 11..18. If the spectator
or portal clears LootTable, it triggers generation. If the player break
advances the sequence without credit, distinguish attribution from filling.
Both viewers try to move cargo on the last and first ticks around removal.
"""
from probekit.containers import IGLOO, WATCH, occupied, prepare, sequences
from probekit.crossing import crossing, light
from probekit.scene import RIDING, body, check, data, load, packets, passed, samples, window
from probekit.stage import Stage

NETHER = "execute in minecraft:the_nether run "
KINDS = ("oak_chest_boat", "chest_minecart", "hopper_minecart")


def run(context):
    s = context.server
    s.setup("tick rate 100")
    load(s, "the_nether", -16, -16, 15, 15)
    s.setup("?" + NETHER + "fill -5 63 -6 6 71 6 air", NETHER + "fill -5 63 -6 6 63 6 stone")
    light(s, 0, 64, 0, "the_nether", 4)
    stage = Stage(context, "alice", "bob")
    a, b = stage.players.values()

    def state():
        return crossing(s, "cargo", "LootTable LootTableSeed Items")

    def new(kind, seed):
        stage.clear((1.5, .5), (2.5, .5))
        light(s, 0, -60, 4, size=4)
        s.setup("?kill @e[type=item]")
        tag = f'Tags:[cargo],LootTable:"{IGLOO}"' + (",LootTableSeed:5L" if seed else "")
        who = stage.summon(kind, 1.5, -60, 2.5, tag)
        s.step(2)
        return who

    def viewers(kind, portal):
        who = new(kind, True)
        target = stage.id(who)
        result = {"start": state()}
        slots = []

        def see():
            return {name: packets(context, rows, WATCH + RIDING) for name, rows in stage.read().items()}

        def try_open(c, name, close):
            sneak = kind == "oak_chest_boat"
            if sneak:
                c.sneak(True)
            c.send("use_entity", target=target, mouse=0, hand=0, sneaking=sneak)
            rows = c.rows()
            if name == "first":
                slots.extend(occupied(rows, 5 if kind == "hopper_minecart" else 27))
            win = window(rows)
            result[name] = [state(), packets(context, rows, WATCH), stage.events()]
            if win is not None and close:
                c.close(win)
            if sneak:
                c.sneak(False)
            c.request(op="settle")
            return win

        s.setup("gamemode spectator bob")
        try_open(b, "sealed spectator", True)
        wa = try_open(a, "first", False)
        try_open(b, "opened spectator", True)
        s.setup("gamemode survival bob")
        wb = try_open(b, "second", False)
        result["slots"] = slots[:4]
        for i, (c, win) in enumerate(((a, wa), (b, wb))):
            if win is not None:
                c.click(win, slots[i] if len(slots) > i else i, mode=1)
                c.request(op="settle")
        result["moved"] = [see(), state()]
        s.setup(f"tp {who} 1.5 -59.9 4.5" if portal else f"damage {who} 100 player_attack by alice")

        def observe(t):
            if t == 1:
                for i, (c, win) in enumerate(((a, wa), (b, wb)), 2):
                    if win is not None:
                        c.click(win, slots[i] if len(slots) > i else i, mode=1)
            return [see(), state(), body(s, "alice", "Inventory"), body(s, "bob", "Inventory")]
        result["gone"] = samples(s, 6, observe)
        for c, win in ((a, wa), (b, wb)):
            if win is not None:
                c.close(win)
        return result

    def sealed(kind, salt):
        s.setup(f"random reset {IGLOO} {salt} false false")
        who = new(kind, False)
        before = [state(), sequences(s, IGLOO)]
        s.setup(f"tp {who} 1.5 -59.9 4.5")
        trace = samples(s, 6, lambda t: state())
        s.setup(NETHER + "forceload remove all")
        s.step(400)
        away = passed(s.ask("execute in minecraft:the_nether if loaded 1 64 0"))
        load(s, "the_nether", -16, -16, 15, 15)
        s.step(4)
        returned = [state(), sequences(s, IGLOO)]
        s.setup("give alice cobblestone 2304", NETHER + "tp alice 1.5 64 -2.5")
        s.step(2)
        target = "@e[tag=cargo,distance=0..,limit=1]"
        hit = check(s.ask(NETHER + f"damage {target} 100 player_attack by alice"))
        s.step(2)
        items = [data([line]) for line in check(s.ask(NETHER + "execute as @e[type=item,distance=0..] run data get entity @s Item"))
                 if "entity data: " in line]
        after = [state(), items, body(s, "alice", "Inventory"), stage.events(), sequences(s, IGLOO)]
        s.setup("execute in minecraft:overworld run tp alice 1.5 -60 0.5")
        return {"start": before, "cross": trace, "loaded": away, "back": returned, "hit": hit, "broken": after}

    for kind in KINDS:
        for portal in (False, True):
            context.case(f"{kind} portal {portal}", lambda: viewers(kind, portal))
        context.case(f"{kind} sealed", lambda: [sealed(kind, salt) for salt in range(11, 19)])
