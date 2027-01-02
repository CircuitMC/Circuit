# SPDX-License-Identifier: AGPL-3.0-only
"""What a lit frame does to a body when `allow-nether` is off. Nobody leaves, but the attempt can
still set the cooldown. Every body stands in the frame, or falls or flies through it, for some
turns, and then outside for some more. A second copy waits at an unlit place with the same ground.
`again` puts it back while the cooldown still runs. Seed 1729.
"""
from probekit.crossing import light
from probekit.scene import body, packets, samples

KINDS = {
    "item": ("item", 'Item:{id:"minecraft:apple",count:1},NoGravity:1b'), "pig": ("pig", "NoAI:1b"), "zombie": ("zombie", "NoAI:1b"),
    "boat": ("oak_boat", ""), "minecart": ("minecart", ""), "orb": ("experience_orb", "Value:3s,NoGravity:1b"),
    "stand": ("armor_stand", ""), "tnt": ("tnt", "fuse:100s"), "pig in a boat": ("oak_boat", "Passengers:[{id:pig,NoAI:1b}]"),
    "snowball": ("snowball", "NoGravity:1b"), "fireball": ("small_fireball", ""), "pearl": ("ender_pearl", "NoGravity:1b"),
    "potion": ("splash_potion" , "NoGravity:1b"), "bullet": ("shulker_bullet", "NoGravity:1b"), "spit": ("llama_spit", "NoGravity:1b"),
    "arrow": ("arrow", "NoGravity:1b,pickup:0b"), "trident": ("trident", "NoGravity:1b"), "crystal": ("end_crystal", ""),
}


def run(context):
    s = context.server
    s.setup("tick rate 100", "fill 0 63 0 31 63 31 stone")
    light(s, 4, 64, 8)
    at = {"lit": 5.5, "open": 20.5}

    def one(name):
        kind, extra = KINDS[name]
        if kind == "splash_potion":
            kind = s.version.name("entity", "thrown_splash_potion").removeprefix("minecraft:")
        s.setup("?kill @e[type=!player]")
        for tag, x in at.items():
            s.setup(f"summon {kind} {x} 64.3 8.5 {{Tags:[{tag}]{',' + extra if extra else ''}}}")

        def read(t):
            return {tag: body(s, f"@e[tag={tag},limit=1]", "PortalCooldown Pos Motion", optional=True) for tag in at}
        stay = samples(s, 8, read)
        s.setup(*(f"?tp @e[tag={tag}] {x} 64.3 12.5" for tag, x in at.items()))
        out = samples(s, 4, read)
        s.setup(*(f"?tp @e[tag={tag}] {x} 64.3 8.5" for tag, x in at.items()))
        return {"stay": stay, "out": out, "again": samples(s, 4, read)}
    for name in KINDS:
        context.case(name, lambda: one(name))

    alice = s.join("alice")

    def player(mode, delay):
        s.setup("?kill @e[type=!player]", f"gamemode {mode} alice", "tp alice 5.5 64 12.5 180 0")
        s.setup(f"gamerule playersNetherPortal{'Default' if mode == 'survival' else 'Creative'}Delay {delay}")
        s.step(20)
        alice.rows()
        s.setup("tp alice 5.5 64 8.5 180 0")

        def read(t):
            return [body(s, "alice", "PortalCooldown Pos"), packets(context, alice.rows(), ("respawn", "position", "world_event"))]
        return samples(s, 12, read)
    for mode, delay in (("survival", 3), ("survival", 0), ("creative", 0)):
        context.case(f"{mode} player after {delay}", lambda: player(mode, delay))
