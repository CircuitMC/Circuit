# SPDX-License-Identifier: AGPL-3.0-only
"""One deterministic answer per case. Every modifier sits on an item in the component form.

"range" gives each attribute a bare read, three modifiers of each operation together and one
beyond either end of its range. Its packets say which attributes reach a client. "slots" puts
one stack with a modifier for each slot group into every slot. "equal ids" wears two items
whose modifiers share an id. The remaining cases compare one action with and without the
attribute. Falls give health, digs the turn the block goes, blows the velocity packets and
steps the corrections of the server.
"""
from probekit.survival import Trial, move, respawn

PLAYER = ("armor", "armor_toughness", "attack_damage", "attack_knockback", "attack_speed", "block_break_speed",
          "block_interaction_range", "burning_time", "camera_distance", "entity_interaction_range",
          "explosion_knockback_resistance", "fall_damage_multiplier", "flying_speed", "follow_range", "gravity",
          "jump_strength", "knockback_resistance", "luck", "max_absorption", "max_health", "mining_efficiency",
          "movement_efficiency", "movement_speed", "oxygen_bonus", "safe_fall_distance", "scale", "sneaking_speed",
          "spawn_reinforcements", "step_height", "submerged_mining_speed", "sweeping_damage_ratio", "tempt_range",
          "water_movement_efficiency", "waypoint_receive_range", "waypoint_transmit_range")
SLOTS = ("weapon.mainhand", "weapon.offhand", "armor.head", "armor.chest", "armor.legs", "armor.feet")
GROUPS = ("any", "mainhand", "offhand", "hand", "feet", "legs", "chest", "head", "armor", "body")


def entry(key, amount, operation="add_value", slot="any", name="t:one"):
    return f'{{type:"{key}",id:"{name}",amount:{amount}d,operation:"{operation}",slot:"{slot}"}}'


def item(*entries, kind="stick"):
    return f"{kind}[attribute_modifiers=[{','.join(entries)}]]"


def run(context):
    server = context.server
    trial = Trial(context, "alice", "bob", rate=60)
    alice, bob = trial.players["alice"], trial.players["bob"]
    known = set(context.reports.names("attribute").values())
    server.setup("gamerule naturalRegeneration false", "time set midnight")

    def reset():
        server.setup("?clear alice", "?clear bob", "?effect clear alice", "?effect clear bob",
                     "effect give alice instant_health 1 9", "effect give bob instant_health 1 9")
        server.step(25)
        trial.events()

    def packets(name="alice"):
        return [entry for entry in trial.packets(trial.players[name].rows(), ("entity_update_attributes",))
                if entry[0] == "entity_update_attributes"]

    def read(key):
        return server.ask(f"attribute alice {key} get")

    def extent(key):
        reset()
        result = {"bare": read(key)}
        for label, entries in {
                "three": (entry(key, 0.25, name="t:a"), entry(key, 0.5, "add_multiplied_base", name="t:b"),
                          entry(key, 0.125, "add_multiplied_total", name="t:c")),
                "high": (entry(key, 1e9),), "low": (entry(key, -1e9),)}.items():
            packets()
            packets("bob")
            server.setup(f"item replace entity alice weapon.mainhand with {item(*entries)}")
            server.step(3)
            result[label] = {"value": read(key), "alice": packets(), "bob": packets("bob")}
        server.setup("?clear alice")
        server.step(3)
        result["after"] = {"value": read(key), "alice": packets()}
        return result

    for key in PLAYER:
        if key in known:
            context.case(f"range {key}", lambda: extent(key))

    def places(group):
        reset()
        result = {}
        for slot in SLOTS:
            server.setup(f"item replace entity alice {slot} with {item(entry('luck', 3, slot=group))}")
            server.step(2)
            result[slot] = read("luck")
            server.setup(f"item replace entity alice {slot} with air")
            server.step(2)
        return result

    for group in GROUPS:
        context.case(f"slot {group}", lambda: places(group))

    def shared(first, second):
        reset()
        result = []
        for slot, amount in (("armor.head", first), ("armor.feet", second), ("armor.head", None), ("armor.feet", None)):
            what = "air" if amount is None else item(entry("luck", amount))
            server.setup(f"item replace entity alice {slot} with {what}")
            server.step(2)
            result.append([slot, amount, read("luck")])
        return result

    context.case("equal ids", lambda: [shared(3, 5), shared(5, 3)])

    def defaults(piece):
        reset()
        server.setup(f"item replace entity alice weapon.mainhand with {piece}")
        server.step(3)
        return {key: read(key) for key in ("attack_damage", "attack_speed", "luck", "armor")}

    for piece in ("iron_sword", "iron_sword[attribute_modifiers=[]]", "iron_sword[!attribute_modifiers]",
                  "iron_sword[attribute_modifiers=[" + entry("luck", 2) + "]]", "iron_chestplate"):
        context.case(f"held {piece}", lambda: defaults(piece))

    def fall(height, *entries):
        reset()
        if entries:
            server.setup(f"item replace entity alice weapon.offhand with {item(*entries)}")
        server.setup(f"tp alice 0.5 {height - 60} 0.5")
        server.step(65)
        packets()
        y = height - 60
        while y > -60:
            y = max(-60, y - .9)
            alice.batch(move(.5, y, .5, y == -60))
        server.step(2)
        found = {"health": trial.data("alice", ("Health",))["Health"]}
        if found["health"] <= 0:
            respawn(alice)
        return found

    for height in (4, 5, 9, 12):
        context.case(f"fall {height}", lambda: fall(height))
        for amount in (-1, -.5, .25, 1):
            context.case(f"fall {height} multiplier {amount}", lambda: fall(height, entry("fall_damage_multiplier", amount)))
        for amount in (-3, 2.5, 20):
            context.case(f"fall {height} safe {amount}", lambda: fall(height, entry("safe_fall_distance", amount)))
    context.case("fall 9 safe 1.5 multiplier 0.35",
                 lambda: fall(9, entry("fall_damage_multiplier", .35), entry("safe_fall_distance", 1.5)))

    def dig(tool, block, *entries, effect=None):
        reset()
        server.setup(f"setblock 0 -60 2 {block}", "tp alice 0.5 -60 0.5 0 40",
                     f"item replace entity alice weapon.mainhand with {tool}")
        if entries:
            server.setup(f"item replace entity alice weapon.offhand with {item(*entries)}")
        if effect:
            server.setup(f"effect give alice {effect} 60 1")
        server.step(3)
        trial.events()
        place = {"location": {"x": 0, "y": -60, "z": 2}, "face": 1, "sequence": 1}
        alice.batch(["block_dig", {"status": 0, **place}], ["block_dig", {"status": 2, **place}])
        start = trial.clock()
        while trial.clock() - start < 400:
            if "Test passed" in " ".join(server.ask("execute if block 0 -60 2 air")):
                return {"turns": trial.clock() - start}
        server.setup("setblock 0 -60 2 air")
        return {"turns": None}

    for amount in (None, -.5, 1, 4, -1):
        entries = () if amount is None else (entry("block_break_speed", amount),)
        context.case(f"dig stone block_break_speed {amount}", lambda: dig("wooden_pickaxe", "stone", *entries))
    context.case("dig stone mining_efficiency 10", lambda: dig("wooden_pickaxe", "stone", entry("mining_efficiency", 10)))
    context.case("dig stone by hand mining_efficiency 10", lambda: dig("stick", "stone", entry("mining_efficiency", 10)))

    def blow(*entries, guard=(), sprint=False):
        reset()
        server.setup("tp alice 0.5 -60 0.5 0 0", "tp bob 0.5 -60 2.5 180 0")
        if entries:
            server.setup(f"item replace entity alice weapon.offhand with {item(*entries)}")
        if guard:
            server.setup(f"item replace entity bob weapon.offhand with {item(*guard)}")
        server.step(25)
        alice.batch(move(.5, -60, .5, True))
        bob.batch(move(.5, -60, 2.5, True))
        if sprint:
            alice.send("entity_action", entityId=alice.entity, actionId=3 if context.version.form("sneaking") == "entity_action"
                       else 1, jumpBoost=0)
        server.step(1)
        trial.events()
        alice.send("use_entity", target=bob.entity, mouse=1, sneaking=False)
        alice.request(op="settle")
        server.step()
        return {"health": trial.data("bob", ("Health",))["Health"],
                "events": [e for e in trial.events("bob")["bob"] if e[0] == "entity_velocity"]}

    context.case("blow", lambda: blow())
    for amount in (.5, 1, 3):
        context.case(f"blow attack_knockback {amount}", lambda: blow(entry("attack_knockback", amount)))
    context.case("blow attack_damage 3.5", lambda: blow(entry("attack_damage", 3.5)))
    context.case("blow attack_damage -1", lambda: blow(entry("attack_damage", -1)))
    for amount in (.5, 1):
        context.case(f"blow against knockback_resistance {amount}",
                     lambda: blow(guard=(entry("knockback_resistance", amount),)))
    context.case("blow against armor 10.9 toughness 3.5",
                 lambda: blow(entry("attack_damage", 9), guard=(entry("armor", 10.9, name="t:a"),
                                                                entry("armor_toughness", 3.5, name="t:b"))))

    def step(height, amount):
        reset()
        server.setup(f"item replace entity alice weapon.offhand with "
                     f"{item(entry('step_height', amount)) if amount is not None else 'air'}",
                     "fill 3 -60 0 4 -58 0 air", "tp alice 2.4 -60 0.5 270 0")
        server.setup(*([f"setblock 3 -60 0 {'stone' if height >= 1 else 'stone_slab'}",
                        f"setblock 4 -60 0 {'stone' if height >= 1 else 'stone_slab'}"]
                       + (["setblock 3 -59 0 stone_slab", "setblock 4 -59 0 stone_slab"] if height == 1.5 else [])))
        server.step(3)
        trial.events()
        alice.batch(move(2.6, -60, .5, True))
        alice.batch(move(3.1, -60 + height, .5, True))
        server.step(2)
        found = trial.events("alice")["alice"]
        where = trial.data("alice", ("Pos",))["Pos"]
        server.setup("fill 3 -60 0 4 -58 0 air", "tp alice 0.5 -60 0.5")
        return {"pos": where, "corrections": [e for e in found if e[0] == "position"]}

    for height in (.5, 1, 1.5):
        for amount in (None, -.6, .4, 1):
            context.case(f"step {height} step_height {amount}", lambda: step(height, amount))

    def burn(amount):
        reset()
        server.setup("tp alice 0.5 -60 0.5")
        if amount is not None:
            server.setup(f"item replace entity alice weapon.offhand with {item(entry('burning_time', amount))}")
        server.step(3)
        server.setup("setblock 0 -60 0 lava")
        server.step(1)
        server.setup("setblock 0 -60 0 air")
        server.step(1)
        found = trial.data("alice", ("Fire",))
        server.setup("setblock 0 -60 0 water")
        server.step(2)
        server.setup("setblock 0 -60 0 air")
        return found

    for amount in (None, -.5, 1, -1):
        context.case(f"lava burning_time {amount}", lambda: burn(amount))

    def healthy(amount):
        reset()
        rows = []
        for given in (amount, None):
            what = "air" if given is None else item(entry("max_health", given))
            server.setup(f"item replace entity alice weapon.offhand with {what}")
            server.step(2)
            before = trial.data("alice", ("Health",))["Health"]
            server.setup("effect give alice instant_health 1 9")
            server.step(3)
            rows.append([given, before, trial.data("alice", ("Health",))["Health"],
                         [e for e in trial.events("alice")["alice"] if e[0] == "update_health"]])
        return rows

    for amount in (10, -15.5, 1e6):
        context.case(f"max_health {amount}", lambda: healthy(amount))

    def tall(amount):
        reset()
        server.setup("fill -1 -60 4 2 -57 7 air", "tp alice 0.5 -60 0.5 0 0", "tp bob 0.5 -60 5.5",
                     f"item replace entity bob weapon.offhand with {item(entry('scale', amount)) if amount is not None else 'air'}")
        server.step(30)
        alice.batch(move(.5, -60, .5, True))
        rows = []
        for height in (.2, 1, 1.7, 1.9, 3.4, 3.7):
            server.setup("?kill @e[type=arrow]", f"summon arrow 0.5 {-60 + height} 3.5 {{Motion:[0d,0d,1d],NoGravity:1b,damage:0.1d}}",
                         "effect give bob instant_health 1 9")
            server.step(12)
            rows.append([height, len(trial.entities("arrow", ("Pos",)))])
        server.setup("?kill @e[type=arrow]")
        return {"arrows left": rows, "metadata": [e for e in trial.events("bob")["bob"] if e[0] == "position"]}

    for amount in (None, 1, -.5):
        context.case(f"arrows at scale {amount}", lambda: tall(amount))
