# SPDX-License-Identifier: AGPL-3.0-only
"""Track leash owner and motion alongside both viewers' links. Compare an adult
horse and boat with a foal to separate four-point towing from ordinary tension.
A drop with no owner is a break, a changed owner a transfer. Seed 1729, one
independent attachment per length and interruption, with eight ticks of pull.
"""
from probekit.film import Film, tagged
from probekit.scene import HEARD, RIDING, load, packets, portal
from probekit.stage import Stage


def prepare(context):
    context.film = Film(context.server, players={"alice": "Inventory FallFlying"})


def run(context):
    s = context.server
    s.setup("tick rate 100")
    stage = Stage(context, "alice", "bob")
    alice, bob = stage.players.values()
    load(s, "the_nether", -16, -16, 15, 15)
    s.setup("execute in minecraft:the_nether run fill -6 63 -6 10 74 8 air", *portal(0, 64, 1, "the_nether", 6))

    def tow(kind, end):
        stage.clear((.5, .5), (4.5, -2.5))
        s.setup("gamemode spectator bob", "?execute in minecraft:the_nether run kill @e[tag=load]",
                "?execute in minecraft:the_nether run kill @e[tag=tug]")
        load_id = stage.summon("horse" if kind == "foal" else kind, -1.5, -60, 1.5,
                               "NoGravity:1b,Tags:[load]" + (",Age:-24000" if kind == "foal" else ""))
        tug = stage.summon("happy_ghast", 3.5, -60, 1.5, "NoGravity:1b,Tags:[tug]")
        stage.hold("alice", "lead 2")
        s.step(2)
        cargo, holder = stage.id(load_id), stage.id(tug)

        def act(target, sneak=False):
            alice.sneak(sneak)
            alice.send("use_entity", target=target, mouse=0, hand=0, sneaking=sneak)
            alice.sneak(False)
            alice.request(op="settle")

        def follow(ticks):
            return context.film.follow(
                ticks, lambda t: {"seen": [packets(context, c.rows(), RIDING + HEARD) for c in (alice, bob)]},
                lambda rows: {**tagged([row for row in rows if "Item" not in row], "Pos Motion leash PortalCooldown"),
                              "drops": [row["Item"] for row in rows if "Item" in row]})

        def state():
            return follow(0)[0][1]

        act(cargo)
        result = {"player": state()}
        stage.hold("alice", "air")
        if end == "fence":
            s.setup("setblock 0 -60 -2 oak_fence")
            alice.use_on(0, -60, -2, face=3)
            alice.request(op="settle")
            s.step()
            rows = alice.rows()
            knot = next((p["entityId"] for way, name, p in rows if name == "spawn_entity"
                         and stage.kinds[p["type"]] == "leash_knot"), None)
            result["fence"] = [packets(context, rows, RIDING), state()]
            if knot is not None:
                act(knot)
                result["untied"] = state()
        if end == "rocket":
            stage.hold("alice", "elytra", "armor.chest")
            stage.hold("alice", "firework_rocket 2")
            s.setup("tp alice 0.5 -56 0.5")
            alice.rows()
            alice.send("position", x=.5, y=-56.1, z=.5, flags={"onGround": False, "hasHorizontalCollision": False})
            alice.send("entity_action", entityId=alice.entity, actionId="start_fall_flying", jumpBoost=0)
            alice.request(op="settle")
            result["glide"] = state()
            alice.use(0, 0)
            alice.request(op="settle")
        else:
            act(holder, True)
            result["transfer"] = state()
            if isinstance(end, int):
                s.setup(f"tp {tug} {end - 1.5} -60 1.5")
            elif end.startswith("shear"):
                stage.hold("alice", "shears")
                act(cargo if end == "shear load" else holder)
            elif end == "death":
                s.setup(f"kill {tug}")
            elif end == "portal":
                s.setup(*portal(0, -60, 1, size=6))
            elif end == "unload":
                s.setup("forceload remove all", "tp @a 512.5 -60 0.5")
                for c in (alice, bob):
                    c.look(0, 0)
                s.step(400)
                result["away"] = s.ask("execute if loaded 0 -60 0")
                s.load(-16, -16, 31, 31)
                s.setup("tp alice 0.5 -60 0.5", "tp bob 4.5 -60 -2.5")
        result["after"] = follow(8)
        return result

    for kind in ("oak_boat", "horse", "foal"):
        for end in (6, 10, 12, 16, 17, "shear load", "shear holder", "fence", "rocket", "death", "unload", "portal"):
            context.case(f"{kind} {end}", lambda: tow(kind, end))
