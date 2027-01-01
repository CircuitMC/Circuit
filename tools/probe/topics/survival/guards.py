# SPDX-License-Identifier: AGPL-3.0-only
"""One block per row, all deterministic. The world is stopped and turns are stepped.

`/damage ... at` and `by` place the source, so one row isolates type, direction or amount.
"HurtTime" tells a wound that flashed from one inside the clock. Compare the second hit of
the "then" cases with the control without a shield: if the block had started the clock, the
second hit would have no damage packet. Wear is the shield's damage after the hit.
"""
from probekit.survival import Trial

TYPES = ("arrow", "bad_respawn_point", "cactus", "campfire", "cramming", "dragon_breath", "explosion", "falling_anvil",
         "falling_block", "falling_stalactite", "fireball", "fireworks", "generic", "hot_floor", "in_fire", "indirect_magic",
         "lava", "lightning_bolt", "mace_smash", "magic", "mob_attack", "mob_attack_no_aggro", "mob_projectile", "player_attack",
         "player_explosion", "sonic_boom", "spit", "sting", "sweet_berry_bush", "thorns", "thrown", "trident",
         "unattributed_fireball", "wind_charge", "wither_skull")


def run(context):
    server = context.server
    trial = Trial(context, "alice", "bob", rate=100)
    alice = trial.players["alice"]
    server.setup("gamerule naturalRegeneration false")

    def ready(guard=True, item="shield", warm=10, source="0.5 -60 3.5"):
        server.setup("?clear alice", "?kill @e[type=!player]", "effect give alice instant_health 1 9", "tp alice 0.5 -60 0.5 0 0",
                     "tp bob 20.5 -60 20.5", f"summon zombie {source} {{NoAI:1b,Tags:[\"foe\"],Silent:1b}}")
        server.step(25)
        if guard:
            server.setup(f"item replace entity alice weapon.offhand with {item}")
            server.step(2)
            trial.events()
            alice.use(0, 0, hand=1)
            server.step(warm)
        trial.events()

    def state():
        found = trial.data("alice", ("Health", "HurtTime", "Inventory"))
        gear = found.get("equipment") or {}
        shield = gear.get("offhand") or next((i for i in found["Inventory"] if i.get("Slot") == -106), None)
        return [found["Health"], found["HurtTime"], shield and shield.get("components", {}).get("minecraft:damage", 0)]

    def done():
        alice.request(op="settle")
        alice.send("block_dig", status=5, location={"x": 0, "y": 0, "z": 0}, face=0, sequence=0)
        server.step(1)

    def hit(amount, kind, where="by @e[tag=foe,limit=1]"):
        server.setup(f"?damage alice {amount} {kind} {where}".rstrip())
        now = state()
        events = [[key, {k: packet[k] for k in ("sourceTypeId", "entityStatus", "sound", "velocity") if k in packet}]
                  for key, packet in trial.events("alice")["alice"]
                  if key in ("damage_event", "entity_status", "sound_effect", "entity_sound_effect", "entity_velocity", "set_cooldown")]
        return [*now, events]

    def one(amount, kind, where="by @e[tag=foe,limit=1]", **given):
        ready(**given)
        row = hit(amount, kind, where)
        done()
        return row

    for kind in TYPES:
        context.case(f"type {kind}", lambda: [one(5, kind), one(5, kind, "at 0.5 -60 3.5"), one(5, kind, "")])
    context.case("amounts", lambda: [[amount, one(amount, "mob_attack")] for amount in
                                     (.5, 1, 2.5, 2.99, 3, 3.5, 4, 4.99, 5.5, 10.9, 40)])
    context.case("warm-up", lambda: [[warm, one(5, "mob_attack", warm=warm)] for warm in range(1, 8)])
    context.case("angles", lambda: [[place, one(5, "mob_attack", f"at {place}")] for place in
                                    ("3.5 -60 0.5", "3.5 -60 0.6", "3.5 -60 0.4", "-3.5 -60 0.5", "0.5 -60 -3.5", "3.5 -60 3.5",
                                     "3.5 -60 -0.5", "0.5 -50 0.5", "0.5 -50 1.5", "0.5 -60 0.5")])

    def then(first, second, wait, guard=True):
        ready(guard)
        rows = [hit(*first)]
        if wait:
            server.step(wait)
        rows.append(hit(*second))
        server.step(1)
        rows.append(hit(*second))
        done()
        return rows

    for guard in (True, False):
        for wait in (0, 1, 9, 10, 11):
            context.case(f"blocked then magic after {wait}, shield {guard}",
                         lambda: then((6, "mob_attack"), (4, "magic", ""), wait, guard))
        context.case(f"magic then blocked, shield {guard}", lambda: then((4, "magic", ""), (9, "mob_attack"), 1, guard))
    context.case("equal blocks in a row", lambda: then((6, "mob_attack"), (6, "mob_attack"), 0))

    def breaking(left):
        ready(item=f"shield[damage={336 - left}]")
        rows = [hit(6, "mob_attack")]
        server.step(1)
        rows.append([hit(6, "mob_attack"), trial.data("alice", ("Health",))])
        done()
        return rows

    for left in (1, 6, 7, 8):
        context.case(f"shield with {left} left", lambda: breaking(left))
    if context.version.can("equipment_field"):  # the release with the blocks_attacks component
        for name, parts in {"no delay": "block_delay_seconds:0", "late": "block_delay_seconds:1",
                            "half": 'damage_reductions:[{type:"mob_attack",base:0,factor:0.5,horizontal_blocking_angle:90}]',
                            "base": "damage_reductions:[{base:3,factor:0}]",
                            "narrow": "damage_reductions:[{base:0,factor:1,horizontal_blocking_angle:30}]",
                            "wear": "item_damage:{threshold:2,base:1,factor:2}", "empty": ""}.items():
            context.case(f"blocks_attacks {name}", lambda: [
                one(8, "mob_attack", item=f"stick[blocks_attacks={{{parts}}},max_damage=100,max_stack_size=1]", warm=3),
                one(8, "mob_attack", item=f"stick[blocks_attacks={{{parts}}},max_damage=100,max_stack_size=1]"),
                one(8, "mob_attack", "at 3.5 -60 3.5", item=f"stick[blocks_attacks={{{parts}}},max_damage=100,max_stack_size=1]")])
