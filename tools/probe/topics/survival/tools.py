# SPDX-License-Identifier: AGPL-3.0-only
"""One click per block. Six sheep per variant and wear, more for Unbreaking as stated in JSON.

If Sheared, wool and use credit appear with a component, allow that stack. Variation
in wear alone means roll Unbreaking after shearing. Compare the last use with fresh
tools and count breaks even when the hand empties. For blocks, a changed state with
no break distinguishes successful free uses from refusals. Check both game modes.
"""
from probekit import ProbeError
from probekit.survival import Trial, enchant, passed, score

TOOLS = (
    ("iron_axe", "oak_log[axis=x]", "stripped_oak_log[axis=x]"),
    ("iron_hoe", "dirt", "farmland"),
    ("iron_shovel", "grass_block", "dirt_path"),
    ("iron_axe", "oxidized_copper", "weathered_copper"),
    ("iron_axe", "waxed_weathered_copper", "weathered_copper"),
)


def run(context):
    server, version = context.server, context.version
    trial = Trial(context, "alice", "watch", rate=80)
    alice = trial.players["alice"]
    server.setup("tp alice 0.5 -60 0.5 0 30", "gamerule doMobLoot true")
    for item in ("shears", "iron_axe", "iron_hoe", "iron_shovel"):
        for event in ("used", "broken"):
            server.setup(f"scoreboard objectives add {event[0]}{item} minecraft.{event}:minecraft.{item}")

    def ready(item, stack):
        server.setup(f"scoreboard players set alice u{item} 0", f"scoreboard players set alice b{item} 0",
                     "?clear alice", f"item replace entity alice weapon.mainhand with {stack}")
        trial.events()

    def result(item):
        return {**trial.data("alice", ("Inventory",)), "drops": trial.drops(),
                **{event: score(server.ask(f"scoreboard players get alice {event[0]}{item}")) for event in ("used", "broken")},
                "events": trial.events()}

    def shear(extra, damage):
        server.setup("?kill @e[type=sheep]", "?kill @e[type=item]")
        server.step(22)
        server.setup("?kill @e[type=item]")
        ready("shears", f"shears[damage={damage}{',' + extra if extra else ''}]")
        server.setup("summon sheep 0.5 -60 2.5 {NoAI:1b,Age:0,Color:14b,Sheared:0b}")
        server.step(2)
        targets = [p["entityId"] for key, p in trial.events("alice")["alice"] if key == "spawn_entity" and p["type"] == "sheep"]
        if not targets:
            raise ProbeError("the sheep did not appear")
        alice.send("use_entity", mouse=0, target=targets[-1], hand=0, sneaking=False)
        alice.rows()
        server.step()
        return {**trial.data("@e[type=sheep,limit=1]", ("Sheared",)), **result("shears")}

    variants = {"plain": "", "named": "custom_name=" + version.text("Clippers"),
                "mending": enchant(version, "mending", 1), "unbreaking": enchant(version, "unbreaking", 3)}
    for name, component in variants.items():
        for damage in (0, 237):
            count = context.data["defaults"]["copies"] if name == "unbreaking" else 6
            context.case(f"{name} shears at {damage} wear", lambda: [shear(component, damage) for _ in range(count)])

    server.setup("?kill @e[type=sheep]", "?kill @e[type=item]")
    server.step(22)

    def click(item, block, changed):
        server.setup("?kill @e[type=item]", f"?setblock 0 -60 2 {block}")
        ready(item, item + "[damage=249]")
        alice.use_on(0, -60, 2, cursor=(.5, 1., .5))
        alice.request(op="settle")
        server.step()
        return {**result(item), "states": {state: passed(server.ask(f"execute if block 0 -60 2 {state}"))
                                           for state in dict.fromkeys((block, changed))}}

    for mode in ("survival", "creative"):
        server.setup(f"gamemode {mode} alice")
        for tool, before, after in (*TOOLS, *((kind, "stone", "stone") for kind in sorted({row[0] for row in TOOLS}))):
            context.case(f"{mode} {tool} on {before}", lambda: click(tool, before, after))
