# SPDX-License-Identifier: AGPL-3.0-only
"""Which bodies a portal takes, alone and in company. Each is summoned with a little motion inside the
portal and followed for the turns after: level, place, motion, heading, cooldown, age and who rides whom.
The rider keeps its seat when `seats` names it after the trip. A body that stays is as telling as one that
goes. The same company meets a Nether portal, an End portal from both sides and a gateway with
an exact exit, so a difference between them belongs to the portal. The chunk of every exit is loaded.
Seed 1729, one trial each.
"""
from probekit.gates import frame
from probekit.scene import body, load, passed, samples

LEVELS = ("overworld", "the_nether", "the_end")
PARTS = "Pos Motion Rotation PortalCooldown Age Fire FallDistance fall_distance"
# One traveller, or a carrier with its riders. The tags name the seats.
COMPANY = {
    "item": ("item", 'Item:{id:"minecraft:coal",count:3},Age:40s'), "orb": ("experience_orb", "Value:7"),
    "tnt": ("tnt", "fuse:200s"), "arrow": ("arrow", ""), "snowball": ("snowball", ""), "wind charge": ("wind_charge", ""),
    "boat": ("oak_boat", ""), "minecart": ("minecart", ""), "chest minecart": ("chest_minecart", 'Items:[{Slot:0b,id:"minecraft:coal",count:3}]'),
    "armor stand": ("armor_stand", ""), "marker": ("marker", ""), "display": ("item_display", ""),
    "pig": ("pig", "NoAI:1b"), "calf": ("cow", "NoAI:1b,Age:-500"), "villager": ("villager", "NoAI:1b"), "bat": ("bat", "NoAI:1b"),
    "ghast": ("ghast", "NoAI:1b"), "horse": ("horse", "NoAI:1b,Tame:1b"), "wither": ("wither", "NoAI:1b"), "warden": ("warden", "NoAI:1b"),
    "burning pig": ("pig", "NoAI:1b,Fire:100s"),
    "pig in a boat": ("oak_boat", "Passengers:[{id:pig,NoAI:1b,Tags:[seat]}]"),
    "pig in a minecart": ("minecart", "Passengers:[{id:pig,NoAI:1b,Tags:[seat]}]"),
    "two in a boat": ("oak_boat", "Passengers:[{id:pig,NoAI:1b,Tags:[seat]},{id:cow,NoAI:1b,Tags:[seat]}]"),
    "jockey": ("chicken", "NoAI:1b,Passengers:[{id:zombie,IsBaby:1b,NoAI:1b,Tags:[seat]}]"),
    "tower": ("pig", "NoAI:1b,Passengers:[{id:chicken,NoAI:1b,Tags:[seat],Passengers:[{id:rabbit,NoAI:1b,Tags:[seat]}]}]"),
    "item on a pig": ("pig", 'NoAI:1b,Passengers:[{id:item,Item:{id:"minecraft:coal",count:1},Tags:[seat]}]'),
    "wither on a pig": ("pig", "NoAI:1b,Passengers:[{id:wither,NoAI:1b,Tags:[seat]}]"),
}


def run(context):
    s = context.server
    s.setup("tick rate 100", "setworldspawn 20 -60 20", "fill 0 -61 0 31 -61 31 stone")
    load(s, "the_nether", -16, -16, 31, 31)
    load(s, "the_end", 80, -16, 143, 15)
    nether, end = (f"execute in minecraft:{level} run " for level in LEVELS[1:])
    s.setup(nether + "fill -6 99 -6 16 99 16 stone", *(f"?{nether}fill -6 {y} -6 16 {y + 5} 16 air" for y in (100, 106)),
            end + "fill 94 79 -6 132 79 6 obsidian", "?" + end + "fill 94 80 -6 132 86 6 air",
            # The platform of arrivals replaces itself. Walls keep nothing in.
            end + "setblock 104 80 0 end_portal", "setblock 24 -60 4 end_portal",
            end + "setblock 110 81 0 end_gateway{exit_portal:[I;125,80,0],ExactTeleport:1b}")
    frame(s, 8, -60, 8)
    frame(s, 1, 100, 1, "z", "the_nether")
    s.step(3)
    gates = {"nether": ("overworld", (9.0, -59.6, 8.5)), "out of the nether": ("the_nether", (1.5, 100.4, 2.0)),
             "end": ("overworld", (24.5, -59.8, 4.5)), "out of the end": ("the_end", (104.5, 80.2, .5)),
             "gateway": ("the_end", (110.5, 81.2, .5))}

    def everyone(t):
        present = s.answers([f"execute in minecraft:{level} if entity @e[tag={tag},distance=0..]"
                             for level in LEVELS for tag in ("carrier", "seat")], asking=True)
        found = {}
        for (level, tag), row in zip(((level, tag) for level in LEVELS for tag in ("carrier", "seat")), present):
            if passed(row):
                found[f"{tag} in {level}"] = body(s, f"@e[tag={tag},limit=1,distance=0..]", PARTS, optional=True, level=level)
        seated = s.answers([f"execute as @e[tag={tag}] on vehicle if entity @s[tag={on}]" for tag, on in (("seat", "carrier"), ("seat", "seat"))],
                           asking=True)
        found["seats"] = [any(line.startswith("Test passed") for line in row) for row in seated]
        return found

    def trip(gate, kind, extra):
        level, (x, y, z) = gates[gate]
        s.setup("?kill @e[type=!player]")
        s.step(45)  # a gateway rests, and dead bodies leave
        parts = ",".join(part for part in ("Tags:[carrier],Motion:[0.01d,0.02d,0.03d],Rotation:[33f,10f]", extra) if part)
        s.setup(f"execute in minecraft:{level} run summon {kind} {x} {y} {z} {{{parts}}}")
        return samples(s, 6, everyone)

    for name, (kind, extra) in COMPANY.items():
        for gate in gates:
            context.case(f"{name} by {gate}", lambda: trip(gate, kind, extra))

    def leashed(gate, far):
        level, (x, y, z) = gates[gate]
        s.setup("?kill @e[type=!player]")
        s.step(45)
        run = f"execute in minecraft:{level} run "
        there = f"{x + 3} {y} {z + 3}"
        s.setup(run + f"summon cow {there} {{NoAI:1b,NoGravity:1b,Tags:[seat]}}")
        uuid = s.ask("data get entity @e[tag=seat,limit=1] UUID")[0].partition("data: ")[2]
        pig = "{NoAI:1b,NoGravity:1b,Tags:[carrier],leash:{UUID:" + uuid + "}}"
        s.setup(run + f"summon pig {there} {pig}")
        s.step(2)
        s.setup(run + f"tp @e[tag={'seat' if far else 'carrier'}] {x} {y} {z}")
        return samples(s, 6, lambda t: [everyone(t), s.ask("data get entity @e[tag=carrier,limit=1] leash"),
                                        s.ask('execute if entity @e[type=item,nbt={Item:{id:"minecraft:lead"}}]')])
    for gate in gates:
        context.case(f"led pig by {gate}", lambda: leashed(gate, False))
        context.case(f"leader by {gate}", lambda: leashed(gate, True))
