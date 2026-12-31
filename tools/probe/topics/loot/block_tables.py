# SPDX-License-Identifier: AGPL-3.0-only
"""What every block leaves, from set states of its random sequence.

`loot replace ... mine` runs the table of the block with a tool and without a player, and the stacks land in a chest. The
sequence is reset without the world's seed and the name before each draw. The number drawn from it afterwards shows
whether and how far the table has moved it: `*` stands for a sequence that has not moved.
"""
import re

from probekit import snbt
from probekit.stage import FLOOR

SALTS = range(6)
# Properties that a table may ask for. Every value of them is tried by hand, with all the others at their default.
ASKED = {"age", "layers", "candles", "pickles", "type", "half", "part", "berries", "flower_amount", "segment_amount", "eggs", "hatch", "bloom", "level", "hydration", "tip", "stage", "thickness", "charges"}
NONE = {"air", "cave_air", "void_air", "moving_piston", "chest"}


def run(context):
    server = context.server
    new = context.version.form("text_component") == "snbt"
    enchanted = lambda item, name, level: f"{item}[enchantments=" + (f"{{{name}:{level}}}" if new else f'{{levels:{{"minecraft:{name}":{level}}}}}') + "]"
    tools = {"hand": "air", "silk touch": enchanted("diamond_pickaxe", "silk_touch", 1), "shears": "shears", "sword": "iron_sword",
             **{f"{tool} {level}": enchanted(f"diamond_{tool}", "fortune", level) if level else f"diamond_{tool}" for tool in ("pickaxe", "hoe") for level in (0, 1, 3)}}
    server.setup("gamerule doTileDrops true", f"setblock 0 {FLOOR} 0 chest")
    by_name = {}
    for text in context.reports.states().values():
        name, _, properties = text.partition("[")
        by_name.setdefault(name, []).append(dict(pair.split("=") for pair in properties.rstrip("]").split(",") if pair))
    defaults = {name: text.partition("[")[2] for name, text in context.reports.default_states().items()}

    def draw(name, state, tool, salts):
        """[[stacks, number drawn afterwards or *], ...]"""
        commands = [f"setblock 0 {FLOOR} 2 air", f"setblock 0 {FLOOR} 2 {name}{state}"]
        table = f"minecraft:blocks/{name}"
        for salt in salts:
            commands += [f"random reset {table} {salt} false false", f"loot replace block 0 {FLOOR} 0 container.0 27 mine 0 {FLOOR} 2 {tool}",
                         f"data get block 0 {FLOOR} 0 Items", f"random value 1..1000000000 {table}",
                         f"random reset {table} {salt} false false", f"random value 1..1000000000 {table}"]
        answers = server.answers(commands, asking=True)[2:]
        number = lambda lines: int(re.search(r"\d+", " ".join(lines)).group(0))
        found = []
        for at in range(0, len(answers), 6):
            stacks = [f"{one['id'].removeprefix('minecraft:')} {one['count']}" + (f" {sorted(one['components'])}" if "components" in one else "")
                      for one in snbt.answer(answers[at + 2], [])]
            moved, still = number(answers[at + 3]), number(answers[at + 5])
            found.append([stacks, "*" if moved == still else moved])
        return found

    def block(name):
        properties = dict(pair.split("=") for pair in defaults[name].rstrip("]").split(",") if pair)
        result = {}
        for label, tool in tools.items():
            first = draw(name, "", tool, (0,))
            if first[0][1] != "*":
                first += draw(name, "", tool, SALTS[1:])
            result[label] = first
        for key in sorted(ASKED & properties.keys()):
            for value in sorted({one[key] for one in by_name[name]}):
                if value != properties[key]:
                    first = draw(name, f"[{key}={value}]", tools["hand"], (0,))
                    if first[0][1] != "*":
                        first += draw(name, f"[{key}={value}]", tools["hand"], SALTS[1:])
                        result[f"{key}={value}, hoe 3"] = draw(name, f"[{key}={value}]", tools["hoe 3"], SALTS)
                    result[f"{key}={value}"] = first
        # Tools that do what the hand does say nothing new.
        return {label: found for label, found in result.items() if label == "hand" or found != result["hand"]}
    for name in sorted(by_name):
        if name not in NONE:
            context.case(name, lambda: block(name))
