# SPDX-License-Identifier: AGPL-3.0-only
"""Alice gains and loses experience in several ways while bob watches. Each row lists the score and the
experience that the server saves for alice, and the entity data and the experience packets both were sent.
"""
import time

from probekit.bare import Bare, Packets, f64


def run(context):
    server = context.server
    packets = Packets(context.reports)
    server.setup("fill -3 -61 -3 12 -61 12 stone", "difficulty normal")
    alice, bob = (Bare(server, packets, name) for name in ("alice", "bob"))
    server.clients += [alice, bob]
    alice.send("move_player_pos", f64(.5, -60, .6) + b"\1")
    server.setup("?tp bob 4.5 -60 4.5", "?gamemode creative bob")

    def shown(*commands, wait=.3):
        begins = [len(alice.rows), len(bob.rows)]
        server.setup(*(f"?{command}" for command in commands))
        time.sleep(wait)
        rows = {}
        for client, begin in zip((alice, bob), begins):
            client.fence()
            rows[client.name] = [[name, fields.hex()] for _, name, fields in client.rows[begin:]
                                 if name in ("set_entity_data", "set_experience", "player_combat_kill")]
        rows["saved"] = [server.ask(f"data get entity alice {path}")[0].split(": ")[-1] for path in ("Score", "XpTotal", "XpLevel", "XpP")]
        return rows

    orb = 'summon experience_orb 0.5 -60 0.6 {{Value:{0}s,Count:{1}}}'
    mending = '{"minecraft:mending":1}' if context.version.can("test_blocks") else '{levels:{"minecraft:mending":1}}'
    cases = (("nothing", ()), ("ten points", ("xp add alice 10 points",)), ("no points", ("xp add alice 0 points",)),
             ("two levels", ("xp add alice 2 levels",)), ("less points", ("xp add alice -4 points",)),
             ("far less points", ("xp add alice -1000 points",)), ("set points", ("xp set alice 5 points",)),
             ("set levels", ("xp set alice 7 levels",)), ("an orb", (orb.format(7, 1),)), ("three merged orbs", (orb.format(3, 3),)),
             ("mending", (f"item replace entity alice weapon.mainhand with diamond_hoe[damage=100,enchantments={mending}]", orb.format(11, 1))),
             ("kept by a death", ("item replace entity alice weapon.mainhand with air", "gamerule keepInventory true", "kill alice")))
    for name, commands in cases:
        context.case(name, lambda: shown(*commands, wait=1.5 if "orb" in str(commands) or "kill" in str(commands) else .3))

    def respawn():
        alice.send("client_command", b"\0")
        alice.send("move_player_pos", f64(.5, -60, .6) + b"\1")

    respawn()
    context.case("after the kept death", lambda: shown(wait=1))
    context.case("five points", lambda: shown("xp add alice 5 points"))
    context.case("lost by a death", lambda: shown("gamerule keepInventory false", "kill alice", wait=1.5))
    respawn()
    context.case("after the lost death", lambda: shown(wait=1))
    context.case("largest", lambda: shown("xp add alice 2147483647 points"))
    context.case("beyond the largest", lambda: shown("xp add alice 10 points"))
    context.case("creative", lambda: shown("gamemode creative alice", "xp add alice 10 points"))
