# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 1729. For each limit launch one ridden cart and one unoccupied
control. Compare track position, yaw and pitch to the passenger and to steps
sent to a late viewer. A jump only on login changes tracking, a jump after
restart changes saved motion. Check the last ticking position before claiming
a crossing into an unloaded column. Also take one empty cart per limit through a portal.
"""
from probekit.crossing import crossing, light
from probekit.scene import HEARD, RIDING, load, packets, passed, restart, samples

TRACK = HEARD + RIDING + ("block_change", "multi_block_change")


def run(context):
    s = context.server
    s.setup("tick rate 100", "fill -1 -61 0 18 -61 0 redstone_block",
            "fill -1 -60 0 17 -60 0 powered_rail[shape=east_west]", "setblock 12 -60 0 detector_rail[shape=east_west]",
            "fill 18 -61 1 18 -61 5 redstone_block", "fill 18 -60 1 18 -60 4 powered_rail",
            "setblock 18 -60 0 rail[shape=south_west]", "fill 18 -60 6 18 -60 27 redstone_block",
            "fill 18 -59 6 18 -59 27 powered_rail", "setblock 18 -60 5 powered_rail[shape=ascending_south]")
    improved = bool(context.data.get("feature_packs"))

    def launch(ridden):
        s.setup("?kill @e[tag=cart]", "tp alice 1 -60 2",
                'summon minecart 1.5 -59.9 0.5 {Motion:[0.35d,0d,0d],Tags:[cart]}')
        if ridden:
            s.setup("ride alice mount @e[tag=cart,limit=1]")
        viewers = [alice]

        def observe(t):
            if t == 6:
                viewers.append(s.join("bob"))
                s.setup("tp bob 11 -60 4")
            if t == 19 and ridden:
                s.setup("kill alice")
            if t == 22 and ridden:
                alice.send("client_command", actionId="perform_respawn")
                alice.request(op="settle")
            return {"cart": crossing(s, "cart"), "detector": passed(s.ask("execute if block 12 -60 0 detector_rail[powered=true]")),
                    **{c.name: packets(context, c.rows(), TRACK) for c in viewers}}
        trace = samples(s, 90, observe)
        viewers[-1].quit()
        s.step(2)
        return trace

    def edge():
        s.load(32, -16, 47, -1)
        s.setup("?kill @e[tag=cart]", "fill -15 -61 -8 44 -61 -8 redstone_block",
                "fill -15 -60 -8 44 -60 -8 powered_rail[shape=east_west]")
        alice.quit()
        s.setup("forceload remove all", "forceload add -16 -8")
        s.step(360)
        s.setup("summon minecart -12.5 -59.9 -7.5 {Motion:[0.4d,0d,0d],Tags:[cart]}")

        def state(t):
            return [crossing(s, "cart"), [passed(x) for x in s.answers(
                [f"execute if loaded {x} -60 -8" for x in (-16, 0, 16, 32)], asking=True)]]
        trace = samples(s, 48, state)
        s.load(-16, -16, 47, 15)
        trace2 = samples(s, 8, state)
        restart(s)
        s.load(-16, -16, 47, 15)
        return {"edge": trace, "promoted": trace2, "restart": samples(s, 24, state)}

    def transfer():
        load(s, "the_nether", -16, -16, 15, 15)
        s.setup("?kill @e[tag=cart]", "?execute in minecraft:the_nether run fill -4 63 -3 5 69 3 air")
        light(s, 0, 64, 0, "the_nether")
        light(s, 0, -60, 8)
        viewer = s.join("bob")
        s.setup("tp bob 1 -60 5", "summon minecart 1.5 -59.9 8.5 {Tags:[cart],Motion:[0d,0d,0.1d]}")
        return samples(s, 15, lambda t: [crossing(s, "cart"), packets(context, viewer.rows(), TRACK)])

    for speed in ((8, 40, 1000) if improved else (8,)):
        alice = s.join("alice")
        if improved:
            s.setup(f"gamerule minecartMaxSpeed {speed}")
        for rider in (True, False):
            context.case(f"limit {speed} ridden {rider}", lambda: launch(rider))
        context.case(f"limit {speed} missing neighbor", edge)
        s.load(-16, -16, 31, 31)
        context.case(f"limit {speed} in the portal", transfer)
        for client in list(s.clients):
            if client.name == "bob":
                client.quit()
