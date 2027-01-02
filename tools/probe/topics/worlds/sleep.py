# SPDX-License-Identifier: AGPL-3.0-only
"""Three residents, a spectator and a Nether resident. The smallest successful group for
each percentage gives the rounding rule and electorate. A skipped night after a loss shows
when the vote locks in. Log actual SleepTimer values before the intervention, rather than
assuming packet arrival on a particular tick. The first light tick and weather packets date
the wake. A missing intervention marker means the requested boundary was never reached.
"""
from probekit.scene import load
from probekit.views import BODY, CHAT, View, check

RESIDENTS = ("alice", "bob", "cara")
ACTIONS = ("kill bob", "gamemode spectator bob", "setblock 3 -60 4 air", "kick bob")
KEEP = BODY | CHAT | {"game_state_change", "position", "update_time", "respawn"}


def prepare(context):
    log = "data modify storage night:log rows"
    lines = [f"{log} append value {{}}", "execute store result storage night:log rows[-1].day int 1 run time query daytime",
             "execute store result storage night:log rows[-1].tick int 1 run time query gametime",
             'execute store success storage night:log rows[-1].rain byte 1 run execute if predicate {condition:"minecraft:weather_check",raining:true}']
    for who in RESIDENTS:
        lines.append(f"{log}[-1].{who} set from entity {who} SleepTimer")
    for i, action in enumerate(ACTIONS, 1):
        # Kick needs a higher permission level than a normal function. This world sets it explicitly.
        for tick in (99, 100):
            key = i * 1000 + tick
            when = f"execute if score mode night matches {key} if entity @a[name=bob,nbt={{SleepTimer:{tick}s}}] run "
            lines.extend([when + f"{log}[-1].action set value {key}", when + action])
    context.server.pack("night", {
        "function_tag:minecraft/tick.json": {"values": ["night:gate"]},
        "function:night/gate.mcfunction": "execute if score on night matches 1 run function night:watch\n",
        "function:night/watch.mcfunction": "\n".join(lines) + "\n"})


def run(context):
    server, view = context.server, View(context)
    players = {name: server.join(name, want=["update_time"]) for name in (*RESIDENTS, "watch", "away")}
    server.setup("tick rate 30", "scoreboard objectives add night dummy", "gamemode spectator watch",
                 "tp watch 0.5 -60 6.5", "gamemode creative away", "execute in the_nether run tp away 0.5 150 0.5")
    server.step(4)
    load(server, "the_nether", 0, 0)
    server.setup("execute in the_nether run setblock 0 149 0 stone", "gamemode survival away")
    server.step(3)

    def vote(percent, count, mode=0):
        if "bob" not in players:
            players["bob"] = server.join("bob", want=["update_time"])
        server.setup("gamemode survival bob", "time set 18000", f"gamerule playersSleepingPercentage {percent}",
                     "weather thunder 300s", "?data remove storage night:log rows", f"scoreboard players set mode night {mode}")
        for index, name in enumerate(RESIDENTS):
            z = index * 4
            server.setup(f"?fill 2 -60 {z} 3 -60 {z} air", f"tp {name} 0.5 -60 {z + .5}",
                         f"setblock 2 -60 {z} red_bed[part=foot,facing=east]",
                         f"?setblock 3 -60 {z} red_bed[part=head,facing=east]")
        server.step(3)
        view.both(players.values(), KEEP)
        # Let player turns and world turns run together. A frozen world still ticks players.
        server.setup("scoreboard players set on night 1", "tick unfreeze")
        for index, name in enumerate(RESIDENTS[:count]):
            players[name].use_on(2, -60, index * 4)
        server._reach(server.game_time() + 115, 20)
        server.freeze()
        server.setup("scoreboard players set on night 0")
        leaving = players.pop("bob") if mode // 1000 == 4 else None
        answer = {"players": view.both(players.values(), KEEP), **check(server, "data get storage night:log rows",
                  "time query daytime", "list", "execute if predicate {condition:\"minecraft:weather_check\",raining:true}")}
        if leaving:
            answer["leaving"] = leaving.timeline(KEEP | {"kick_disconnect", "disconnect"})
            leaving.quit()
        if mode // 1000 == 1:
            players["bob"].send("client_command", actionId="perform_respawn")
        server.setup(*(f"?setblock 3 -60 {z} air" for z in (0, 4, 8)))
        server.step(5)
        return answer

    for percent in (0, 33, 34, 50, 100, 101):
        for count in (1, 2, 3):
            context.case(f"{percent}% with {count} asleep", lambda: vote(percent, count))
    # Remove one potential voter at a time. The full group alone cannot distinguish
    # the two ways to count four residents.
    for missing in ("watch", "away"):
        players.pop(missing).quit()
        server.step(3)
        context.case(f"33% without {missing}", lambda: vote(33, 1))
        context.case(f"100% without {missing}", lambda: vote(100, 3))
        players[missing] = server.join(missing, want=["update_time"])
        server.step(3)
    for index, action in enumerate(ACTIONS, 1):
        for tick in (99, 100):
            context.case(f"{action} at {tick}", lambda: vote(50, 2, 1000 * index + tick))
