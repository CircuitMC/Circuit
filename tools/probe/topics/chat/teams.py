# SPDX-License-Identifier: AGPL-3.0-only
"""Compare sender, teammate and outsider components including echoes with feedback off.
The block's own source and an execution as a player separate source naming from membership.
Health and correction packets distinguish friendly fire from collision. Check the roster and
team fields after travel and reconnect because a label can change without another spawn.
These clients are offline. They cannot test authenticated message history.
"""
import json

from probekit.views import BODY, CHAT, GROUND, View, check

KEEP = CHAT | BODY | {"teams", "scoreboard_team", "set_player_team", "player_info", "player_remove",
                      "position", "entity_velocity", "respawn"}


def run(context):
    server, view = context.server, View(context)
    people = [server.join(name, want=["player_info"]) for name in ("alice", "bob", "cara")]
    a, b, c = people
    server.setup("tick rate 100", "op alice", "team add red", "team join red alice", "team join red bob",
                 "team modify red color red", 'team modify red prefix {"text":"[A] ","color":"gold"}',
                 'team modify red suffix {"text":"!","color":"aqua"}', "tp alice 0.5 -60 0.5", "tp bob 2.5 -60 0.5",
                 "tp cara 0.5 -60 2.5")
    server.step(4)

    def read():
        return view.both(people, KEEP)

    context.case("roster", read)

    def talk(command, block):
        read()
        if block:
            server.setup("?setblock 0 -60 4 air", "setblock 0 -60 4 command_block{auto:1b,TrackOutput:1b,Command:" +
                         json.dumps(command) + "}")
        else:
            a.send("chat_command", command=command)
        server.step(3)
        result = {"heard": read()}
        if block:
            result["block"] = server.ask("data get block 0 -60 4")
        return result

    lines = ("msg alice self", "msg @a group", "tm hello", "teammsg more", "me waves", "say hello")
    for feedback in ("true", "false"):
        server.setup(f"gamerule sendCommandFeedback {feedback}")
        for command in lines:
            context.case(f"player {feedback} {command}", lambda: talk(command, False))
            context.case(f"block {feedback} {command}", lambda: talk(command, True))
        context.case(f"block as player {feedback}", lambda: talk("execute as alice run tm hello", True))
    server.setup("gamerule sendCommandFeedback true")

    def options(visible, collision, friendly):
        server.setup(f"team modify red nametagVisibility {visible}", f"team modify red collisionRule {collision}",
                     f"team modify red friendlyFire {friendly}", "team modify red prefix " + json.dumps(visible))
        result = [read()]
        for victim in (b, c):
            server.setup("tp bob 2.5 -60 0.5", "tp cara 0.5 -60 2.5", "tp alice 0.5 -60 0.5",
                         f"tp {victim.name} 1.2 -60 0.5", "effect give @a instant_health 1 4")
            server.step(22)
            a.send("position", x=.8, y=-60, z=.5, flags=GROUND)
            a.send("use_entity", target=victim.entity, mouse=1, sneaking=False)
            for _ in range(3):
                server.step()
                result.append(read())
            result.append(check(server, "data get entity alice Pos", f"data get entity {victim.name} Pos",
                                f"data get entity {victim.name} Health"))
        return result

    for visible, collision, friendly in (("always", "always", "true"), ("always", "always", "false"),
                                          ("never", "never", "false"), ("hideForOtherTeams", "pushOwnTeam", "false"),
                                          ("hideForOwnTeam", "pushOtherTeams", "false")):
        context.case(f"{visible} {collision} {friendly}", lambda: options(visible, collision, friendly))
    for level, y in (("the_nether", 150), ("overworld", -60)):
        server.setup("gamemode creative bob", f"execute in {level} run tp bob 2.5 {y} 0.5")
        server.step(4)
        context.case(level, read)
    b.quit()
    server.step(3)
    people[1] = server.join("bob", want=["player_info"])
    context.case("return", read)
    context.case("after return", lambda: talk("tm welcome", False))
