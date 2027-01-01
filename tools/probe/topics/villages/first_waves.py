# SPDX-License-Identifier: AGPL-3.0-only
"""How many raiders of each kind the first wave has, in 40 raids for each difficulty.
villages/waves saw too few of them to tell the chances apart. Seed 479.
"""
from probekit import ProbeError
from probekit.raids import TYPES, enter, remaining, village
from probekit.scenes import Scene, entities


def run(context):
    server = context.server
    stage = Scene(context, "alice")

    def roster(difficulty):
        village(stage, difficulty)
        left = remaining(enter(stage, 1))
        if not left:
            raise ProbeError("no omen")
        server.step(left + 310)
        found = {kind: len(entities(server, f"@e[type={kind}]", "RaidId")) for kind in TYPES}
        if not found["pillager"]:
            raise ProbeError("no live wave")
        return found

    for difficulty in ("easy", "normal", "hard"):
        for trial in range(40):
            context.case(f"{difficulty} {trial}", lambda: roster(difficulty))
