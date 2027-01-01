# SPDX-License-Identifier: AGPL-3.0-only
"""One named cow per tag form, in parallel. Both holders leave through the same portal.

Check name, stack and leash before departure. If the cow follows, there was no
separation. If the leash disappears, compare the timing and dimension of the lead
drop with the holder's departure and return. Compare the uninterrupted control
with a restart after 99 separated world ticks. Use the restart gap to account for
time before the new server accepts tick freeze. A delayed drop after reload can
distinguish a reset timer from preserved separation time.
"""
from probekit import ProbeError
from probekit.survival import Trial, restart

COWS = {"cow": ("UUID", "Tags", "Pos", "CustomName", "leash", "Leash", "PersistenceRequired"),
        "item": ("UUID", "Item", "Pos", "Age")}


def run(context):
    server = context.server
    trial = Trial(context, "alice", "bob", "watch", rate=100)
    server.setup("gamerule doMobLoot false", "fill -3 -60 2 5 -60 4 oak_fence",
                 "setblock 0 -60 3 air", "setblock 3 -60 3 air")

    def state():
        return {"home": trial.snapshot(COWS), "away": trial.snapshot(COWS, "the_end")}

    def one(save):
        server.setup("tick rate 100", "?kill @e[type=!player]", "?fill -1 -60 0 4 -60 0 air", "tp watch 4.5 -57 5.5")
        server.step(320)
        result = {}
        for name, x in (("alice", 0), ("bob", 3)):
            client = trial.players[name]
            label = context.version.text("Bess")
            lore = ",lore=[" + context.version.text("Home") + "]" if name == "bob" else ""
            server.setup(f"?clear {name}", f"tp {name} {x}.5 -60 1.5 0 0",
                         f"item replace entity {name} weapon.mainhand with name_tag[custom_name={label}{lore}] 2",
                         f"item replace entity {name} weapon.offhand with lead 2")
            server.step(3)
            client.rows()
            server.setup(f"summon cow {x}.5 -60 3.5 {{PersistenceRequired:1b,Tags:[{name}]}}")
            server.step(2)
            targets = [p["entityId"] for key, p in trial.events(name)[name] if key == "spawn_entity" and p["type"] == "cow"]
            if not targets:
                raise ProbeError("no cow to name")
            for hand in (0, 1):
                client.send("use_entity", mouse=0, target=targets[-1], hand=hand, sneaking=False)
                client.request(op="settle")
            result[name] = trial.data(name, ("Inventory",))
        result["before"] = state()
        trial.events()
        server.setup("setblock 0 -60 0 end_portal", "setblock 3 -60 0 end_portal",
                     "tp alice 0.5 -60 0.5", "tp bob 3.5 -60 0.5")
        for _ in range(40):
            server.step()
            locations = [trial.data(name, ("Dimension",))["Dimension"] for name in ("alice", "bob")]
            if locations == ["minecraft:the_end"] * 2:
                break
        else:
            raise ProbeError(f"portal did not transfer both players: {locations}")
        result["exit"] = state()
        first = server.game_time()
        rows = []
        for t in range(99):
            server.step()
            rows.append(trial.snapshot(COWS, mark=t))
        result["separated"] = trial.timeline(rows, "watch")
        result["elapsed"] = server.game_time() - first
        if save:
            restart(server)
            result["elapsed on reload"] = server.game_time() - first
            trial.players = {name: server.join(name) for name in ("watch", "alice", "bob")}
            server.setup("tick rate 100")
        result["next"] = []
        for _ in range(10):
            result["next"].append(state())
            server.step()
        server.setup("execute in minecraft:overworld run tp alice 0.5 -60 1.5",
                     "execute in minecraft:overworld run tp bob 3.5 -60 1.5")
        server.step(25)
        return {**result, "returned": state(), "events": trial.events()}

    for save in (False, True):
        context.case(f"separated with restart {save}", lambda: one(save))
