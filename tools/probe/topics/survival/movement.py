# SPDX-License-Identifier: AGPL-3.0-only
"""One fixed path per surface and key sequence. Positions are client requests, not simulated physics.

Only a changed swimming flag plus low pose, accepted steps under stone and a change in
distance credit imply swimming. A low pose alone may be crawling. Check when the flag,
air use and exhaustion change on surfacing and on releasing sprint. For each descent
compare the fall counter, corrections, velocity, final damage and climb credit with air.
A reset on first contact, only on ascent or only on landing gives different catch rules.
"""
from probekit.survival import Trial, action, move

STATS = {"swam": "swim_one_cm", "waded": "walk_on_water_one_cm", "dived": "walk_under_water_one_cm",
         "climbed": "climb_one_cm", "fell": "fall_one_cm", "ran": "sprint_one_cm"}


def run(context):
    server = context.server
    trial = Trial(context, "alice", "watch", rate=20)
    alice = trial.players["alice"]
    fields = ("Pos", "Motion", "OnGround", "Health", "Air", "foodExhaustionLevel",
              context.version.name("player_field", "fall_distance"))
    server.setup("gamerule naturalRegeneration false",
                 *(f"scoreboard objectives add {key} minecraft.custom:minecraft.{stat}" for key, stat in STATS.items()))

    def ready(place, *build):
        server.setup("tp alice 6.5 -60 0.5", "?fill -2 -60 -2 3 -50 14 air",
                     "effect give alice instant_health 1 9", "effect give alice saturation 1 9", *build)
        server.step(35)
        server.setup(f"tp alice {place} 0 0", *(f"scoreboard players set alice {key} 0" for key in STATS))
        alice.rows()

    def follow(path):
        server.setup("tick unfreeze")
        try:
            return trial.course(path + [[], []], fields, scores=STATS)
        finally:
            server.freeze()

    def swim(sprint):
        # The pool bottom is at -61. Approach at surface height, dive to the bottom,
        # pass through the opening, rise and climb out onto the dry south rim.
        ready("0.5 -57 0.5", "fill -2 -60 -1 2 -58 13 stone", "fill -1 -60 2 1 -58 11 water",
              "fill -1 -59 6 1 -55 6 stone")
        path = [[move(.5, -57, .5, True)]]
        if sprint:
            path.append([action(alice, "start_sprinting")])
        for i in range(1, 61):
            z = round(.5 + i * .2, 2)
            y = -57 - max(0, min(3, z - 2.4, 11.6 - z))
            packets = [move(.5, round(y, 3), z, z < 2 or z > 12.3 or y == -60)]
            if sprint and i == 53:
                packets.insert(0, action(alice, "stop_sprinting"))
            path.append(packets)
        return follow(path)

    for sprint in (True, False):
        context.case("dive sprinting" if sprint else "same dive walking", lambda: swim(sprint))

    def descend(block, catch):
        build = ["fill -1 -60 -1 1 -51 -1 stone"]
        if block:
            build.append(f"fill 0 -60 0 0 {-57 if catch else -53} 0 {block}")
        ready("0.5 -52 0.5", *build)
        path = [[move(.5, -52, .5)]]
        if catch:
            heights = [7.9, 7.7, 7.4, 7, 6.5, 5.9, 5.2, 4.4, 3.8, 3.6, 3.6, 3.8, 4]
        else:
            heights = []
        heights += [i / 5 for i in range(19 if catch else 39, -1, -1)]
        path += [[move(.5, -60 + h, .5, h == 0)] for h in heights]
        return follow(path)

    for block in ("", "ladder[facing=south]", "vine[north=true]", "scaffolding"):
        for catch in (False, True):
            context.case(f"{block or 'air'} {'catch' if catch else 'descend'}", lambda: descend(block, catch))
