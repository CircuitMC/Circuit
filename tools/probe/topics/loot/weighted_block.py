# SPDX-License-Identifier: AGPL-3.0-only
"""tests/fixtures/loot/weighted-block.json as the table of dirt, and without its sequence as that of gravel."""
import json
import re
from pathlib import Path

from probekit.stage import FLOOR, Stage

SOURCE = Path(__file__).resolve().parents[4] / "tests/fixtures/loot/weighted-block.json"
SALTS = range(64)


def prepare(context):
    table = json.loads(SOURCE.read_text(encoding="utf-8"))
    context.server.pack("weighted", {"loot_table:minecraft/blocks/dirt.json": table})


def run(context):
    server = context.server
    stage = Stage(context, "alice")
    alice = stage.players["alice"]
    server.setup("tick rate 100")
    stage.clear((0, 0))
    snbt = context.version.form("text_component") == "snbt"
    enchanted = lambda item, name, level: f"{item}[enchantments=" + (f"{{{name}:{level}}}" if snbt else f'{{levels:{{"minecraft:{name}":{level}}}}}') + "]"
    # Fast enough to break the block at the first blow.
    server.setup("effect give alice haste infinite 255 true")

    def sequence(name, salt):
        stage.setup(f"random reset {name} {salt} false false")

    def state(name):
        return int(re.search(r"\d+", server.ask(f"random value 1..1000000000 {name}")[0]).group(0))

    def dig(block="dirt", name="lab:weighted", salts=SALTS):
        result = []
        for salt in salts:
            stage.setup(f"setblock 0 {FLOOR} 2 {block}")
            sequence(name, salt)
            alice.sequence += 1
            alice.send("block_dig", status=0, location={"x": 0, "y": FLOOR, "z": 2}, face=1, sequence=alice.sequence)
            result.append([" ".join([stack["id"].removeprefix("minecraft:"), str(stack["count"])]) for stack in stage.drops()] + [state(name)])
        return result

    tools = {"hand": "air", "silk touch": enchanted("iron_shovel", "silk_touch", 1), "fortune": enchanted("iron_shovel", "fortune", 3), "shears": "shears"}
    for tool, item in tools.items():
        stage.hold("alice", item)
        context.case(tool, dig)
    stage.hold("alice", "air")
    for level in (1, 3, 5):
        stage.setup("effect clear alice luck", f"effect give alice luck infinite {level} true") if level > 1 else stage.setup("effect give alice luck infinite 1 true")
        context.case(f"hand with luck {level + 1}", dig)
    stage.setup("effect clear alice luck", "effect give alice unluck infinite 1 true")
    context.case("hand with bad luck 2", dig)
    stage.setup("effect clear alice unluck")
    for level in range(4):
        stage.hold("alice", enchanted("iron_axe", "fortune", level) if level else "iron_axe")
        context.case(f"wheat with fortune {level}", lambda: dig("wheat[age=7]", "minecraft:blocks/wheat", range(24)))

    def blast(decay):
        stage.setup(f"gamerule tntExplosionDropDecay {str(decay).lower()}", f"tp alice 0.5 {FLOOR} -7.5")
        result = []
        for salt in range(24):
            stage.setup(f"setblock 0 {FLOOR + 2} 2 dirt")
            sequence("lab:weighted", salt)
            stage.setup(f"summon tnt 0.5 {FLOOR + 3} 2.5 {{fuse:1s}}")
            server.step(2)
            result.append([" ".join([stack["id"].removeprefix("minecraft:"), str(stack["count"])]) for stack in stage.drops()] + [state("lab:weighted")])
            stage.setup(f"?fill -8 {FLOOR - 1} -8 8 {FLOOR - 1} 8 stone", f"?setblock 0 {FLOOR + 2} 2 air")
        return result
    context.case("tnt", lambda: blast(False))
    context.case("tnt with decay", lambda: blast(True))
