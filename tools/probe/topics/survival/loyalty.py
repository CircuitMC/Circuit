# SPDX-License-Identifier: AGPL-3.0-only
"""One real throw per phase and interruption. The wall covers spread. Copies and seed for contention in JSON.

Count embedded ticks from the first inGround sample. Negative z velocity identifies
the return. An early return can preclude the fifth embedded tick. Preserve that
outcome instead of moving the interruption. Compare UUID, owner and drops through
reunion. Vanishing, a loose stack, a stranded projectile and a return imply different
ownership checks. In contention distinguish a full player blocking the next player
from a successful transfer. Compare remaining projectiles and actual slot capacity.
"""
from probekit import ProbeError
from probekit.survival import Trial, dig, enchant, full, respawn

SHOT = ("UUID", "Owner", "Pos", "Motion", "Rotation", "inGround", "shake", "DealtDamage", "pickup", "item")
GROUPS = {"trident": SHOT, "item": ("UUID", "Item", "Pos", "Motion", "PickupDelay")}


def run(context):
    server, settings = context.server, context.data["defaults"]
    trial = Trial(context, "alice", "bob", "watch", rate=100)
    server.setup("fill -3 -60 16 3 -55 16 stone", "spawnpoint alice 0 -60 0",
                 "execute in minecraft:the_nether run forceload add 0 0")
    spear = "trident[" + enchant(context.version, "loyalty", 3) + "]"

    def reset():
        server.setup("?kill @e[type=!player]", "?clear alice", "?clear bob", "tp alice 0.5 -60 0.5 0 0",
                     "tp bob 8.5 -60 0.5", "?execute in minecraft:the_nether run kill @e[type=trident,distance=0..]")
        server.step(4)
        trial.events()

    def thrown(when, how):
        reset()
        alice = trial.players["alice"]
        server.setup(f"item replace entity alice weapon.mainhand with {spear}")
        alice.use(0, 0)
        server.step(15)
        alice.batch(dig())
        alice.request(op="settle")
        rows, embedded, acted = [], 0, None
        for t in range(settings["ticks"]):
            row = trial.snapshot(GROUPS, mark=t)
            rows.append(row)
            if not row["trident"]:
                if not t:
                    raise ProbeError("no trident launched")
                if acted is not None and t < acted + 4:
                    server.step()
                    continue
                break
            shot = row["trident"][0]
            embedded = embedded + 1 if shot.get("inGround") else 0
            if acted is None and (when == "before" or when == "embedded" and embedded == 5 or
                                  when == "return" and shot["Motion"][2] < 0):
                acted = t
                if how == "death":
                    server.setup("kill alice")
                elif how == "logout":
                    alice.quit()
                elif how == "nether":
                    server.setup("execute in minecraft:the_nether run tp alice 0.5 120 0.5")
                elif how == "full":
                    server.setup(*full("alice"))
            server.step()
        result = {"acted": acted, **trial.timeline(rows, "watch"), "away": trial.snapshot(GROUPS)}
        if acted is not None:
            if how == "death":
                respawn(alice)
            elif how == "logout":
                trial.players["alice"] = server.join("alice")
            elif how == "nether":
                result["nether"] = trial.snapshot(GROUPS, "the_nether")
                server.setup("execute in minecraft:overworld run tp alice 0.5 -60 0.5")
            elif how == "full":
                result["full"] = trial.data("alice", ("Inventory",))
                server.setup("item replace entity alice hotbar.0 with air")
        server.step(35)
        return {**result, "after": trial.snapshot(GROUPS), **trial.data("alice", ("Inventory", "Dimension"))}

    context.case("uninterrupted", lambda: thrown("before", "none"))
    for phase in ("before", "embedded", "return"):
        for event in ("death", "logout", "nether", "full"):
            context.case(f"{event} {phase}", lambda: thrown(phase, event))

    def compete(kind, first, together):
        reset()
        second = "bob" if first == "alice" else "alice"
        server.setup(*full(first), *full(second, 1))
        arrow = kind == "arrow"
        if not arrow:
            server.setup(f"item replace entity {second} hotbar.0 with trident[!max_damage,max_stack_size=3] 2")
        count = 1 if arrow or together else 3
        stack = context.version.item(kind, 1 if not together else 3, {} if arrow else {"!max_damage": "{}", "max_stack_size": "3"})
        stack = stack.replace("minecraft:!max_damage", "!minecraft:max_damage")
        server.setup(*(f"summon {kind} 0.5 -59.5 16.01 {{inGround:1b,pickup:1b,shake:0b,item:{stack}}}" for _ in range(count)))
        server.step(10)

        def state():
            return {"projectiles": trial.entities(kind, SHOT),
                    **{name: trial.data(name, ("Inventory",)) for name in ("alice", "bob")}}
        before = state()
        server.setup(f"tp {first} 0.2 -60 15.5", f"tp {second} 0.8 -60 15.5")
        rows = [state()]
        for _ in range(3):
            server.step()
            rows.append(state())
        return {"before": before, "contact": rows, "events": trial.events()}

    for kind, together in (("arrow", False), ("trident", False), ("trident", True)):
        for first in ("alice", "bob"):
            context.case(f"{kind} stack {together} full {first}",
                         lambda: [compete(kind, first, together) for _ in range(settings["copies"])])
