# SPDX-License-Identifier: AGPL-3.0-only
"""Commands derived from the command report a server generates about itself, for conversations of probekit/talk.py.

`misreadings` asks every argument in each of its places for texts it refuses, and every path that stops too early or goes
on too long. `forms` runs every executable path once with values that work in the scene of commands/talk_forms.
"""

# Accepted values, by argument name and, where a name has more than one meaning, by command.
VALUES = {
    "advancement": "story/root", "criterion": "crafting_table", "action": "waves", "allowCommands": "true", "allowed": "true", "amount": "1", "amplifier": "1", "anchor": "eyes", "angle": "90",
    "arguments": "{a:1}", "attribute": "max_health", "axes": "xz", "base": "1", "begin": "1 -60 1", "biome": "plains", "block": "stone",
    "cause": "@s", "center": "0 0", "color": "red", "command": "seed", "contents": '"x"', "count": "1", "criteria": "dummy",
    "damagePerBlock": "0.5", "damageType": "generic", "delta": "0 0 0", "depth": "3", "description": '"x"',
    "destination": "9 -60 9", "dialog": "nope", "dimension": "overworld", "displayName": '"Name"', "distance": "100",
    "duration": "100", "effect": "speed", "enchantment": "sharpness", "end": "3 -60 3", "entities": "@s", "entity": "@s",
    "existing": '"vanilla"', "facingAnchor": "eyes", "facingEntity": "@s", "facingLocation": "1 2 3", "fadeIn": "1",
    "fadeOut": "1", "feature": "oak", "filter": "stone", "from": "1 -60 1", "function": "t:one", "gamemode": "creative",
    "heightmap": "world_surface", "height": "3", "hideParticles": "true", "hostname": "localhost", "id": "t:a", "includeSequenceId": "true",
    "includeWorldSeed": "true", "index": "0", "integrity": "1", "item": "stick", "item_predicate": "stick", "level": "1",
    "location": "1 -60 1", "loot_table": "blocks/stone", "max": "50", "maxCount": "0", "maxHeight": "100", "maxRange": "10",
    "max_depth": "1", "members": "alice", "message": "hello", "minVolume": "0", "minutes": "0", "mirror": "none",
    "modifier": "t:five", "name": '"t a"', "nbt": "{a:1}", "numberOfTimes": "1", "objective": "o", "onlyRequiredTests": "true",
    "operation": "+=", "path": "a", "pitch": "1", "player": "@s", "players": "@s", "poi": "meeting", "pool": "village/plains/houses",
    "port": "1", "pos": "1 -60 1", "position": "1 -60 1", "predicate": "t:yes", "prefix": '"<"', "radius": "5", "range": "1..2",
    "rate": "20", "reason": "because", "recipe": "stick", "respectTeams": "false", "rot": "0 0", "rotation": "0 0", "rotationSteps": "0",
    "scale": "1", "score": "5", "seconds": "5", "seed": "0", "sequence": "t:q", "slot": "weapon", "slots": "weapon",
    "sound": "ui.button.click", "source": "@s", "sourceDimension": "overworld", "sourceObjective": "o", "sourcePath": "a",
    "sourcePos": "1 -60 1", "sourceSlot": "weapon", "speed": "0", "spreadDistance": "0", "start": "1 -60 1", "stay": "1",
    "structure": "village_plains", "style": "{}", "suffix": '">"', "target": "@s", "targetDimension": "overworld",
    "targetObjective": "o", "targetPath": "a", "targetPos": "2 -60 2", "targets": "@s", "team": "red", "template": "igloo/top",
    "tests": "minecraft:always_pass", "testsPerRow": "1", "time": "10", "title": '"x"', "to": "3 -60 3", "tool": "mainhand",
    "untilFailed": "true", "value": "1", "var": "v", "vehicle": "@s", "viewers": "@s", "visible": "true", "volume": "1",
    "waypoint": "@s", "width": "3",
}

# Refused texts by parser. Each one is asked once for every argument of a command that has the parser.
WRONG = {
    "brigadier:bool": ["maybe", "1", "True"],
    "brigadier:integer": ["x", "1.5", "99999999999", "-", "1x"],
    "brigadier:long": ["x", "1.5"],
    "brigadier:float": ["x", "1e5", "1.2.3"],
    "brigadier:double": ["x", "1e5", "1.2.3"],
    "brigadier:string": ['"a', '"a\\b"', "!", '"a"b'],
    "minecraft:angle": ["x", "~x", "NaN"],
    "minecraft:block_pos": ["1", "1 2", "~ ^ 1", "1.5 2 3", "x 2 3", "1 2 ^", "~1.5 2 3"],
    "minecraft:block_predicate": ["nope", "#nope", "stone[", "stone[x=1]", "oak_log[axis=q]", "oak_log[axis=x,axis=y]", "oak_log[axis", "oak_log[axis=",
                                  "#logs[axis", "#logs[axis=x", "chest{", "STONE"],
    "minecraft:block_state": ["nope", "#logs", "stone[", "stone[x=1]", "oak_log[axis=q]", "oak_log[axis=x,axis=y]", "oak_log[axis", "oak_log[axis=",
                              "chest{", "chest{a:}", "STONE"],
    "minecraft:color": ["nope", "RED"],
    "minecraft:column_pos": ["1", "1.5 2", "x 1", "^ 1", "1 ^"],
    "minecraft:component": ["{", "{nope:1}", "[]", '"a'],
    "minecraft:dimension": ["nope", "A"],
    "minecraft:entity": ["@x", "@", "@a[", "@a[nope=1]", "@a[x]", "@a[x=]", "@a[limit=0]", "@a[sort=q]", "@e[type=nope]", "@a[distance=-1]",
                         "@a[gamemode=q]", "@a[level=-1]", "@a[x=1", "!", "nobody", "00000000-0000-0000-0000-000000000001",
                         "abcdefghijklmnopqrstu"],
    "minecraft:entity_anchor": ["head", "Eyes"],
    "minecraft:float_range": ["x", "2..1", ".."],
    "minecraft:function": ["A", "#nope:x", "nope"],
    "minecraft:game_profile": ["@x", "@e", "@e[type=cow]"],
    "minecraft:gamemode": ["nope", "1", "Creative"],
    "minecraft:hex_color": ["x", "12345", "GGGGGG"],
    "minecraft:int_range": ["x", "2..1", "..", "1.5", "1..2.5"],
    "minecraft:item_predicate": ["nope", "#nope", "stick[", "stick[nope=1]", "stick[damage", "stick[count=x]", "stick[damage=1", "stick[damage~", "STICK"],
    "minecraft:item_slot": ["nope", "armor.*", "container.99"],
    "minecraft:item_slots": ["nope", "container.99"],
    "minecraft:item_stack": ["nope", "#logs", "stick[", "stick[nope=1]", "stick[damage", "stick[damage=x]", "stick[damage=1", "stick[damage=1,damage=2]",
                             "stick[!damage=1]", "STICK"],
    "minecraft:loot_modifier": ["nope", "{", "{function:nope}", "A"],
    "minecraft:loot_predicate": ["nope", "{", "{condition:nope}", "A"],
    "minecraft:loot_table": ["nope", "{", "{pools:1}", "A"],
    "minecraft:nbt_compound_tag": ["{", "x", "{a:}", "{a 1}", "[]"],
    "minecraft:nbt_path": ["a[", "a..b", "[x]", "{", "a."],
    "minecraft:nbt_tag": ["{", "[", "[1,a]", "{a:}", "}"],
    "minecraft:objective": ["nope", "-!"],
    "minecraft:objective_criteria": ["nope", "minecraft.mined:nope", "minecraft.nope:stone"],
    "minecraft:operation": ["%", "==", "+"],
    "minecraft:particle": ["nope", "dust", "dust{}", "dust{color:1}", "flame{"],
    "minecraft:resource": ["nope", "A"],
    "minecraft:resource_key": ["nope", "A"],
    "minecraft:resource_location": ["A", "a:b:c"],
    "minecraft:resource_or_tag": ["nope", "#nope", "A"],
    "minecraft:resource_or_tag_key": ["nope", "#nope", "A"],
    "minecraft:resource_selector": ["nope", "A", "*nope*"],
    "minecraft:rotation": ["1", "x 1", "1 x", "^ 1"],
    "minecraft:score_holder": ["@x", "@a[", "@e[type=cow]"],
    "minecraft:scoreboard_slot": ["nope", "sidebar.team.nope"],
    "minecraft:style": ["{", "x", "{color:nope}"],
    "minecraft:swizzle": ["xx", "q", ""],
    "minecraft:team": ["nope", "!"],
    "minecraft:template_mirror": ["nope"],
    "minecraft:template_rotation": ["nope"],
    "minecraft:heightmap": ["nope", "WORLD_SURFACE"],
    "minecraft:time": ["x", "5x", "-1"],
    "minecraft:uuid": ["x", "1-2"],
    "minecraft:vec2": ["1", "x 1", "^ 1"],
    "minecraft:vec3": ["1", "1 2", "~ ^ 1", "x 2 3", "^ ~ ^"],
    "minecraft:dialog": ["nope", "{", "{type:nope}"],
}
# A greedy text takes anything.
TEXTS = ("minecraft:message",)


def children(node):
    return node.get("children", {}).items()


def literal(node):
    return node["type"] == "literal"


def greedy(node):
    return node.get("parser") in TEXTS or node.get("properties", {}).get("type") == "greedy"


def misreadings(tree, skip=(), value=None):
    """Lines of refused commands, grouped by root command: {root: [line, ...]}."""
    value = value or (lambda root, name, node: VALUES[name])
    groups = {}

    def walk(root, node, text, parents):
        said = groups.setdefault(root, [])
        below = [(name, child) for name, child in children(node)]
        if not node.get("executable"):
            said.append(f": {text}")
        if not greedy(node) and not any(greedy(child) for _, child in below):
            said += [f": {text} ", f": {text} %", f": {text}%"] if literal(node) else [f": {text} %"]
        for name, child in below:
            key = (parents[-1:], name, literal(child))
            if key in seen[root]:
                continue
            seen[root].add(key)
            if literal(child):
                walk(root, child, f"{text} {name}", (*parents, name))
                continue
            for wrong in () if greedy(child) else WRONG.get(child["parser"], ["%"]):
                if (child["parser"], name, wrong) not in seen[root]:
                    seen[root].add((child["parser"], name, wrong))
                    said.append(f": {text} {wrong}")
            if child.get("parser") == "minecraft:entity":
                limits = child["properties"]
                said += [f": {text} {many}" for many in
                         (["@a", "@e"] if limits["amount"] == "single" else []) + (["@e"] if limits["type"] == "players" else [])]
            low, high = (child.get("properties", {}).get(key) for key in ("min", "max"))
            for bound in ([low - 1] if low is not None else []) + ([high + 1] if high is not None else []):
                said.append(f": {text} {bound}")
            walk(root, child, f"{text} {value(root, name, child)}", (*parents, name))

    seen = {}
    for root, node in children(tree):
        if root not in skip and "redirect" not in node:
            seen[root] = set()
            walk(root, node, root, (root,))
    return groups


def paths(tree, skip=(), value=None):
    """{root: [[arguments as (name, text), ...], ...]} of every executable path."""
    found = {}

    def walk(root, node, parts):
        if node.get("executable"):
            found.setdefault(root, []).append(parts)
        for name, child in children(node):
            walk(root, child, [*parts, (name, None if literal(child) else child["parser"])])

    for root, node in children(tree):
        if root not in skip:
            walk(root, node, [(root, None)])
    return found
