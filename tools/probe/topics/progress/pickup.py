# SPDX-License-Identifier: AGPL-3.0-only
"""The first change of picked_up distinguishes accepted units, the original stack and delayed credit.
The second pickup detects double counting. Compare mined and broken before approaching the drop.
Damage and absorbed counters distinguish mitigation from health loss. A statistic sent while
frozen belongs to use itself, one first sent on stepping belongs to the following turn.
"""
from probekit import ProbeError
from probekit.scene import BODY, WINDOW, View, check, inventory, player_slots


def run(context):
    server, view = context.server, View(context)
    alice = server.join("alice")
    server.setup("tick rate 100")
    server.step(4)
    names = {"custom": "custom_stat", "mined": "block", "killed": "entity_type", "killed_by": "entity_type"}
    known = {}

    def read():
        alice.send("client_command", actionId="request_stats")
        rows = view.read(alice, BODY | WINDOW | {"statistics", "open_book"})
        changes, answered = {}, False
        for packet, data in rows:
            if packet == "statistics":
                answered = True
                for entry in data["entries"]:
                    kind = view.names("stat_type")[entry["categoryId"]]
                    what = view.names(names.get(kind, "item"))[entry["statisticId"]]
                    key = f"{kind}/{what}"
                    if what not in ("play_time", "total_world_time", "time_since_death", "time_since_rest"):
                        changes[key] = entry["value"] - known.get(key, 0)
                    known[key] = entry["value"]
        if not answered:
            raise ProbeError("missing statistics")
        return {"delta": changes, "packets": [row for row in rows if row[0] != "statistics"],
                **inventory(server, "alice")}

    def start(*commands):
        server.setup("?clear alice", "?effect clear alice", "?kill @e[type=item]", "tp alice 0.5 -60 0.5", *commands)
        server.step(3)
        read()

    def partial():
        start(*player_slots("alice", ["stone 60"] + ["dirt 64"] * 35))
        server.setup('summon item 0.5 -60 0.5 {Item:{id:"minecraft:stone",count:10},PickupDelay:0s,Motion:[0d,0d,0d]}')
        result = [read()]
        for tick in range(1, 7):
            if tick == 4:
                server.setup("item replace entity alice container.1 with air")
            server.step()
            result.append(read())
        return result

    context.case("four spaces then a free slot at tick four", partial)

    def dig(tool):
        start("setblock 0 -60 3 stone", f"item replace entity alice weapon.mainhand with {tool}")
        result = []
        for status in (0, 2):
            alice.sequence += 1
            alice.send("block_dig", status=status, location={"x": 0, "y": -60, "z": 3}, face=1, sequence=alice.sequence)
            result.append(read())
            server.step(12)
        result.append({**read(), **check(server, "execute if block 0 -60 3 air")})
        server.setup("tp alice 0.5 -60 3.5")
        server.step(5)
        return [*result, read()]

    for tool in ("iron_pickaxe", "iron_pickaxe[damage=249]"):
        context.case("mine then collect with " + tool, lambda: dig(tool))

    def hurt(effect):
        start("effect give alice instant_health 1 4", "item replace entity alice armor.head with iron_helmet[damage=164]")
        server.step(22)
        if effect:
            server.setup(f"effect give alice {effect} 30 0")
        read()
        server.setup("damage alice 8 generic")
        result = [read()]
        server.step()
        return [*result, read(), check(server, "data get entity alice Health", "data get entity alice AbsorptionAmount")]

    for effect in ("", "absorption", "resistance"):
        context.case("last helmet point " + (effect or "without effects"), lambda: hurt(effect))

    def use(item):
        start(f"item replace entity alice weapon.mainhand with {item}")
        alice.use(0, 0)
        result = [read()]
        server.step()
        result.append(read())
        alice.sequence += 1
        alice.send("block_dig", status=5, location={"x": 0, "y": 0, "z": 0}, face=0, sequence=alice.sequence)
        return [*result, read()]

    for item in ("spyglass", 'written_book[written_book_content={title:"t",author:"a",pages:[]}]'):
        context.case("use " + item.split("[")[0], lambda: use(item))
