# SPDX-License-Identifier: AGPL-3.0-only
"""Independent one-point orbs per combination, count and world seed in JSON.

Compare damage before and after on each stack. If an extra slot repairs alone, it
is eligible. If only the pickaxe ever repairs with both present, test priority.
Variation between slots implies a choice. Experience reaching the bar distinguishes
ineligible slots from missing orbs. Check the equipment readback before inferring.
"""
from probekit.survival import Trial, enchant


def run(context):
    server = context.server
    trial = Trial(context, "alice", "watch", rate=100)
    server.setup("tp alice 0.5 -60 0.5")
    repair = enchant(context.version, "mending", 1)

    def orb(slots):
        commands = []
        for slot, name in (("weapon.mainhand", "hand"), ("armor.body", "body"), ("saddle", "saddle")):
            item = "air"
            if name in slots:
                gear = "" if name == "hand" else f",equippable={{slot:{name}}}"
                item = f"iron_pickaxe[damage=50,{repair}{gear}]"
            commands.append(f"item replace entity alice {slot} with {item}")
        server.setup("?clear alice", "?kill @e[type=experience_orb]", "experience set alice 0 levels", "experience set alice 0 points",
                     *commands)
        server.step(3)
        trial.events()

        def state():
            return trial.data("alice", ("Inventory", "equipment", "XpP", "XpLevel"), ("equipment",))
        before = state()
        server.setup("summon experience_orb 0.5 -60 0.5 {Value:1s}")
        server.step(6)
        return {"before": before, "after": state(), "orbs": trial.entities("experience_orb", ("Value", "Count")),
                "events": trial.events()}

    for worn in ("hand", "body", "saddle", "hand body", "hand saddle", "hand body saddle"):
        context.case(worn, lambda: [orb(worn.split()) for _ in range(context.data["defaults"]["copies"])])
