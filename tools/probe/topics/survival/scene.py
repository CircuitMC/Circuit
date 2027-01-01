# SPDX-License-Identifier: AGPL-3.0-only
"""Small scenes on the flat world's stone, with the clock stopped between steps."""
import re

from probekit import ProbeError, snbt
from probekit.clicking import HEARD, told
from probekit.client import simple
from probekit.placing import TARGET, changed_cells


def test(lines):
    for line in lines:
        if line == "Test failed":
            return False
        if re.fullmatch(r"Test passed(, count: \d+)?", line):
            return True
    raise ProbeError(f"no conditional result in {lines!r}")


def value(lines):
    """Read one required answer. Console chatter must not turn into a missing item or a 'no'."""
    for line in lines:
        if "has the following " in line:
            try:
                result = snbt.answer([line])
            except (IndexError, ValueError) as error:
                raise ProbeError(f"bad data answer {line[:150]}") from error
            if result is not None:
                return result
    raise ProbeError(f"missing data in {str(lines)[:150]}")


def enchanted(version, item, name, level=1):
    levels = f"{{{name}:{level}}}"
    if version.form("enchantments") == "levels":
        levels = f"{{levels:{levels}}}"
    return f"{item}[enchantments={levels}]"


def dig(client, status, x=8, y=-60, z=8):
    client.sequence += 1
    return ["block_dig", {"status": status, "location": dict(x=x, y=y, z=z), "face": 1, "sequence": client.sequence}]


def move(client, x, y, z, ground=True):
    client.send("position", x=x, y=y, z=z, flags={"onGround": ground, "hasHorizontalCollision": False})


def sequence(block, salt):
    return f"random reset minecraft:blocks/{block} {salt} false false"


def record_draw(block):
    return (f"execute store result storage lab:draw next int 1 run "
            f"random value 1..1000000000 minecraft:blocks/{block}")


def changes(log, tick, state):
    """Run-length encoding. A missing tick repeats the preceding value."""
    if not log or log[-1][1] != state:
        log.append([tick, state])


class Scene:
    def __init__(self, context, witness=True, chunks=False, rate=200, settle=4):
        self.server, self.version = context.server, context.version
        self.states = context.reports.states()
        self.sounds, self.kinds = (context.reports.names(name) for name in ("sound_event", "entity_type"))
        self.setup = self.server.setup
        self.step = self.server.step
        self.setup(f"tick rate {rate}", "time set noon")
        self.alice = self.server.join("alice")
        self.players = [self.alice]
        self.setup("tp alice 8.5 -60 11.5 180 30")
        if witness:
            self.bob = self.server.join("bob", want=("map_chunk", "level_chunk_with_light") if chunks else ())
            self.players.append(self.bob)
            self.setup("gamemode spectator bob", "tp bob 8.5 -57 14.5 180 20")
        if settle:
            self.step(settle)
        self.flush()

    def clear(self, *commands):
        self.setup("?gamemode survival alice", "?clear alice", "?effect clear alice", "tp alice 8.5 -60 11.5 180 30",
                   "?fill 3 -60 3 19 -51 13 air", "?fill 3 -61 3 19 -61 13 stone", "?kill @e[type=!player]", *commands)
        self.step(2)
        self.setup("?kill @e[type=item]")
        self.flush()

    def hold(self, item, slot="weapon.mainhand"):
        self.setup(f"item replace entity alice {slot} with {item}")

    def check(self, condition):
        return test(self.server.ask(f"execute if {condition}"))

    def blocks(self, *cells):
        return [test(lines) for lines in self.server.answers([f"execute if block {cell}" for cell in cells], asking=True)]

    def require(self, condition):
        if not self.check(condition):
            raise ProbeError(f"scene missing {condition}")

    def data(self, target):
        return value(self.server.ask(f"data get {target}"))

    def fields(self, target, *paths):
        answers = self.server.answers([f"data get {target} {path}" for path in paths], asking=True)
        return dict(zip(paths, map(value, answers), strict=True))

    def items(self, dimension="overworld"):
        at = f"execute in minecraft:{dimension}"
        selector = "@e[type=item,distance=0..]"
        if not test(self.server.ask(f"{at} if entity {selector}")):
            return []
        lines = self.server.ask(f"{at} as {selector} run data get entity @s Item")
        stacks = [value([line]) for line in lines if "entity data: " in line]
        if not stacks:
            raise ProbeError("items present without stacks")
        return stacks

    def flush(self):
        for client in self.players:
            client.rows()

    def packets(self, rows, extra=()):
        out = []
        for way, packet, params in rows:
            if way != "rx":
                continue
            if packet in ("block_change", "multi_block_change"):
                for offset, state in changed_cells([(way, packet, params)], self.states):
                    out.append(["block", [a + b for a, b in zip(TARGET, offset)], state])
            elif packet in HEARD and isinstance(params.get("sound"), dict) and "data" in params["sound"]:
                # A custom instrument can send a sound identifier inline instead of a registry number.
                out.append([packet, simple({key: val for key, val in params.items() if key != "seed"})])
            elif packet in HEARD:
                out.append([packet, told(params, packet, self.sounds),
                            {k: v for k, v in params.items() if k in ("x", "y", "z", "location", "entityId")}])
            elif packet == "spawn_entity":
                out.append([packet, self.kinds[params["type"]], [params[k] for k in "xyz"]])
            elif "particle" in packet or packet in extra:
                out.append([packet, simple(params)])
        return out

    def watch(self, *extra):
        return {client.name: self.packets(client.rows(), extra) for client in self.players}


def travel(scene, client, level, position):
    scene.setup(f"execute in minecraft:{level} run tp {client.name} {position}")
    client.rows()
    if scene.version.can("player_loaded_packet"):
        client.send("player_loaded")
    client.look(180, 20)
    scene.step(4)
