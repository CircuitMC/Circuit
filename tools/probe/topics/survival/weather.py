# SPDX-License-Identifier: AGPL-3.0-only
"""Read the first lost fire, age changes, lost fuel and new fire separately.
A difference between the roof centre and its last cell implies a rain test beside
the flame. Compare jungle and plains at equal ages and fuels. In the snow yard,
compare centres with edges and melt with accumulation on each side of the light
threshold. A change only with a player nearby points to random tick range.
Seed 173, sixteen trials per fire combination, eight pools per light level. Each
uses the continuing world stream. Pool keys give the centre and nominal block light.
The centre and east edge have equal sources, with no lamp at all for level zero.
Use first changes, since new ice can expose a formerly interior cell. Snow is four
blocks west and ice four east. A quiet pool alone cannot establish a freezing rule.
"""
from probekit import ProbeError
from topics.survival.scene import Scene

FIRES = [(x, z, fuel, age, cover) for x, (fuel, cover) in
         zip(range(-32, 33, 8), ((fuel, cover) for fuel in ("stone", "oak_planks", "netherrack")
                                 for cover in ("open", "edge", "roof")))
         for age, z in ((0, -24), (7, -12), (15, 0), (0, 12), (7, 24), (15, 36))]
POOLS = [(x, z, level) for x, level in zip(range(-32, 33, 16), (0, 10, 11, 12, 14)) for z in range(-32, 39, 10)]


def prepare(context):
    clear, fire, snow = [], [], []
    for x in range(-40, 40, 20):
        for z in (-40, 0, 40):
            end = min(z + 39, 47)
            clear += [f"fill {x} -60 {z} {x + 19} -51 {end} air", f"fill {x} -61 {z} {x + 19} -61 {end} stone"]
    for x, z, fuel, age, cover in FIRES:
        if cover != "open":
            east = x if cover == "edge" else x + 2
            fire.append(f"fill {x - 2} -55 {z - 2} {east} -55 {z + 2} stone")
        fire += [f"setblock {x} -61 {z} {fuel}", f"setblock {x + 1} -61 {z} oak_planks",
                 f"setblock {x} -60 {z} fire[age={age}]"]
    for x, z, level in POOLS:
        # Source pool flush with the surface. Adjacent light is one brighter than the test cell.
        snow += [f"fill {x - 2} -61 {z - 2} {x + 2} -61 {z + 2} water", f"setblock {x + 4} -61 {z} ice"]
        if level:
            snow.extend(f"setblock {x + dx} -60 {z} light[level={level + 1}]" for dx in (0, 2, 4))
        for dz, layers in ((-3, 1), (0, 4), (3, 8)):
            snow.append(f"setblock {x - 4} -60 {z + dz} snow[layers={layers}]")
            if level:
                snow.append(f"setblock {x - 5} -60 {z + dz} light[level={level + 1}]")
    context.server.pack("lab", {
        "predicate:lab/rain.json": {"condition": "minecraft:weather_check", "raining": True},
        **{f"function:lab/{key}.mcfunction": "\n".join(commands) + "\n"
           for key, commands in (("clear", clear), ("fires", fire), ("snow", snow))}})


def run(context):
    s = Scene(context, witness=False)
    s.setup("tp alice 4.5 -60 5.5", "effect give alice resistance infinite 4 true", "weather rain")
    s.alice.look(0, 0)
    s.step(200)
    s.require('predicate lab:rain')

    def biome(name):
        s.setup(*(f"?fillbiome {x} -64 {z} {x + 39} -49 {z + 39} {name}"
                  for x in (-40, 0) for z in (-40, 0, 40)))
        s.require(f"biome 0 -60 0 {name}")

    def run_yard(kind, ticks):
        s.server.rules(random_tick_speed=0)
        s.setup("function lab:clear", "?kill @e[type=item]")
        s.step(55)
        s.flush()
        s.setup(f"function lab:{kind}")
        if kind == "fires":
            checks = [f"{x} -60 {z} fire[age={age}]" for x, z, _, age, _ in FIRES]
        else:
            checks = [cell for x, z, _ in POOLS for cell in (
                f"{x} -61 {z} water[level=0]", f"{x + 2} -61 {z} water[level=0]", f"{x + 4} -61 {z} ice",
                *(f"{x - 4} -60 {z + dz} snow[layers={n}]" for dz, n in ((-3, 1), (0, 4), (3, 8))))]
        for cell, present in zip(checks, s.blocks(*checks)):
            if not present:
                raise ProbeError(f"yard missing {cell}")
        s.server.rules(random_tick_speed=300 if kind == "snow" else 3)
        log = []
        for tick in range(ticks + 1):
            if tick:
                s.step()
            cells = [event[1:] for event in s.packets(s.alice.rows()) if event[0] == "block"]
            if cells:
                log.append([tick, cells])
        if not log or log[0][0] != 0:
            raise ProbeError(f"no initial {kind} packets")
        s.require('predicate lab:rain')
        return log

    for name in ("plains", "jungle"):
        def fires():
            biome(name)
            return {"fires": FIRES, "runs": [run_yard("fires", 120) for _ in range(8)]}
        context.case(f"rain in {name}", fires)

    def cold():
        biome("snowy_plains")
        s.server.rules(snow_height=8)
        return {"pools": POOLS, "ticks": run_yard("snow", 1600)}
    context.case("cold and light", cold)
