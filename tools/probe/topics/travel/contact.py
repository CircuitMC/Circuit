# SPDX-License-Identifier: AGPL-3.0-only
"""Presence on one side per tick resolves movement and cooldown timing. Changes
to food, love and health after arrival test the interaction gate independently
of travel. Compare a removed portal with an intact one, and a sleeping or dead
player with a standing player. Seed 1729, four trips per animal kind.
"""
from probekit.crossing import crossing, light
from probekit.scene import RIDING, body, load, packets, passed, samples
from probekit.stage import Stage


def run(context):
    s = context.server
    s.setup("tick rate 100")
    stage = Stage(context, "alice", "bob")
    alice, bob = stage.players.values()
    load(s, "the_nether", -16, -16, 15, 15)
    nether = "execute in minecraft:the_nether run "
    s.setup(nether + "fill -6 62 -6 10 72 6 air", nether + "fill -6 63 -6 10 63 6 obsidian",
            "fill -6 63 -6 10 63 6 obsidian", nether + "tp alice 1.5 64 2.5 180 0",
            "tp bob 1.5 64 3.5", "gamemode spectator bob")
    light(s, 0, 64, 0, "the_nether")
    light(s, 0, 64, 0)
    s.step(5)

    def animal(kind):
        s.setup("?kill @e[tag=traveller]", "?kill @e[type=item]", "?clear alice")
        s.step(21)
        stage.read()
        stage.summon(kind, .9, 64.25, .4, "Tags:[traveller],NoAI:1b,Rotation:[33f,0f]")

        def read(t):
            return [crossing(s, "traveller", "Health InLove Age"),
                    [packets(context, c.rows(), RIDING) for c in (alice, bob)]]
        result = {"trip": samples(s, 5, read)}
        if kind == "pig" and "the_nether" in result["trip"][-1][1][0]:
            # Arrival creates a new protocol entity id. Resolve it on the destination client.
            from probekit import ProbeError
            arrivals = [row[1] for _, (_, views) in result["trip"] for row in views[0]
                        if row[0] == "spawn_entity" and row[2] == kind]
            if not arrivals:
                raise ProbeError("the arrived pig was not sent")
            stage.hold("alice", "carrot 2")
            for action, mouse in (("feed", 0), ("strike", 1)):
                alice.send("use_entity", target=arrivals[-1], mouse=mouse, hand=0, sneaking=False)
                alice.request(op="settle")
                s.step()
                result[action] = [read(0), stage.held("alice")]
        return result

    for kind in ("cow", "pig"):
        context.case(f"NoAI {kind}", lambda: [animal(kind) for _ in range(4)])

    def other(kind):
        s.setup("?kill @e[tag=traveller]")
        if kind == "fishing_bobber":
            s.setup("tp alice 1.5 64 3.5 180 0", "item replace entity alice weapon.mainhand with fishing_rod")
            alice.rows()
            alice.use(180, 0)
            alice.request(op="settle")
            s.setup("tag @e[type=fishing_bobber] add traveller")
        elif kind == "item_frame":
            s.setup("setblock 1 65 -1 obsidian", "summon item_frame 1 65 0 {Facing:3b,Tags:[traveller]}")
        else:
            s.setup("summon llama_spit 1.5 65 1.5 {Motion:[0d,0d,-0.5d],Tags:[traveller]}")
        return samples(s, 10, lambda t: crossing(s, "traveller"))
    for kind in ("llama_spit", "fishing_bobber", "item_frame"):
        context.case(kind, lambda: other(kind))

    def interrupt(action):
        s.setup("?kill @e[tag=traveller]", "tp alice 1.5 64 3.5", "time set midnight",
                "?fill 0 64 1 3 66 2 air", "?clear alice", "spawnpoint alice 1 64 4")
        light(s, 0, 64, 0)
        s.setup("setblock 1 64 1 red_bed[part=foot,facing=east]", "?setblock 2 64 1 red_bed[part=head,facing=east]")
        s.step(5)
        alice.rows()
        s.setup("tp alice 1.5 64 0.5 0 30")
        s.step()
        if action.startswith("sleep"):
            alice.use_on(1, 64, 1, face=2)
            alice.request(op="settle")
        if action == "death":
            s.setup("kill alice")

        def read(t):
            return {"player": body(s, "alice", "Pos Dimension PortalCooldown SleepingX sleeping_pos Health", optional=True),
                    "bed": passed(s.ask("execute if block 2 64 1 red_bed[occupied=true]")),
                    "seen": packets(context, alice.rows(), RIDING + ("action_bar", "system_chat"))}
        before = read(0)
        if action not in ("intact", "sleep intact"):
            s.setup("?setblock 1 64 0 air")
        if action == "death":
            alice.send("client_command", actionId="perform_respawn")
        return [before, samples(s, 8, read)]
    for action in ("intact", "remove", "death", "sleep removed", "sleep intact"):
        context.case(action, lambda: interrupt(action))
