# SPDX-License-Identifier: AGPL-3.0-only
"""Seed and copies per weapon and movement are in the definition. Spread is not seeded by /random.

Compare initial Motion minus the still mean with the actual final displacement and its
sign. A match adds that component of shooter velocity, zero leaves it out. A difference
between the moving and settled origins changes the launch position or the sampled turn.
Compare Rotation at launch and after the first flight tick.

One load per hand and release time. Index by measured turns since the last pre-use
sample and the using_item callback count (pull). The first nested charged_projectiles
and missing loose arrow date the transfer.
If they appear only at release, keep manual loading. A bolt, wear and used score on
the second use distinguish firing from a new draw. Inventory retains the outer slots.
"""
from probekit import ProbeError
from probekit.film import Film
from probekit.survival import Trial, action, dig, move, use, value

BOLT = ("Pos", "Motion", "Rotation", "crit", "weapon", "item")
LOADED = 'crossbow[charged_projectiles=[{id:"minecraft:arrow",count:1}]]'


def prepare(context):
    # A slow console or a late packet can change the draw length. Keep a second
    # clock that only runs while the server actually sees a crossbow in use.
    fields = ["Inventory"]
    if context.version.can("equipment_field"):
        fields.append("equipment")
    log = "data modify storage draw:log turns"
    store = "execute store result storage draw:log turns[-1]"
    context.film = Film(context.server, players={"alice": "Pos OnGround Inventory"})
    context.server.pack("draw", {
        "advancement:draw/pull.json": {
            "criteria": {"use": {"trigger": "minecraft:using_item",
                                 "conditions": {"item": {"items": "minecraft:crossbow"}}}},
            "rewards": {"function": "draw:pull"}},
        "function:draw/pull.mcfunction": "\n".join([
            "advancement revoke @s only draw:pull", "scoreboard players add @s pull 1",
            "execute if score @s pull matches 24..26 run function draw:save",
            "execute if score @s pull matches 40 run function draw:save"]) + "\n",
        "function:draw/save.mcfunction": "\n".join([
            f"{log} append value {{}}",
            *(f"{log}[-1].{field} set from entity @s {field}" for field in fields),
            *(f"{store}.{key} int 1 run scoreboard players get @s {key}" for key in ("pull", "fired", "broken"))]) + "\n"})


def run(context):
    server, settings = context.server, context.data["defaults"]
    trial = Trial(context, "alice", "watch", rate=60)
    alice = trial.players["alice"]
    server.setup("scoreboard objectives add fired minecraft.used:minecraft.crossbow",
                 "scoreboard objectives add broken minecraft.broken:minecraft.crossbow")

    def shot(bow, movement):
        server.setup("?kill @e[type=arrow]", "?clear alice", "tp alice 0.5 -60 0.5 0 0",
                     f"item replace entity alice weapon.mainhand with {'bow' if bow else LOADED}",
                     "item replace entity alice weapon.offhand with arrow 3")
        alice.rows()
        sprint = movement == "sprint"
        if bow:
            alice.use(0, 0)
            server.step(23)
        if sprint:
            alice.batch(action(alice, "start_sprinting"))
        x = {"left": .22, "right": .78}.get(movement, .5)
        y, z = (-59.58 if movement == "jump" else -60), (.78 if sprint else .5)
        trial.events()

        def act(t):
            if t == 0:
                alice.batch(move(x, y, z, y == -60), dig() if bow else use(alice))
                alice.request(op="settle")
            if t == 2 and sprint:
                alice.batch(action(alice, "stop_sprinting"))
            return trial.events("watch")
        frames = context.film.follow(4, act, lambda rows: [{key: row[key] for key in BOLT if key in row} for row in rows if "pickup" in row])
        if len(frames[-1][1]["bodies"]) != 1:
            raise ProbeError("expected one launch")
        return frames

    for weapon in ("bow", "crossbow"):
        for way in ("still", "sprint", "left", "right", "jump"):
            context.case(f"{weapon} {way}", lambda: [shot(weapon == "bow", way) for _ in range(settings["copies"])])

    server.setup("tick rate 10", "scoreboard objectives add pull dummy")

    def load(hand, length):
        main, off = ("arrow 3", "crossbow") if hand else ("crossbow", "arrow 3")
        server.setup("?kill @e[type=arrow]", "?clear alice", "tp alice 0.5 -60 0.5 0 0",
                     f"item replace entity alice weapon.mainhand with {main}",
                     f"item replace entity alice weapon.offhand with {off}",
                     "?data remove storage draw:log turns",
                     "scoreboard players set alice pull 0", "scoreboard players set alice fired 0", "scoreboard players set alice broken 0")
        presses = [[], [use(alice, hand)], *([[]] * (length - 1)), [dig()], [], [use(alice, hand)], [], [dig()]]
        path = trial.course(presses, ("Inventory",), scores=("fired", "broken", "pull"))
        path["callbacks"] = value(server.ask("data get storage draw:log turns"), optional=True) or []
        path["arrows"] = trial.entities("arrow", BOLT)
        return path

    for hand in (0, 1):
        for ticks in settings["draw"]:
            context.case(f"hand {hand} release after {ticks}", lambda: load(hand, ticks))
