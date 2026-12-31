# SPDX-License-Identifier: AGPL-3.0-only
"""A small stage for scenes between players and creatures, and a log of the advancement events they cause.

`trackers` builds advancements of one criterion that take themselves back and log each time they were met, so an event
that happens twice is seen twice. The log keeps the order, the game time and the player.
"""
import itertools
import json
import re

from . import ProbeError, snbt

FLOOR = -60          # where feet stand on the flat world of the probes
LOG = "stage:log"


def trackers(**criteria):
    """Pack files: advancement stage:<name> for each `name=(trigger, conditions)`."""
    files = {}
    for name, (trigger, conditions) in criteria.items():
        files[f"advancement:stage/{name}.json"] = {
            "criteria": {"met": {"trigger": f"minecraft:{trigger}", "conditions": conditions}},
            "rewards": {"function": f"stage:{name}"}}
        files[f"function:stage/{name}.mcfunction"] = "\n".join([
            f'data modify storage {LOG} e append value {{n:"{name}",p:"other"}}',
            f"execute store result storage {LOG} e[-1].t int 1 run time query gametime",
            f'execute if entity @s[name=alice] run data modify storage {LOG} e[-1].p set value "alice"',
            f'execute if entity @s[name=bob] run data modify storage {LOG} e[-1].p set value "bob"',
            f"advancement revoke @s only stage:{name}"]) + "\n"
    return files


def entity_is(**predicate):
    return [{"condition": "minecraft:entity_properties", "entity": "this", "predicate": predicate}]


class Stage:
    def __init__(self, context, *names):
        self.context, self.server, self.version = context, context.server, context.version
        self.server.patient = True   # a scene stands still between its steps
        self.kinds = context.reports.names("entity_type")
        self.players = {name: self.server.join(name, want=("advancements",)) for name in names}
        self.server.step(2)
        self.ids, self.next, self.began = {}, 0, 0
        self.seen = {name: [] for name in names}

    def text(self, value):
        """A component given as a mapping, as SNBT of a command or of entity data."""
        written = json.dumps(value, separators=(",", ":"))
        return written if self.version.form("text_component") == "snbt" else "'" + written.replace("'", "\\'") + "'"

    def clear(self, *places, radius=8, height=7):
        """Empties the stage and the players' hands and progress; `places` are the players' (x, z)."""
        server = self.server
        names = list(self.players)
        self.setup(*(f"?ride {name} dismount" for name in names), "?kill @e[type=!player]",
                   f"?fill {-radius} {FLOOR} {-radius} {radius} {FLOOR + height} {radius} air",
                   f"?fill {-radius} {FLOOR - 1} {-radius} {radius} {FLOOR - 1} {radius} stone")
        server.step(1)
        self.setup("?kill @e[type=!player]",
                   *(f"tp {name} {x} {FLOOR} {z} 0 0" for name, (x, z) in zip(names, places)))
        for name in names:
            self.setup(f"gamemode survival {name}", f"?clear {name}", f"?effect clear {name}",
                       f"effect give {name} resistance infinite 4 true", f"effect give {name} saturation infinite 0 true",
                       f"?advancement revoke {name} everything")
        server.step(2)
        self.setup(f"?data remove storage {LOG} e")
        self.read()
        self.seen = {name: [] for name in names}
        self.began = server.game_time()

    def setup(self, *commands):
        self.server.setup(*commands)

    def read(self):
        """Takes in what the players' clients were told: entities, awards."""
        rows = {}
        for name, client in self.players.items():
            rows[name] = client.rows()
            for kind, packet, params in rows[name]:
                if kind == "rx" and packet == "spawn_entity":
                    self.ids[params["objectUUID"]] = params["entityId"]
                elif kind == "rx" and packet == "advancements" and not params["reset"]:
                    for entry in params["progressMapping"]:
                        key = entry["key"].removeprefix("minecraft:")
                        if key.startswith(("recipes/", "stage:", "story/")):
                            continue
                        self.seen[name] += [f"{key}/{one['criterionIdentifier'].removeprefix('minecraft:')}" for one in entry["value"]
                                            if one.get("criterionProgress") is not None and
                                            f"{key}/{one['criterionIdentifier'].removeprefix('minecraft:')}" not in self.seen[name]]
        return rows

    def summon(self, kind, x, y, z, data=""):
        """Returns a handle for `id` and `selector`."""
        self.next += 1
        self.setup(f'summon {kind} {x} {y} {z} {{UUID:[I;7,0,0,{self.next}]{"," + data if data else ""}}}')
        return f"00000007-0000-0000-0000-{self.next:012x}"

    def id(self, handle):
        for _ in range(3):
            self.read()
            if handle in self.ids:
                return self.ids[handle]
            self.server.step(1)
        raise ProbeError("the entity never appeared")

    def uuid(self, name):
        return snbt.answer(self.server.ask(f"data get entity {name} UUID"))

    def exists(self, handle):
        return "Test passed" in " ".join(self.server.ask(f"execute if entity {handle}"))

    def data(self, handle, path=""):
        """The text of an entity's data, or None."""
        for line in self.server.ask(f"data get entity {handle} {path}".rstrip()):
            if "entity data: " in line:
                return line.split("entity data: ", 1)[1]
        return None

    def interact(self, name, handle, hand=0):
        """What a client sends for a right click on an entity: the place first, then the plain use."""
        client, target = self.players[name], self.id(handle)
        client.send("use_entity", target=target, mouse=2, x=0.0, y=0.5, z=0.0, hand=hand, sneaking=False)
        client.send("use_entity", target=target, mouse=0, hand=hand, sneaking=False)
        self.read()

    def attack(self, name, handle):
        self.players[name].send("use_entity", target=self.id(handle), mouse=1, sneaking=False)
        self.read()

    def drops(self, client=None):
        """The stacks of the items that appeared since the last call, in the order in which they did, and removes them."""
        order = []
        name = client or next(iter(self.players))
        for _ in range(3):
            order += [params["objectUUID"] for kind, packet, params in self.read()[name]
                      if kind == "rx" and packet == "spawn_entity" and self.kinds[params["type"]] == "item"]
            lying = self.server.ask("execute if entity @e[type=item]")
            count = int(re.search(r"count: (\d+)", " ".join(lying) + " count: 0").group(1))
            if len(order) >= count:
                break
        stacks = [snbt.answer(answer) for answer in self.server.answers([f"data get entity {one} Item" for one in order])]
        self.setup("?kill @e[type=item]", "?kill @e[type=experience_orb]")
        return [stack for stack in stacks if stack is not None] if len(order) == count else {"seen": stacks, "lying": count}

    def hold(self, name, item, slot="weapon.mainhand"):
        self.setup(f"item replace entity {name} {slot} with {item}")

    def held(self, name):
        text = self.data(name, "SelectedItem") or ""
        found = {key: re.search(rf'\b{key}: "?([^",}}]+)', text) for key in ("id", "count")}
        return f"{found['id'].group(1).removeprefix('minecraft:')} {found['count'].group(1)}" if found["id"] else "nothing"

    def holds(self, name, advancement, criterion):
        """Whether a criterion is met. A client hears nothing of an advancement whose place in the tree is still hidden.
        A selector cannot name a criterion with a colon: that one is taken away, which only works if it is met."""
        if ":" in criterion:
            return "Revoked" in " ".join(self.server.ask(f"advancement revoke {name} only minecraft:{advancement} {criterion}"))
        test = f"{{minecraft:{advancement}={{{criterion}=true}}}}"
        return "Test passed" in " ".join(self.server.ask(f"execute if entity @a[name={name},advancements={test}]"))

    def events(self, check=()):
        """{"events": [[tracker, ticks since `clear`, player], ...], "awards": {player: [criterion, ...]}} since the last call.
        `check` lists (advancement, criterion) to ask for, whether or not the client is told. Which of the trackers of one
        event comes first is up to a hash table; trackers of one event share the first word of their name and are sorted."""
        self.read()
        lines = " ".join(self.server.ask(f"data get storage {LOG} e"))
        found = []
        for entry in re.findall(r"\{[^{}]*\}", lines):
            field = lambda key: re.search(rf'\b{key}: "?([^",}}]+)', entry).group(1)
            found.append([field("n"), int(field("t")) - self.began, field("p")])
        self.setup(f"?data remove storage {LOG} e")
        ordered = []
        for _, group in itertools.groupby(found, lambda event: (event[0].split("_")[0], *event[1:])):
            group = list(group)
            # A tracker that comes again belongs to the next event of the kind.
            start = 0
            for end in range(1, len(group) + 1):
                if end == len(group) or group[end][0] in [event[0] for event in group[start:end]]:
                    ordered += sorted(group[start:end])
                    start = end
        awards = {name: sorted(seen) for name, seen in self.seen.items() if seen}
        self.seen = {name: [] for name in self.seen}
        checked = {"checked": {criterion: [name for name in self.players if self.holds(name, advancement, criterion)]
                               for advancement, criterion in check}} if check else {}
        return {"events": ordered, "awards": awards, **checked}
