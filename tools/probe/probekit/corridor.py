# SPDX-License-Identifier: AGPL-3.0-only
"""Parallel copies of the doors corridor. Lane z has its door at (8, -40, z)."""
from . import ProbeError
from .clicking import HEARD, told
from .placing import changed_cells
from .scenes import changed, check, value

STRONG = 'PersistenceRequired:1b,attributes:[{id:"minecraft:max_health",base:1024}],Health:1024f'


def corridor(server, z):
    server.setup(f"?fill 1 -41 {z-1} 15 -37 {z+1} stone", f"fill 2 -40 {z} 14 -38 {z} air",
                 f"setblock 8 -38 {z} stone")


def door(server, z, material="oak", west=False, x=8):
    side = "facing=west,hinge=right" if west else "facing=east,hinge=left"
    for y, half in ((-40, "lower"), (-39, "upper")):
        server.setup(f"?setblock {x} {y} {z} {material}_door[half={half},{side},open=false]")
    for y, half in ((-40, "lower"), (-39, "upper")):
        if not check(server, f"block {x} {y} {z} {material}_door[half={half},open=false]"):
            raise ProbeError(f"missing closed {half} half at {z}")


class Watch:
    def __init__(self, context, spectator, every_x=False, x=8, y=-40):
        """With every_x a half names its x at the end of its row, otherwise only the doors at x count."""
        self.dx, self.dy = x - 8, y + 40
        self.every_x = every_x
        self.server, self.viewer = context.server, spectator
        self.states = context.reports.states()
        self.sounds = context.reports.names("sound_event")
        self.kinds = context.reports.names("entity_type")
        self.events, self.paths = [], {}

    def sample(self, tick, subjects):
        """Only changes, keyed by the game step. Retain packet order even within one step."""
        answers = self.server.answers([f"data get entity {who} Pos" for who in subjects.values()], asking=True)
        for name, answer in zip(subjects, answers):
            changed(self.paths.setdefault(name, []), tick, value(answer))
        cracks = []
        for way, packet, p in self.viewer.rows():
            if way != "rx":
                continue
            if packet in ("block_change", "multi_block_change"):
                for (dx, dy, dz), state in changed_cells([(way, packet, p)], self.states):
                    if (dx == self.dx or self.every_x) and dy - self.dy in (0, 1):
                        self.events.append([tick, "half", dz+8, dy - self.dy, state] + [dx+8]*self.every_x)
            elif packet in HEARD:
                where = {key: p[key] for key in ("x", "y", "z", "location", "entityId") if key in p}
                self.events.append([tick, packet, told(p, packet, self.sounds), where])
            elif packet in ("block_break_animation", "block_destruction", "world_event", "animation", "entity_destroy",
                            "spawn_entity"):
                if packet == "spawn_entity":
                    p = {**p, "type": self.kinds[p["type"]]}
                self.events.append([tick, packet, p])
                if packet in ("block_break_animation", "block_destruction"):
                    cracks.append(p)
        return cracks
