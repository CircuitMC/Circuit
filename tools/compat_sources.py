# SPDX-License-Identifier: AGPL-3.0-only
"""Inventory the dispatch tables used by the live rules and the two wire protocols."""
from pathlib import Path
import re

from compat_recordings import section, strings


def entity_descriptors(root):
    header = (root / "include/circuit/gameplay/world_types.hpp").read_text()
    enum = section(header, r'enum class EntityKind\s*:[^{]+\{([^}]+)\}', "EntityKind")
    count = int(section(header, r'entity_kind_count\s*=\s*(\d+)', "entity_kind_count"))
    kinds = re.findall(r'(\w+)\s*=\s*(\d+)', enum)
    if [int(index) for _, index in kinds] != list(range(1, count)):
        raise ValueError("EntityKind: expected one kind per nonzero index")
    profiles = (root / "include/circuit/gameplay/ground_mob.hpp").read_text()
    ground = dict(re.findall(r'GroundMobProfile\{EntityKind::(\w+),\s*"minecraft:(\w+)"', profiles))
    actors = (root / "src/gameplay/entities.cpp").read_text()
    table = section(actors, r'EntityDescriptor descriptors\[\]\s*=\s*\{(.*?)\n    \};', "entity descriptors")
    rows = re.findall(r'^\s*(ground\(|animal_descriptor\(|\{)EntityKind::(\w+),\s*(?:"minecraft:(\w+)"|(boat_types\[0\]))?',
                      table, re.M)
    if [row[1] for row in rows] != [name for name, _ in kinds]:
        raise ValueError("EntityKind and the tick descriptors disagree on names or order")
    boats = (root / "include/circuit/contracts/boat.hpp").read_text()
    variants = [s.removeprefix("minecraft:") for s in strings(boats)]
    result = {}
    for form, kind, name, boat in rows:
        if form == "ground(":
            name = ground.get(kind)
        if not (name or boat):
            raise ValueError(f"EntityKind::{kind}: no client appearance in descriptor")
        result[kind] = variants if boat else [name]
    return result


def appearances(root, protocol, descriptors, inventory):
    """A kind may have many names. Markers have an ID but never spawn on the wire."""
    content = (root / f"src/protocol/content_{protocol}.cpp").read_text()
    table = content.rsplit("\n  {", 1)[-1]
    names = re.findall(r'\{(\d+),\s*"minecraft:(\w+)"\}', table)
    registry = {name for _, name in names}
    if [int(i) for i, _ in names] != list(range(len(registry))) or registry != set(inventory):
        raise ValueError(f"{protocol}: client entity registry and inventory disagree: {sorted(registry ^ set(inventory))}")
    view = (root / "src/view/entities.cpp").read_text()
    carts = section(view, r'std::string_view cart_type\(.*?switch \(kind\)\s*\{(.*?)\}', "cart types")
    mapped = {}
    for kind, types in descriptors.items():
        if kind == "happy_ghast" and protocol == 769:
            continue
        if kind == "splash":
            if '"minecraft:potion"' not in view or '"minecraft:lingering_potion"' not in view:
                raise ValueError("missing potion client appearance")
            types = ["potion"] if protocol == 769 else types + ["lingering_potion"]
        if kind == "minecart":
            types = [s.removeprefix("minecraft:") for s in strings(carts)]
        if kind == "arrow" and 'entity_type("minecraft:spectral_arrow")' in (root / "src/view/play_codec.cpp").read_text():
            types = types + ["spectral_arrow"]
        if not types:
            raise ValueError(f"EntityKind::{kind}: no client appearance")
        for name in types:
            if name not in registry or name in mapped:
                raise ValueError(f"{protocol}: EntityKind::{kind} has invalid client appearance {name!r}")
            mapped[name] = kind
    # Both of these are sent without their own EntityKind.
    if 'entity_type("minecraft:player")' in (root / "src/view/publish.cpp").read_text():
        mapped["player"] = None
    if 'entity_type("minecraft:leash_knot")' in view:
        mapped["leash_knot"] = None
    return mapped


def placements(root, release):
    """Apply the same exceptions as the newest-rule check in evidence_tests."""
    rows = {}
    files = ["placement-1.21.8.txt"]
    if release == "1.21.4":
        files.append("placement-1.21.4-only.txt")
    for file in files:
        for line in (root / "tests/fixtures/placement" / file).read_text().splitlines():
            if not line or line.startswith("#"):
                continue
            item, *states = line.split()
            if item == "absent":
                for name in states:
                    del rows[name]
            elif len(states) == 15 and states[0] != '"':
                rows[item] = {s.split("[")[0].removeprefix("minecraft:") for s in states if s.startswith("minecraft:")}
            else:
                raise ValueError(f"{file}: bad placement record for {item}")
    return {"item": {i.removeprefix("minecraft:") for i, states in rows.items() if states},
            "block": set().union(*rows.values())}


def collect(root, manifests, inventories):
    root = Path(root)
    game = root / "src/gameplay"
    descriptors = entity_descriptors(root)
    food = set(re.findall(r'make\("(\w+)"', (game / "food.cpp").read_text()))
    gear = set(re.findall(r'\{"(\w+)",\s*\{', (game / "equipment.cpp").read_text()))
    if 'items::by_name("minecraft:shield")' in (game / "combat.cpp").read_text():
        gear.add("shield")
    eggs = set()
    for file in ("animal_contact", "ground_mob"):
        text = (root / f"include/circuit/gameplay/{file}.hpp").read_text()
        eggs.update(re.findall(r'items::(\w+_(?:spawn_egg|bucket))\b', text))
    effects = strings(section((game / "effects.cpp").read_text(), r'\beffect_names\{(.*?)\};', "status effects"))
    attributes = strings(section((game / "attributes.cpp").read_text(), r'\bentries\{\{(.*?)\}\};', "attributes"))
    damage = section((game / "player.cpp").read_text(), r'damage_type\(Harm harm\).*?names\[\]\{(.*?)\};', "damage types")
    particles = section((root / "src/view/effect_options.cpp").read_text(), r'\btypes\[\]\{(.*?)\};', "bare particles")
    enchants = section((root / "src/server/registries.cpp").read_text(),
                       r'\benchantments\{"minecraft:enchantment",\s*\{([^}]*)\}', "enchantment registry")
    result = {}
    for bundle, m in manifests.items():
        protocol = m["protocol"]
        inv = inventories[bundle]["kinds"]
        actors = appearances(root, protocol, descriptors, inv["entity"]["names"])
        placed = placements(root, m["release"])
        for kind, names in placed.items():
            missing = names.difference(inv[kind]["names"])
            if missing:
                raise ValueError(f"{bundle}: placement {kind} outside inventory: {sorted(missing)}")
        result[bundle] = dict(actors=actors, placements=placed, item=food | gear | eggs,
                              enchantment={s.removeprefix("minecraft:") for s in strings(enchants)},
                              effect=set(effects), attribute=set(attributes),
                              damage_type={s.removeprefix("minecraft:") for s in strings(damage)},
                              particle={name for name, old, new in re.findall(r'\{"(\w+)", (-?\d+), (-?\d+)\}', particles)
                                        if int(old if protocol == 769 else new) >= 0})
    return result
