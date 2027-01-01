# SPDX-License-Identifier: AGPL-3.0-only
"""A planted crop lost only after an update needs a survival check separate from placement.
Unchanged hand vs consumption without growth separates refusal from a failed growth attempt.
Compare drop counts and the next named table draw against the untouched salt. A Fortune
difference only on direct breaks means the support break must not pass on the tool.
Count the dropped support separately. World seed 173, sixteen meal clicks per scene.
Each age uses loot salts 0..7 (0..15 at maturity). No reseeding of the level stream.
"""
from topics.survival.scene import Scene, dig, enchanted, record_draw, sequence, test

FARM = "farmland[moisture=7]"
CROPS = {"wheat": (7, FARM), "carrots": (7, FARM), "potatoes": (7, FARM), "beetroots": (3, FARM),
         "torchflower_crop": (1, FARM), "pitcher_crop": (4, FARM), "melon_stem": (7, FARM),
         "pumpkin_stem": (7, FARM), "sweet_berry_bush": (3, "dirt"), "nether_wart": (3, "soul_sand"),
         "cocoa": (2, "jungle_log")}


def run(context):
    s = Scene(context, witness=False, rate=500)

    def plant(item, crop, light):
        s.clear("fill 4 -60 4 12 -57 13 stone", "fill 5 -60 5 11 -58 12 air",
                f"setblock 8 -61 8 {FARM}", f"setblock 7 -60 8 light[level={light + 1}]")
        s.step(10)
        predicate = '{condition:"minecraft:location_check",predicate:{light:{light:' + str(light) + '}}}'
        measured = test(s.server.ask(f"execute positioned 8.5 -60 8.5 if predicate {predicate}"))
        s.hold(item + " 2")
        s.flush()
        s.alice.use_on(8, -61, 8, cursor=(.5, 1, .5))
        placed = s.watch()
        before = s.check(f"block 8 -60 8 {crop}")
        s.setup("setblock 9 -60 8 stone")
        s.step()
        return {"light confirmed": measured, "placed": placed, "before update": before,
                "after update": s.check(f"block 8 -60 8 {crop}"), "left": s.data("entity alice Inventory"),
                "drops": s.items(), "updated": s.watch()}

    for item, crop in (("wheat_seeds", "wheat"), ("carrot", "carrots")):
        for light in (7, 8, 9):
            context.case(f"{item} at light {light}", lambda: plant(item, crop, light))

    def meal(wet, blocked):
        if wet:
            s.clear("?fillbiome 0 -64 0 15 -49 15 warm_ocean", "fill 4 -60 4 12 -58 12 glass",
                    "fill 5 -60 5 11 -58 11 water", "setblock 8 -60 8 stone")
            s.require("biome 8 -60 8 warm_ocean")
        else:
            s.clear("setblock 8 -61 8 grass_block", "setblock 8 -60 8 short_grass",
                    *(["setblock 8 -59 8 stone"] if blocked else []))
        s.hold("bone_meal 3")
        s.flush()
        s.alice.use_on(8, -60, 8, face=3, cursor=(.5, .5, 1))
        s.alice.request(op="settle")
        s.step()
        return {"updates": s.watch(), "left": s.data("entity alice Inventory")}

    for wet, blocked in ((False, False), (False, True), (True, False)):
        context.case("submerged side" if wet else f"grass obstructed {blocked}", lambda: [meal(wet, blocked) for _ in range(16)])

    s.clear("effect give alice haste infinite 255 true")
    s.alice.look(180, 25)
    plain = "diamond_axe"
    for crop, (last, ground) in CROPS.items():
        side = crop == "cocoa"
        base = (8, -60, 7) if side else (8, -61, 8)
        body = " ".join(map(str, base))
        for tool in (plain, enchanted(s.version, plain, "fortune", 3)):
            s.hold(tool)
            for age in range(last + 1):
                state = f"{crop}[age={age}{',facing=north' if side else ''}]"
                top = [f"?setblock 8 -59 8 pitcher_crop[age={age},half=upper]"] if crop == "pitcher_crop" and age >= 3 else []

                def one(salt, part):
                    s.setup("?fill 8 -61 7 8 -59 8 air", f"setblock {body} {ground}", f"setblock 8 -60 8 {state}",
                            *top, "?kill @e[type=item]", sequence(crop, salt), record_draw(crop))
                    s.require(f"block 8 -60 8 {state}")
                    untouched = s.data("storage lab:draw next")
                    s.setup(sequence(crop, salt))
                    if top:
                        s.require(f"block 8 -59 8 pitcher_crop[age={age},half=upper]")
                    pos = base if part == "support" else (8, -59 if part == "upper" else -60, 8)
                    s.alice.batch(dig(s.alice, 0, *pos), dig(s.alice, 2, *pos))
                    s.alice.request(op="settle")
                    s.step()
                    s.setup(record_draw(crop))
                    return {"air": s.blocks("8 -60 8 air", f"{body} air", "8 -59 8 air"), "items": s.items(),
                            "draws": [untouched, s.data("storage lab:draw next")]}

                for part in ("direct", "support", "upper") if top else ("direct", "support"):
                    label = f"{state} {part} {'plain' if tool == plain else 'fortune'}"
                    context.case(label, lambda: [one(i, part) for i in range(16 if age == last else 8)])
                s.flush()
