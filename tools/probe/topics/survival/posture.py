# SPDX-License-Identifier: AGPL-3.0-only
"""One attempt at each reach, repeated spread trials per aim as stated in the definition.

Check observer pose and flags at the action before interpreting a refusal. Compare
the last usable distance, hand and target for each pose. Low-only hits or missed
high bolts change the victim box. Lower launch origins change the eye offset.
Pickup distances measure height above the feet or horizontal offset from the center.
Only count an embedded arrow disappearing with an inventory gain as pickup.
A pose ending before the action or a collision on the way is a control, not a miss.
Compare spin onset, lift, impacts, equipment and the turn the glide or spin ends
with world time running and stopped. The full inventory tests in-place retention.
"""
from probekit import ProbeError
from probekit.survival import Trial, action, dig, enchant, full, move, passed

BOLT = 'crossbow[charged_projectiles=[{id:"minecraft:arrow",count:1}]]'
STATE = ("Pos", "Motion", "Health", "OnGround", "FallFlying", "Inventory")
ARROW = ("Pos", "Motion", "Rotation", "inGround", "shake", "pickup")


def run(context):
    server = context.server
    trial = Trial(context, "alice", "bob", "watch", rate=40)
    alice, bob = trial.players["alice"], trial.players["bob"]
    trident = "trident[" + enchant(context.version, "riptide", 3) + "]"
    server.setup("gamerule naturalRegeneration false", "weather rain", "tp watch 5.5 -47 2.5")
    server.step(160)

    def prepare_pose(pose, stack="air", build=(), crowded=False):
        server.setup("?kill @e[type=!player]", "tp alice 8.5 -60 0.5", "tp bob 10.5 -60 0.5",
                     "?clear alice", "?clear bob", "?fill -2 -50 -1 2 -45 9 air",
                     "effect give alice instant_health 1 8", *build)
        server.step(23)
        server.setup("?kill @e[type=item]", "tp alice 0.5 -48 0.5 0 0",
                     f"item replace entity alice weapon.mainhand with {stack}")
        if pose in ("stand", "crawl", "ground"):
            server.setup("setblock 0 -49 0 stone")
        if crowded:
            server.setup(*full("alice"))
        glide = pose in ("glide", "glide spin")
        if glide:
            server.setup("item replace entity alice armor.chest with elytra")
        if "spin" in pose or pose == "ground":
            server.setup(f"item replace entity alice weapon.offhand with {trident}")
        server.step(2)
        trial.events()
        alice.batch(move(.5, -48.01 if glide else -48, .5, pose in ("stand", "crawl", "ground")))
        if pose == "crawl":
            server.setup("setblock 0 -47 0 stone")
        if glide:
            alice.batch(action(alice, "start_fall_flying"))
        server.step(2)
        if "spin" in pose or pose == "ground":
            alice.use(0, 0, hand=1)
            server.step(12)
            return [dig()]
        return []

    def reach(pose, task, distance):
        animal = task in ("attack", "feed")
        stack = {"feed": "wheat 3", "attack": "iron_sword", "shoot": BOLT}.get(task, "air")
        build = [f"setblock 0 -49 {distance} stone", f"setblock 0 -48 {distance} stone_button[face=floor]"] if task == "use" else []
        if task.startswith("pickup"):
            build = ["fill 0 -48 1 0 -46 2 stone"]
        if task == "incoming":
            build = [f"tp bob 0.5 {-49.52 + distance} 5.5 180 0", f"item replace entity bob weapon.mainhand with {BOLT}"]
        release = prepare_pose(pose, stack, build)
        if animal:
            server.setup(f"summon cow 0.5 -48 {distance + .5} {{NoAI:1b,NoGravity:1b}}")
            server.step(2)
            target = next((p["entityId"] for k, p in trial.events("alice")["alice"]
                           if k == "spawn_entity" and p["type"] == "cow"), None)
            if target is None:
                raise ProbeError("no cow in reach trial")
        if release:
            alice.batch(*release)
            alice.request(op="settle")
        before = trial.data("alice", STATE)
        if animal:
            alice.send("use_entity", target=target, mouse=int(task == "attack"), hand=0, sneaking=False)
        elif task == "use":
            alice.use_on(0, -48, distance)
        elif task.startswith("pickup"):
            y, z = (-47.7, .5 + distance) if task == "pickup horizontal" else (-48 + distance, 1.25)
            server.setup(f"summon arrow 0.5 {y} {z} {{inGround:1b,shake:0b,pickup:1b,NoGravity:1b}}")
        elif task == "shoot":
            alice.use(0, 0)
        else:
            bob.use(180, 0)
            bob.request(op="settle")
        alice.request(op="settle")
        result = {"before": before, "launch": trial.entities("arrow", ARROW)}
        for tick in range(1, 4):
            server.step()
            result[str(tick)] = {"arrows": trial.entities("arrow", ARROW), **trial.data("alice", STATE)}
        if animal:
            result["cow"] = trial.data("@e[type=cow,limit=1]", ("Health", "InLove"), ("InLove",))
        if task == "use":
            result["pressed"] = passed(server.ask(f"execute if block 0 -48 {distance} stone_button[powered=true]"))
        return {**result, "events": trial.events()}

    for pose in ("stand", "crawl", "glide", "spin"):
        for task, distances in (("attack", (3.3, 3.6, 4.4, 4.6)), ("feed", (3.3, 3.6, 4.4, 4.6)),
                                ("use", (4, 5, 6)), ("pickup horizontal", (1.549, 1.55, 1.551)),
                                ("pickup vertical", (.3, 1.099, 1.1, 1.101, 2.299, 2.3, 2.301)),
                                ("shoot", (0,)), ("incoming", (.35, 1.35))):
            copies = context.data["defaults"]["copies"] if task in ("incoming", "shoot") else 1
            for d in distances:
                context.case(f"{pose} {task} {d}", lambda: [reach(pose, task, d) for _ in range(copies)])

    def spin(pose, live, wall, crowded):
        build = ["fill -1 -49 1 1 -44 1 stone"] if wall else []
        release = prepare_pose(pose, build=build, crowded=crowded)
        path = [release, *([[move(.5, -48, .7, wall=True)]] if wall else [[]]), *([[]] * 23)]
        ready = {"held": trial.data("alice", STATE), "events": trial.events()}
        if live:
            server.setup("tick unfreeze")
        try:
            return {"ready": ready, **trial.course(path, STATE)}
        finally:
            if live:
                server.freeze()

    for live in (False, True):
        for pose in ("ground", "spin", "glide spin"):
            for wall, full_bag in ((False, False), (True, False), (False, True)):
                context.case(f"Riptide {pose} live {live} wall {wall} full {full_bag}", lambda: spin(pose, live, wall, full_bag))
