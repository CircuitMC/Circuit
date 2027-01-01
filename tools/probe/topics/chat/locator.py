# SPDX-License-Identifier: AGPL-3.0-only
"""Compare the receivers at two and four columns. A replacement rather than a move
marks a precision boundary. Bearing changes accumulate or reset against the last sent
angle. Compare the base and effective ranges to distinguish concealment from a reset.
A vanished icon after death, End return or restart dates its lifetime. Creature re-entry
separates ordinary tracking from locator eligibility.
"""
from probekit.scene import BODY, CHAT, GROUND, View, check, wire

KEEP = BODY | CHAT | {"waypoint", "tracked_waypoint", "update_waypoint", "position", "respawn",
                      "entity_update_attributes", "game_state_change"}


def run(context):
    server, view = context.server, View(context)

    def join():
        players = [server.join(name) for name in ("alice", "bob", "cara")]
        server.setup("tick rate 100", "tp bob 0.5 -60 0.5", "tp cara 0.5 -60 0.5")
        for player, radius in zip(players[1:], (2, 4)):
            wire(player, "client_information", b"\x05en_us" + bytes([radius, 0, 1, 127, 1, 0, 1, 0]))
        server.step(4)
        return players

    def state():
        return {"peers": view.both(players, KEEP), **check(server, "waypoint list", "data get entity alice Dimension",
                "data get entity alice Pos", *(f"attribute alice waypoint_{key}_range {action}get"
                for key in ("transmit", "receive") for action in ("", "base ")))}

    def after(*commands, ticks=3):
        server.setup(*commands)
        server.step(ticks)
        return state()

    players = join()

    def walk():
        result = []
        # Cross the block boundary and the distance measured from the viewer's center.
        for anchor, steps in ((47, [(x, .5) for x in (47.99, 48, 48.01, 48.49, 48.5, 48.51)]),
                              (63, [(x, .5) for x in (63.99, 64, 64.01, 64.49, 64.5, 64.51)]),
                              (332, [(332.49, .5), (332.5, .5), (332.51, .5)]),
                              (512, [(512.5, .5), (512.5, 4.75), (512.5, 5.0)])):
            server.setup(f"tp alice {anchor}.5 -60 0.5")
            server.step(4)
            result.append(view.both(players, KEEP))
            for x, z in steps:
                players[0].send("position", x=x, y=-60, z=z, flags=GROUND)
                server.step()
                result.append([x, z, view.both(players, KEEP), server.ask("data get entity alice Pos")])
        return result

    context.case("resolution", walk)
    context.case("spectator", lambda: after("tp alice 4.5 -60 0.5", "gamemode spectator alice"))
    context.case("spectator viewer", lambda: after("gamemode spectator bob"))
    context.case("viewer returns to creative", lambda: after("gamemode creative bob"))
    context.case("creative", lambda: after("gamemode creative alice"))

    def death(keep):
        result = [after("gamemode survival alice", f"gamerule keepInventory {keep}", "spawnpoint alice 4 -60 0",
                        "attribute alice waypoint_transmit_range base set 72", "attribute alice waypoint_receive_range base set 42",
                        "waypoint modify alice color hex aabbcc", "waypoint modify alice style set bowtie"),
                  after("kill alice")]
        players[0].send("client_command", actionId="perform_respawn")
        server.step(5)
        return [*result, state()]

    for keep in ("false", "true"):
        context.case(f"death {keep}", lambda: death(keep))
    context.case("before restart", lambda: after("attribute alice waypoint_transmit_range base set 72",
                 "attribute alice waypoint_receive_range base set 42", "waypoint modify alice color hex aabbcc",
                 "waypoint modify alice style set bowtie"))
    server.stop()
    server.start()
    server.freeze()
    players = join()
    context.case("after restart", state)
    for level, y in (("the_nether", 150), ("overworld", -60), ("the_end", 90)):
        context.case(level, lambda: after("gamemode creative alice", f"execute in {level} run tp alice 4.5 {y} 0.5", ticks=10))
    context.case("exit portal", lambda: after("execute in the_end run setblock 4 90 0 end_portal", ticks=10))
    players[0].send("client_command", actionId="perform_respawn")
    server.step(5)
    context.case("after credits", state)
    server.setup("execute in overworld run tp alice 4.5 -60 0.5")
    cow = "@e[type=cow,limit=1]"
    for initial in (False, True):
        effects = ',active_effects:[{id:"minecraft:invisibility",duration:1200}]' if initial else ""
        context.case(f"cow {initial}", lambda: after("?kill @e[type=cow]", "summon cow 8.5 -60 0.5 {NoAI:1b" + effects + "}",
                     f"attribute {cow} waypoint_transmit_range base set 72"))
        if not initial:
            context.case("apply invisibility", lambda: after(f"effect give {cow} invisibility 60"))
        context.case(f"clear {initial}", lambda: after(f"?effect clear {cow}"))
        server.setup("?forceload remove all", "tp @a 1000.5 -60 0.5")
        for player in players:
            player.look(0, 0)
        server.step(400)
        context.case(f"away {initial}", lambda: [state(), server.ask("execute if loaded 8 -60 0")])
        context.case(f"return {initial}", lambda: after("tp @a 0.5 -60 0.5", ticks=15))
