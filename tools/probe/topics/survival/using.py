# SPDX-License-Identifier: AGPL-3.0-only
"""One sequence per hand change, game mode and clock, plus a first End exit.

A score at the initial click counts starting use. Later increments without another
click count strokes. Compare stop, swap and immediate repeat against a fresh use
after expiry. Check wear, block, drops, sound, status and cooldown independently.
A horn accepted again just after credits despite unelapsed cooldown resets on the
return. A refusal until expiry carries the timer. Confirm the credits event first.
"""
from probekit.survival import Trial, dig, move, passed, score, use


def run(context):
    server = context.server
    trial = Trial(context, "alice", "watch", rate=30)
    alice = trial.players["alice"]
    items = ("brush", "goat_horn", "spyglass")
    server.setup(*(f"scoreboard objectives add {item} minecraft.used:minecraft.{item}" for item in items))

    def test(item, creative, frozen, way):
        brush = item == "brush"
        stack = "goat_horn[instrument=ponder_goat_horn]" if item == "goat_horn" else item
        server.setup("tick rate 100", f"gamemode {'creative' if creative else 'survival'} alice",
                     "tp alice 0.5 -60 0.5 0 40", "?clear alice", "?kill @e[type=item]", "?setblock 0 -60 2 air",
                     'setblock 0 -60 2 suspicious_sand{LootTable:"minecraft:archaeology/desert_well",LootTableSeed:3L}',
                     f"scoreboard players set alice {item} 0", f"item replace entity alice weapon.mainhand with {stack}",
                     "item replace entity alice weapon.offhand with stick")
        server.step(160)
        server.setup("tick rate 30")
        if not frozen:
            server.setup("tick unfreeze")

        def press():
            if not brush:
                return use(alice, pitch=40)
            alice.sequence += 1
            return ["block_place", {"hand": 0, "location": {"x": 0, "y": -60, "z": 2}, "direction": 2,
                                    "cursorX": .5, "cursorY": .5, "cursorZ": 0., "insideBlock": False,
                                    "worldBorderHit": False, "sequence": alice.sequence}]
        try:
            path = [[press()]]
            if way == "swap":
                path[0].append(dig(6))
            if way == "repeat":
                path += [[press()], [press()]]
            wait = {"interrupt": 5, "hold": 125 if brush else 45}
            path += [[] for _ in range(wait.get(way, 24))]
            path += [[dig()], [press()], [], [dig()]]
            result = trial.course(path, ("Inventory",), scores=(item,), extra=("world_particles",))
        finally:
            if not frozen:
                server.freeze()
        result["sand"] = passed(server.ask("execute if block 0 -60 2 sand"))
        result["drops"] = trial.drops()
        return result

    for name in items:
        for mode in (False, True):
            for stopped in (True, False):
                for sequence in ("hold", "interrupt", "repeat", "swap"):
                    context.case(f"{name} creative {mode} frozen {stopped} {sequence}", lambda: test(name, mode, stopped, sequence))

    def credits():
        server.setup("gamemode survival alice", "?clear alice", "spawnpoint alice 0 -60 0",
                     "execute in minecraft:the_end run forceload add 100 0",
                     "execute in minecraft:the_end run tp alice 100.5 80 0.5 0 0",
                     "item replace entity alice weapon.mainhand with goat_horn[instrument=ponder_goat_horn]",
                     "scoreboard players set alice goat_horn 0")
        alice.rows()
        if context.version.can("player_loaded_packet"):
            alice.send("player_loaded")
        server.step(165)
        server.setup("execute in minecraft:the_end run setblock 100 79 0 obsidian")
        trial.events()
        start = trial.clock()
        alice.use(0, 0)
        alice.request(op="settle")
        first = score(server.ask("scoreboard players get alice goat_horn"))
        server.setup("execute in minecraft:the_end run setblock 100 80 0 end_portal")
        alice.batch(move(100.5, 80, .5, True))
        server.step(5)
        alice.send("client_command", actionId="perform_respawn")
        transition = trial.packets(alice.rows())
        if context.version.can("player_loaded_packet"):
            alice.send("player_loaded")
        server.step(4)

        def attempt():
            elapsed = trial.clock() - start
            alice.use(0, 0)
            alice.request(op="settle")
            result = {"turn": elapsed, "uses": score(server.ask("scoreboard players get alice goat_horn")),
                      "events": trial.events(), **trial.data("alice", ("Dimension", "seenCredits", "Inventory"), ("seenCredits",))}
            alice.batch(dig())
            return result
        immediate = attempt()
        server.step(165)
        return {"first uses": first, "exit and return": transition, "immediate": immediate, "expired": attempt()}

    context.case("horn through End credits", credits)
