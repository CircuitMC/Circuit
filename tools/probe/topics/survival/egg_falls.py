# SPDX-License-Identifier: AGPL-3.0-only
"""A hundred falls on four eggs per height, each in one packet batch, standing and sneaking.

A row is the height, the falls and the falls after which fewer than four eggs were left in
the same turn. Breaks are random, so compare rates.
"""
from probekit.survival import Trial, move

SURFACE = -59.5625


def run(context):
    server = context.server
    trial = Trial(context, "alice", rate=200)
    alice = trial.players["alice"]
    server.setup("gamerule fallDamage false", "fill -3 -61 -3 3 -61 3 sand", "?fill -3 -60 -3 3 -50 3 air")

    def falls(height, sneak, count=100):
        alice.sneak(sneak)
        cracked = 0
        for _ in range(count):
            server.setup("?setblock 0 -60 0 turtle_egg[eggs=4]", f"tp alice 0.5 {SURFACE + height} 0.5 0 0")
            server.step(1)
            steps, y = [move(.5, SURFACE + height, .5)], height
            while y > .9:
                y -= .9
                steps.append(move(.5, SURFACE + y, .5))
            trial.events()
            # Away again at once, so that standing on the eggs adds nothing.
            alice.batch(*steps, move(.5, SURFACE, .5, True), move(3.5, -60 + .4375, .5))
            server.step(1)
            cracked += any(e[0] == "sound_effect" and "egg" in str(e[1]["sound"]) for e in trial.events()["alice"])
        alice.sneak(False)
        return [height, count, cracked]

    for sneak in (False, True):
        context.case(f"sneaking {sneak}", lambda: [falls(height, sneak) for height in (.25, 1.2, 4)])
