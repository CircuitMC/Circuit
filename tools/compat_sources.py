# SPDX-License-Identifier: AGPL-3.0-only
"""Inventory the dispatch tables used by the live rules and the two wire protocols."""
from pathlib import Path
import re

from compat_recordings import exact_drop, section, strings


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


def resource_cases(root, release):
    """Names that participate in a comparison. Exclude e.g. items with a burn time of zero."""
    fixtures = root / "tests/fixtures"

    def rows(path):
        for line in (fixtures / path).read_text().splitlines():
            if line and not line.startswith("#"):
                yield line.replace("minecraft:", "").split()

    fuel = dict(rows("collision/fuel-1.21.8.txt"))
    if release == "1.21.4":
        fuel.update(rows("collision/fuel-1.21.4-only.txt"))
    brew = {row[1] for row in rows("collision/brewing.txt") if row[0] == "ingredient"}
    equipment = list(rows(f"items/attributes-{release}.tsv"))
    drops = {row[1].partition("[")[0] for row in rows("loot/block-drops.tsv")
             if row[0] == release and exact_drop(row[-1], row[2])}
    return {"placement/official_items": placements(root, release),
            "collision/fuel": {"item": {key for key, ticks in fuel.items() if int(ticks) > 0}},
            "collision/brewing": {"item": brew},
            "data/item_attributes": {"item": {row[0] for row in equipment},
                                     "attribute": {row[1] for row in equipment}},
            "data/block_drops": {"block": drops}}


def item_actions(game, names):
    """Only typed item IDs and explicit item lookups in the rules, never the ID declarations."""
    items = set()
    for path in game.glob("*.cpp"):
        if path.stem in ("item_registry", "block_registry_data"):
            continue
        code = re.sub(r"//.*", "", path.read_text())
        items.update(re.findall(r'\bitems::(\w+)\b(?!\s*\()', code))
        items.update(re.findall(r'\bitems::by_name\("minecraft:(\w+)"\)', code))
    for path in (game / "menus.cpp", game / "mount_feed.cpp", game.parent / "server/nested_argument.cpp"):
        for suffix in re.findall(r'\.ends_with\("(_\w+)"\)', path.read_text()):
            if suffix in ("_harness", "_bundle", "_banner_pattern", "_dye"):
                items.update(n for n in names if n.endswith(suffix))
    return items


def block_actions(game, names):
    """Non-placeable states also occur in the state transitions of these block families."""
    result = set()
    for source in ("bone_meal", "buckets", "cauldron_contact", "chorus", "command_tick", "crops", "editor_cell",
                   "end_portal", "farmland", "nest_tick", "portal", "vessel_use"):
        result.update(strings((game / (source + ".cpp")).read_text()))
    if 'name.starts_with("potted_")' in (game / "flower_pot.cpp").read_text():
        result.update(n for n in names if n.startswith("potted_"))
    if 'name.ends_with("_candle_cake")' in (game / "cake.cpp").read_text():
        result.update(n for n in names if n == "candle_cake" or n.endswith("_candle_cake"))
    return result.intersection(names)


def biomes(root):
    game = root / "src/gameplay"
    # Biome-specific effects, distinct from merely synchronizing the registry.
    sections = [("precipitation", r'Profile profiles\[\]\{(.*?)\};'),
                ("monster_habitat", r'Habitat monsters\(.*?\{(.*?)\n\}'),
                ("snowman", r'\bhot\{(.*?)\};')]
    names = set()
    for path, pattern in sections:
        names.update(strings(section((game / (path + ".cpp")).read_text(), pattern, path)))
    end = section((root / "src/server/biome_source.cpp").read_text(), r'end_names\{(.*?)\};', "End biomes")
    names.update(strings(end))
    names.update(re.findall(r'biome_at\(p\) == "([^"]+)"', (game / "trade_caravan.cpp").read_text()))
    return {name.removeprefix("minecraft:") for name in names}


# The menu registry of both releases, by number.
MENUS = ("generic_9x1 generic_9x2 generic_9x3 generic_9x4 generic_9x5 generic_9x6 generic_3x3 crafter_3x3 anvil beacon "
         "blast_furnace brewing_stand crafting enchantment furnace grindstone hopper lectern loom merchant shulker_box "
         "smithing smoker cartography_table stonecutter").split()


def menus(root, inventory):
    if sorted(MENUS) != sorted(inventory):
        raise ValueError("menus: the registry changed")
    code = (root / "src/view/windows.cpp").read_text()
    table = section(code, r'std::optional<Menu> menu\((.*?)\n\}', "window types")
    numbers = re.findall(r'\{(\d+), (?:b\.variant\(\) == 1 \? )?"container\.', table)
    numbers += re.findall(r'open_screen\(c\.window->id, (\d+), title\)', code)
    return {MENUS[int(n)] for n in numbers}


def components(root, protocol):
    data = (root / "src/protocol/component_schema.cpp").read_text()
    table = strings(section(data, r'const strings\[\] = \{(.*?)\n\};', "component strings"))
    rows = section(data, rf'components_{protocol}\[\] = \{{(.*?)\n\}};', "component schema")
    names = [table[int(index)] for index in re.findall(r'\{(\d+), \d+\}', rows)]
    if not names or len(set(names)) != len(names):
        raise ValueError(f"{protocol}: invalid component table")
    return names


def collect(root, manifests, inventories):
    root = Path(root)
    game = root / "src/gameplay"
    descriptors = entity_descriptors(root)
    food = set(re.findall(r'make\("(\w+)"', (game / "food.cpp").read_text()))
    gear = set(re.findall(r'\{"(\w+)",\s*\{', (game / "equipment.cpp").read_text()))
    actions = item_actions(game, set().union(*(i["kinds"]["item"]["names"] for i in inventories.values())))
    climates = biomes(root)
    eggs = set()
    for file in ("animal_contact", "ground_mob"):
        text = (root / f"include/circuit/gameplay/{file}.hpp").read_text()
        eggs.update(re.findall(r'items::(\w+_(?:spawn_egg|bucket))\b', text))
    effects = strings(section((game / "effects.cpp").read_text(), r'\beffect_names\{(.*?)\};', "status effects"))
    attributes = strings(section((game / "attributes.cpp").read_text(), r'\bentries\{\{(.*?)\}\};', "attributes"))
    ranges = re.findall(r'local\(name\) == "(waypoint_\w+_range)"', (root / "src/view/waypoint_edit.cpp").read_text())
    damage = section((game / "player.cpp").read_text(), r'damage_type\(Harm harm\).*?names\[\]\{(.*?)\};', "damage types")
    particles = section((root / "src/view/effect_options.cpp").read_text(), r'\btypes\[\]\{(.*?)\};', "bare particles")
    enchants = section((root / "src/server/registries.cpp").read_text(),
                       r'\benchantments\{"minecraft:enchantment",\s*\{([^}]*)\}', "enchantment registry")
    result = {}
    for bundle, m in manifests.items():
        protocol = m["protocol"]
        inv = inventories[bundle]["kinds"]
        actors = appearances(root, protocol, descriptors, inv["entity"]["names"])
        linked = resource_cases(root, m["release"])
        for case, kinds in linked.items():
            for kind, names in kinds.items():
                missing = names.difference(inv[kind]["names"])
                # The older release reuses the newer fuel table for names it has.
                if missing and not (case == "collision/fuel" and m["protocol"] == 769):
                    raise ValueError(f"{bundle}: {case} {kind} outside inventory: {sorted(missing)}")
        result[bundle] = dict(actors=actors, cases=linked, item=food | gear | eggs | actions,
                              block=block_actions(game, inv["block"]["names"]), biome=climates,
                              components=components(root, protocol), menu=menus(root, inv["menu"]["names"]),
                              enchantment={s.removeprefix("minecraft:") for s in strings(enchants)},
                              effect=set(effects), attribute=set(attributes + ranges),
                              damage_type={s.removeprefix("minecraft:") for s in strings(damage)},
                              particle={name for name, old, new in re.findall(r'\{"(\w+)", (-?\d+), (-?\d+)\}', particles)
                                        if int(old if protocol == 769 else new) >= 0})
    return result
