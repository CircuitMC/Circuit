# SPDX-License-Identifier: AGPL-3.0-only
"""Each item by itself, all deterministic. Packets keep their order within a client.

Discs: "world" holds the record events and "says" the action bar. The comparator's level
identifies the disc, and a "double" inserts the same disc again. Songs are long, so their
ends are not waited for, except for the shortest. The debug stick works for operators in
creative mode, shows its property and value in the action bar and sends the new state. A bundle's contents are compared after each click.
"""
from probekit.survival import Trial

BUNDLES = ("bundle", "white_bundle", "black_bundle")
CLICKED = ("oak_stairs[facing=east]", "oak_log[axis=x]", "redstone_wire", "repeater[facing=west]", "stone",
           "oak_fence[north=true]", "chest[facing=north]", "oak_door[half=lower]", "note_block", "water")


def run(context):
    server = context.server
    trial = Trial(context, "alice", "bob", rate=100)
    alice = trial.players["alice"]
    server.setup("tp bob 3.5 -60 3.5")

    def clean(mode="survival"):
        server.setup("?clear alice", f"?gamemode {mode} alice", "?fill -1 -60 1 4 -57 5 air", "?kill @e[type=item]",
                     "tp alice 0.5 -60 0.5 0 0")
        server.step(5)
        trial.events()

    def seen(names=("world_event", "action_bar", "system_chat", "sound_effect", "set_cooldown", "game_state_change")):
        return {who: [e for e in events if e[0] in names] for who, events in trial.events().items()}

    def block():
        return server.ask("data get block 0 -60 2")

    discs = sorted(name for name in trial.items.values() if name.startswith("music_disc_"))

    def level():
        return server.ask("data get block 1 -60 2 OutputSignal")

    def record(disc):
        clean()
        server.setup("setblock 0 -60 2 jukebox", "setblock 1 -60 2 comparator[facing=west]",
                     f"item replace entity alice weapon.mainhand with {disc}")
        server.step(2)
        alice.use_on(0, -60, 2, face=2)
        server.step(4)
        rows = [{"put": seen(), "data": block(), "level": level(), "held": trial.data("alice", ("Inventory",))["Inventory"]}]
        server.setup(f"item replace entity alice weapon.mainhand with {disc}")
        server.step(1)
        alice.use_on(0, -60, 2, face=2)
        server.step(4)
        rows.append({"double": seen(), "data": block(), "level": level(),
                     "items": trial.entities("item", ("Item", "Motion", "PickupDelay"))})
        return rows

    for disc in discs:
        context.case(f"disc {disc}", lambda: record(disc))

    def shortest():
        clean()
        server.setup("setblock 0 -60 2 jukebox", "setblock 1 -60 2 comparator[facing=west]", "?setblock 0 -61 2 stone",
                     "item replace entity alice weapon.mainhand with music_disc_11")
        server.step(2)
        alice.use_on(0, -60, 2, face=2)
        rows = []
        for turn in range(0, 1600, 20):
            server.step(20)
            found = [e for who in seen().values() for e in who]
            if found or turn in (0, 1580):
                rows.append([turn + 20, found, block(), level()])
        return rows

    context.case("the end of a song", shortest)

    def broken():
        clean()
        server.setup("setblock 0 -60 2 jukebox", "item replace entity alice weapon.mainhand with music_disc_13")
        server.step(2)
        alice.use_on(0, -60, 2, face=2)
        server.step(3)
        first = seen()
        server.setup("setblock 0 -60 2 air destroy")
        server.step(2)
        return [first, seen(), trial.entities("item", ("Item",))]

    context.case("a jukebox broken while it plays", broken)

    def stick(block, mode, sneak):
        clean(mode)
        server.setup(f"setblock 0 -60 2 {block}", "item replace entity alice weapon.mainhand with debug_stick")
        server.step(2)
        trial.events()
        place = {"location": {"x": 0, "y": -60, "z": 2}, "face": 2}
        rows = []
        for act in ("use", "use", "hit", "hit", "use"):
            if sneak:
                alice.sneak(True)
            if act == "use":
                alice.use_on(0, -60, 2, face=2)
            else:
                alice.sequence += 1
                alice.send("block_dig", status=0, sequence=alice.sequence, **place)
            server.step(1)
            if sneak:
                alice.sneak(False)
            kind = block.partition("[")[0]
            rows.append([act, seen(("system_chat", "action_bar", "block_change", "multi_block_change", "sound_effect"))["alice"], server.ask(f"execute if block 0 -60 2 {kind}"),
                         trial.data("alice", ("Inventory",))["Inventory"]])
        return rows

    context.case("debug stick without permission", lambda: stick(CLICKED[0], "creative", False))
    server.setup("op alice")
    for block_ in CLICKED:
        for sneak in (False, True):
            context.case(f"debug stick on {block_}, sneaking {sneak}", lambda: stick(block_, "creative", sneak))
    context.case("debug stick in survival", lambda: stick(CLICKED[0], "survival", False))
    context.case("debug stick in adventure mode", lambda: stick(CLICKED[0], "adventure", False))
    server.setup("deop alice")

    def bundle(kind, contents, turns):
        clean()
        server.setup(f"item replace entity alice weapon.mainhand with {kind}[bundle_contents=[{contents}]]")
        server.step(2)
        trial.events()
        alice.use(0, 0)
        rows = []
        for turn in range(turns):
            server.step(1)
            held = trial.data("alice", ("Inventory",))["Inventory"]
            if not rows or held != rows[-1][1]:
                rows.append([turn + 1, held])
        alice.send("block_dig", status=5, location={"x": 0, "y": 0, "z": 0}, face=0, sequence=0)
        server.step(1)
        return {"turns": rows, "seen": seen(), "items": trial.entities("item", ("Item", "Motion", "PickupDelay"))}

    three = '{id:"stone",count:5},{id:"stick",count:3},{id:"ender_pearl",count:2}'
    for kind in BUNDLES:
        context.case(f"{kind} emptied by use", lambda: bundle(kind, three, 45))
    context.case("an empty bundle used", lambda: bundle("bundle", "", 20))

    def clicks(first, steps):
        """Slot 36 has the bundle and slot 37 the other stack."""
        clean()
        server.setup(f"item replace entity alice hotbar.0 with {first}")
        rows = []
        for button, slot, stack in steps:
            if stack is not None:
                server.setup(f"item replace entity alice hotbar.1 with {stack}")
            alice.click(0, slot, button=button)
            alice.request(op="settle")
            rows.append([button, slot, trial.data("alice", ("Inventory",))["Inventory"],
                         seen(("sound_effect", "entity_sound_effect", "set_slot", "set_cursor_item"))["alice"]])
        alice.click(0, -999)
        alice.close(0)
        server.step(2)
        return rows

    def bag(contents=""):
        return f"bundle[bundle_contents=[{contents}]]"

    for name, first, steps in (
            ("picked up over a stack", bag(), [(0, 36, None), (0, 37, "stone 40"), (0, 37, "stone 40"), (1, 38, None)]),
            ("a stack put in by the cursor", bag(), [(0, 37, "stone 40"), (0, 36, None), (0, 37, "ender_pearl 8"), (0, 36, None)]),
            ("full", bag('{id:"stone",count:64}'), [(0, 37, "dirt"), (0, 36, None), (1, 36, None)]),
            ("weights", bag('{id:"ender_pearl",count:8}'), [(0, 37, "iron_sword"), (0, 36, None), (0, 37, "stone 64"), (0, 36, None)]),
            ("nested", bag('{id:"stone",count:10}'), [(0, 37, bag('{id:"dirt",count:20}')), (0, 36, None), (1, 36, None)]),
            ("shulker box", bag(), [(0, 37, "shulker_box"), (0, 36, None)]),
            ("merging", bag('{id:"stone",count:10},{id:"dirt",count:3}'), [(0, 37, "stone 5"), (0, 36, None), (1, 36, None)])):
        context.case(f"bundle {name}", lambda: clicks(first, steps))

    def held(item):
        clean()
        server.setup(f"item replace entity alice weapon.mainhand with {item}", "setblock 0 -60 2 lodestone")
        server.step(2)
        trial.events()
        alice.use(0, 0)
        server.step(2)
        alice.use_on(0, -60, 2, face=2)
        server.step(2)
        return [trial.data("alice", ("Inventory",))["Inventory"], seen()["alice"]]

    for item in ("recovery_compass", "compass", "clock", "echo_shard", "knowledge_book[recipes=[\"stick\"]]", "nether_star", "heart_of_the_sea"):
        context.case(f"using {item.partition('[')[0]}", lambda: held(item))
