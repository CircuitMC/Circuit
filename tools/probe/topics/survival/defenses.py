# SPDX-License-Identifier: AGPL-3.0-only
"""World seed and repetitions per condition in the definition. One totem pair per timing.

Shield trials log the attacker's name and victim's personal clock from advancement
callbacks. Sort trials by actual gap, not requested gap. Compare wear, raised flag,
cooldown and damage. A lost second block only after rejoining means use state and
cooldown have different lifetimes. Missing callbacks cannot establish exact spacing.

For Thorns the sword hits Bob directly, Alice by sweep. Compare retaliation, wear,
deaths and equipment drops in packet order within each viewer. A dead victim that
retaliates needs a post-hit path even after lethal damage. For totems, compare equal
and stronger second hits. A second pop only on an increase points to hurt cooldown.
Compare effects before, between and after pops. The three adjacent delays bracket
the regeneration pulse. Locate it in the health and duration history of the control.
"""
from probekit.survival import Trial, dig, enchant, move, respawn, value

BODY = ("Health", "Inventory", "AbsorptionAmount", "active_effects")


def prepare(context):
    files = {
        "advancement:fight/hit.json": {"criteria": {"hit": {"trigger": "minecraft:player_hurt_entity"}},
                                       "rewards": {"function": "fight:hit"}},
        "function:fight/hit.mcfunction": "\n".join([
            "advancement revoke @s only fight:hit",
            "data modify storage fight:log hits append value {}",
            'execute if entity @s[name=bob] run data modify storage fight:log hits[-1].by set value "bob"',
            'execute if entity @s[name=eve] run data modify storage fight:log hits[-1].by set value "eve"',
            "execute store result storage fight:log hits[-1].turn int 1 run scoreboard players get alice turns"]) + "\n",
        "function_tag:minecraft/tick.json": {"values": ["fight:gate"]},
        "function:fight/gate.mcfunction": "\n".join([
            "execute if score #pulse delay matches 1.. run function fight:read",
            "execute if score #pulse delay matches 1.. run scoreboard players remove #pulse delay 1",
            "execute if score #pulse delay matches 0 run function fight:again",
            "execute if score #pulse delay matches -2 run function fight:pulse"]) + "\n",
    }
    fields = (*BODY, "equipment") if context.version.can("equipment_field") else BODY

    def snapshot(key):
        return [f"data modify storage fight:log {key}.{field} set from entity alice {field}" for field in fields]

    files["function:fight/read.mcfunction"] = "\n".join([
        "data modify storage fight:log turns append value {}",
        "data modify storage fight:log turns[-1].health set from entity alice Health",
        "data modify storage fight:log turns[-1].effects set from entity alice active_effects"]) + "\n"
    files["function:fight/again.mcfunction"] = "\n".join([
        "scoreboard players set #pulse delay -1", *snapshot("pulse"), "damage alice 100 generic", *snapshot("last")]) + "\n"
    for key, after in (("equal", "damage alice 50 generic"), ("greater", "damage alice 100 generic"),
                       ("pulse", "scoreboard players operation #pulse delay = #wait delay")):
        files[f"function:fight/{key}.mcfunction"] = "\n".join([
            "damage alice 50 generic", *snapshot("first"), after, *snapshot("second")]) + "\n"
    context.server.pack("fight", files)


def run(context):
    server, settings = context.server, context.data["defaults"]
    trial = Trial(context, "alice", "bob", "eve", "watch", rate=80)
    server.setup("gamerule naturalRegeneration false", "scoreboard objectives add delay dummy", "spawnpoint alice 5 -60 5")

    def body(name):
        return trial.data(name, BODY, ("active_effects",))

    def ready(keep=False):
        server.setup(f"gamerule keepInventory {str(keep).lower()}", "?kill @e[type=!player]",
                     "tp alice 0.5 -60 0.5 0 0", "tp bob 0.5 -60 2.5 180 0", "tp eve 1.5 -60 2.5 180 0",
                     "?clear alice", "?clear bob", "?clear eve", "?effect clear @a",
                     "effect give @a instant_health 1 9", "?data remove storage fight:log hits")
        server.step(110)

    def shield(delay):
        ready()
        alice, axe, sword = (trial.players[name] for name in ("alice", "bob", "eve"))
        server.setup("item replace entity alice weapon.offhand with shield",
                     "item replace entity bob weapon.mainhand with iron_axe",
                     "item replace entity eve weapon.mainhand with iron_sword")
        server.step(25)
        trial.events()
        alice.use(0, 0, hand=1)
        server.step(10)
        initial = {"raised": trial.events(), "before": body("alice")}
        server.setup("tick rate 10")
        try:
            start = trial.clock()
            axe.send("use_entity", target=alice.entity, mouse=1, sneaking=False)
            axe.request(op="settle")
            if delay == "reconnect":
                initial["before leaving"] = trial.events()
                alice.quit()
                server.step(2)
                alice = trial.players["alice"] = server.join("alice")
                alice.use(0, 0, hand=1)
                server.step(6)
            elif delay:
                trial.clock()
            sword.send("use_entity", target=alice.entity, mouse=1, sneaking=False)
            sword.request(op="settle")
        finally:
            server.setup("tick rate 80")
        hits = value(server.ask("data get storage fight:log hits"), optional=True) or []
        for hit in hits:
            hit["turn"] -= start
        result = {**initial, "callbacks": hits, "after": body("alice"), "events": trial.events()}
        alice.batch(dig())
        return result

    for delay in (0, 1, "reconnect"):
        context.case(f"shield second blow {delay}", lambda: [shield(delay) for _ in range(settings["pairs"])])

    def sweep(keep):
        ready(keep)
        alice, eve = trial.players["alice"], trial.players["eve"]
        thorn = enchant(context.version, "thorns", 7)
        server.setup("tp alice 1.3 -60 2.5", "tp eve 0.5 -60 0.5 0 0", "damage alice 19 generic",
                     f"item replace entity alice armor.chest with leather_chestplate[{thorn}]",
                     "item replace entity eve weapon.mainhand with iron_sword["
                     + enchant(context.version, "sweeping_edge", 3) + "]")
        eve.rows()
        eve.batch(move(.5, -60, .5, True))
        server.step(25)
        before = body("alice")
        trial.events()
        eve.send("use_entity", target=trial.players["bob"].entity, mouse=1, sneaking=False)
        eve.request(op="settle")
        server.step()
        states = {name: body(name) for name in ("alice", "bob", "eve")}
        result = {"before": before, "after": states, "drops": trial.drops(), "events": trial.events()}
        if states["alice"]["Health"] <= 0:
            respawn(alice)
            result["returned"] = body("alice")
        return result

    for keep in (True, False):
        context.case(f"Thorns keep inventory {keep}", lambda: [sweep(keep) for _ in range(settings["sweeps"])])

    def totems(key, delay=0):
        ready()
        server.setup("item replace entity alice weapon.mainhand with totem_of_undying",
                     "item replace entity alice weapon.offhand with totem_of_undying",
                     "effect give alice absorption 60 1", "effect give alice poison 60",
                     *(f"?data remove storage fight:log {part}" for part in ("first", "second", "pulse", "last", "turns")))
        server.step(3)
        trial.events()
        before = body("alice")
        server.setup(f"scoreboard players set #wait delay {delay}",
                     "scoreboard players set #pulse delay -2" if key == "pulse" else f"function fight:{key}",
                     "tick unfreeze")
        try:
            trial.turns(34)
        finally:
            server.freeze()
        result = {"before": before, "log": value(server.ask("data get storage fight:log")),
                  "after": body("alice"), "events": trial.events()}
        if result["after"]["Health"] <= 0:
            respawn(trial.players["alice"])
        return result

    for key in ("equal", "greater"):
        context.case(f"two lethal hits {key}", lambda: totems(key))
    for delay in (24, 25, 26, 30):
        context.case(f"second hit after {delay} turns", lambda: totems("pulse", delay))
