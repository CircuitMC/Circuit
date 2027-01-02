# SPDX-License-Identifier: AGPL-3.0-only
"""What the server makes of a rider's input on a steered mount.

The client decides where a steered mount goes, so each case sends places itself: steps within reach, steps into a wall, a
leap too long and steps without control of the mount. Compare the places in the saved data with the `move_vehicle`
corrections. Then the actions: a charged jump, the dash of a camel, sprinting, the stick of a pig or strider with its wear,
a cooldown and a kick when the mount cannot be steered. `bob` watches. Seed 1729.
"""
from probekit.film import Film, tagged
from probekit.scene import HEARD, RIDING, packets, vehicle
from probekit.stage import Stage

MOUNTS = {
    "horse": ("saddle", None), "donkey": ("saddle", None), "mule": ("saddle", None), "skeleton_horse": ("saddle", None), "zombie_horse": ("saddle", None),
    "camel": ("saddle", None), "llama": (None, None), "pig": ("saddle", "carrot_on_a_stick"), "strider": ("saddle", "warped_fungus_on_a_stick")}


def prepare(context):
    context.film = Film(context.server, players={"alice": "Pos Motion SelectedItem"})


def run(context):
    s = context.server
    s.setup("tick rate 100")
    stage = Stage(context, "alice", "bob")
    alice, bob = stage.players.values()

    def ride(kind, saddled=True, lure=True, age=0):
        stage.clear((.5, -3.5), (4.5, 1.5))
        gear, stick = MOUNTS[kind]
        s.setup("gamemode spectator bob", "tp bob 4.5 -54 1.5")
        old = not context.version.can('happy_ghast')
        data = f"{'Saddle:1b,' if saddled and old and stick else ''}Tame:1b,Age:{age},Silent:1b,attributes:[{{id:movement_speed,base:0.2}},{{id:jump_strength,base:0.7}}]"
        s.setup(f"summon {kind} .5 -60 .5 {{Tags:[mount],{data}}}")
        s.step(1)   # Circuit finds a body one tick after it was summoned
        mount = "@e[tag=mount,limit=1]"
        if gear and saddled and not (old and stick):
            s.setup(f"item replace entity {mount} {'horse.saddle' if old else 'saddle'} with {gear}")
        if stick and lure:
            stage.hold("alice", stick)
        s.step(2)
        s.setup(f"ride alice mount {mount}")
        s.step(1)
        alice.rows()
        bob.rows()

    def told():
        return {"rider": packets(context, alice.rows(), RIDING + HEARD + ("set_cooldown",)),
                "observer": packets(context, bob.rows(), RIDING + HEARD)}

    def follow(ticks, act):
        return context.film.follow(ticks, act, lambda rows: tagged(rows, "Pos Motion Rotation OnGround Health equipment LastPoseTick"))

    def walk(kind, **options):
        ride(kind, **options)

        def step(t):
            now = told()
            if t < 8:
                vehicle(alice, .5, -60, .5 + .25 * (t + 1))
            elif t == 9:
                vehicle(alice, .5, -60, 40.5)
            elif t == 11:
                s.setup("fill -3 -60 4 3 -57 4 stone")
            elif t == 12:
                vehicle(alice, .5, -60, 5.5)
            elif t == 14:
                vehicle(alice, .5, -58.5, 2.5)
            return now
        return follow(20, step)
    for kind in MOUNTS:
        context.case(f"{kind}, steps", lambda: walk(kind))
        if kind != "llama":
            context.case(f"{kind} without a saddle, steps", lambda: walk(kind, saddled=False))
    for kind in ("pig", "strider"):
        context.case(f"{kind} without the lure, steps", lambda: walk(kind, lure=False))

    def act(kind, action, power):
        ride(kind)

        def step(t):
            now = told()
            if t in (1, 6, 70):
                alice.send("entity_action", entityId=alice.entity, actionId=action, jumpBoost=power)
                alice.request(op="settle")
            if t == 3 and action == "start_riding_jump":
                alice.send("entity_action", entityId=alice.entity, actionId="stop_riding_jump", jumpBoost=0)
                alice.request(op="settle")
            return now
        return follow(76 if kind == "camel" else 12, step)
    for kind in ("horse", "donkey", "skeleton_horse", "camel", "llama", "pig"):
        for power in (0, 45, 90, 100):
            context.case(f"{kind} jumps with {power}", lambda: act(kind, "start_riding_jump", power))
    for kind in ("horse", "camel"):
        context.case(f"{kind} sprints", lambda: act(kind, "start_sprinting", 0))

    def lure(kind, wear):
        ride(kind)
        stick = MOUNTS[kind][1]
        stage.hold("alice", f"{stick}[damage={wear}]")
        s.step(1)
        alice.rows()

        def step(t):
            now = told()
            if t in (1, 3, 5):
                alice.send("use_item", hand=0, sequence=t, rotation={"x": 0, "y": 0})
                alice.request(op="settle")
            return now
        return follow(10, step)
    for kind, wear, last in (("pig", 0, 25), ("strider", 0, 100)):
        for damage in (wear, last - 8, last - 7, last - 1):
            context.case(f"{kind}, stick at {damage}", lambda: lure(kind, damage))
