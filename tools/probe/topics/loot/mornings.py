# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 2718, salts 0 through 127 per posture and loot setting. The sleep timer and dawn distinguish
a missed night from a night without a gift. A launch only beside a standing cat tests the sitting
gate. A moved named stream without a stack indicates a roll even on an empty result. Keep launch
motion, saved stream states and the next value. Unnamed level draws are invisible to commands.
"""
from probekit import field


def prepare(context):
    field.prepare(context, ("Pos", "Motion", "Item", "Sitting", "SleepTimer", "sleeping_pos", "SleepingX"),
                  selectors=("alice", "@e[type=cat]", "@e[type=item,tag=!seen]"), events=True,
                  after=("tag @e[type=item,tag=!seen] add seen",),
                  extra=("execute as @s[type=player] store result storage field:tmp r.day int 1 run time query daytime",))


def run(context):
    s = context.server
    alice = s.join("alice")
    s.setup("tick rate 500", "tag alice add player", "setblock 2 -60 0 red_bed[part=foot,facing=east]",
            "?setblock 3 -60 0 red_bed[part=head,facing=east]")
    owner = ",".join(map(str, field.data(s, "entity alice UUID")))

    def night(sitting, salt):
        field.clear(s)
        s.setup("time set 18000", "tp alice 0.5 -60 0.5 -90 20", "?clear alice",
                f'summon cat 4.5 -60 0.5 {{Tags:["subject"],Owner:[I;{owner}],Sitting:{sitting}b}}',
                f"random reset * {salt} false false")
        s.step(2)
        alice.use_on(2, -60, 0)
        alice.request(op="settle")
        log = field.measure(context, 130, viewers=(alice,), subject=True)
        return {**log, "inventory": field.data(s, "entity alice Inventory")}

    for loot in (True, False):
        s.rules(mob_loot=loot)
        for sitting in (0, 1):
            for salt in range(128):
                name = f"loot {loot}, sitting {sitting}, salt {salt}"
                field.with_sequences(context, name, lambda: night(sitting, salt))
