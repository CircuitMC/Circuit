# SPDX-License-Identifier: AGPL-3.0-only
"""One straightened piercing shot per history. The other shots repeat with spread as stated in JSON.

Count killed_by_arrow callbacks at each impact. Credit for two victims only on a
short lane means older kills expire. A late two-victim callback when a different
source killed the first survivor means impact history is reevaluated. Compare the
two-species criterion separately. Require two hits before drawing conclusions.
For potion shots compare the first active duration with the no-scale control and
the recovered stack with the loose original. Scaling on recovery alone affects
item retention. Scaling on hit changes the duration rule for that ammunition.
"""
from probekit import ProbeError
from probekit.stage import entity_is, trackers
from probekit.survival import Trial, dig, enchant, value

FLIGHT = {"arrow": ("UUID", "Pos", "Motion", "item", "weapon", "Owner", "PierceLevel", "inGround", "shake"),
          "cow": ("Health", "active_effects", "Pos", "DeathTime"), "pig": ("Health", "DeathTime", "Pos")}


def prepare(context):
    context.server.pack("stage", trackers(
        killed=("player_killed_entity", {}), single=("killed_by_arrow", {}),
        double=("killed_by_arrow", {"victims": [entity_is(), entity_is()]}),
        kinds=("killed_by_arrow", {"unique_entity_types": {"min": 2}})))


def run(context):
    server = context.server
    trial = Trial(context, "alice", "watch", rate=100)
    alice = trial.players["alice"]
    server.setup("gamerule doMobLoot false", "fill -2 -60 9 2 -56 9 stone")
    server.load(-16, 32, 31, 95)

    def ready():
        server.setup("?kill @e[type=!player]", "?clear alice", "tp alice 0.5 -60 0.5 0 0")
        server.step(22)
        server.setup("?data remove storage stage:log e")
        trial.events()

    def shoot(bow):
        alice.use(0, 0)
        if bow:
            server.step(23)
            alice.batch(dig())
        alice.request(op="settle")
        if not trial.entities("arrow", FLIGHT["arrow"]):
            raise ProbeError("no arrow fired")

    def pierce(distance, first):
        ready()
        health = 1 if first == "killed" else 100
        server.setup("summon cow 0.5 -59.1 4.5 {NoAI:1b,NoGravity:1b,"
                     f'attributes:[{{id:"minecraft:max_health",base:100}}],Health:{health}f}}',
                     f"summon pig 0.5 -59 {distance}.5 {{NoAI:1b,NoGravity:1b,Health:1f}}",
                     "item replace entity alice weapon.mainhand with crossbow[charged_projectiles=[{id:arrow}],"
                     + enchant(context.version, "piercing", 4) + "]")
        server.step(2)
        start = server.game_time()
        shoot(False)
        server.setup("data merge entity @e[type=arrow,limit=1] {Motion:[0d,0d,3d],NoGravity:1b}")
        rows = []
        for t in range(35):
            if t == 4 and first == "other":
                server.setup("damage @e[type=cow,limit=1] 500 generic_kill")
            rows.append(trial.snapshot(FLIGHT, mark=t))
            server.step()
        events = value(server.ask("data get storage stage:log e"), optional=True) or []
        for event in events:
            event["t"] -= start
        return {"criteria": events, **trial.timeline(rows)}

    def potions(bow, kind, scale, target):
        ready()
        extra = f",potion_duration_scale={scale}f" if scale else ""
        arrow = f"{kind}[potion_contents=swiftness{extra}]"
        server.setup("item replace entity alice weapon.mainhand with " + ("bow" if bow else "crossbow"),
                     f"item replace entity alice weapon.offhand with {arrow}")
        if target:
            server.setup('summon cow 0.5 -59.1 4.5 {NoAI:1b,NoGravity:1b,attributes:[{id:"minecraft:max_health",base:100}],Health:100f}')
        initial = trial.data("alice", ("Inventory",))
        if not bow:
            alice.use(0, 0)
            server.step(30)
            alice.batch(dig())
            alice.request(op="settle")
        shoot(bow)
        rows = []
        for t in range(13):
            rows.append(trial.snapshot(FLIGHT, mark=t))
            server.step()
        if not target:
            server.setup("tp alice 0.5 -60 8.5")
            server.step(5)
        return {"initial": initial, **trial.timeline(rows), "remaining": trial.snapshot(FLIGHT),
                "held": trial.data("alice", ("Inventory",))}

    for weapon in ("bow", "crossbow"):
        for kind in ("arrow", "tipped_arrow"):
            for scale in (None, .5, 2):
                for target in (True, False):
                    context.case(f"{weapon} {kind} scale {scale} target {target}",
                                 lambda: [potions(weapon == "bow", kind, scale, target)
                                          for _ in range(context.data["defaults"]["copies"])],
                                 ["potion_duration_scale"] if scale else [])

    server.setup("fill -2 -60 9 2 -56 9 air")
    for lane in (8, 74):
        for status in ("killed", "survives", "other"):
            if lane == 8 and status == "other":
                continue
            context.case(f"piercing to {lane} first {status}", lambda: pierce(lane, status))
