# SPDX-License-Identifier: AGPL-3.0-only
"""Compare listener, holder, category and volume by source. Eight copies per species on
seed zero sample variable calls and wool counts. No ambient call in a window is censored.
Payment, withdrawal and purchase are separate sound opportunities. A late viewer should
be compared with the actor's freeze, thaw and reconnect records for both drops and gear.
The Warden distances bracket strict and inclusive short and long audiences.
The Giant trial uses a custom cow egg. A Giant spawn with a different call distinguishes
using the supplied entity type from using the egg item to choose the sound.
"""
from probekit import ProbeError
from probekit.views import BODY, CHAT, WINDOW, View, check, inventory, player_slots, window

HEARD = {"sound_effect", "entity_sound_effect"}
KEEP = HEARD | BODY | WINDOW | CHAT | {"trade_list"}


def run(context):
    server, view = context.server, View(context)
    a, b = server.join("alice"), server.join("bob")
    server.setup("tick rate 200", "gamemode creative @a", "tp alice 0.5 -60 2.5 180 0", "tp bob 3.5 -60 0.5")
    server.step(4)

    def read():
        return view.both([a, b], KEEP)

    def clear():
        server.setup("?kill @e[type=!player]", "?clear @a")
        server.step(22)
        server.setup("?kill @e[type=item]")
        read()

    def voice(kind):
        clear()
        server.setup("tp alice 0.5 -60 3.5", "fill -2 -60 -2 2 -57 2 glass", "fill -1 -60 -1 1 -58 1 " + ("water" if kind == "squid" else "air"))
        server.setup(f"summon {kind} 0.5 -60 0.5 {{PersistenceRequired:1b}}")
        server.step()
        result = {"spawn": read()}
        server.step(300)
        result["ambient"] = read()
        server.setup(f"damage @e[type={kind},limit=1] 1 generic")
        server.step()
        result["hurt"] = read()
        server.step(12)
        server.setup(f"damage @e[type={kind},limit=1] 100 generic")
        server.step(2)
        result["death"] = read()
        server.setup("fill -2 -60 -2 2 -57 2 air", "tp alice 0.5 -60 2.5 180 0")
        return result

    def entity(kind, fields):
        server.setup(f"summon {kind} 0.5 -60 0.5 {{{fields}}}")
        server.step(2)
        born = read()
        for packet, data in born["alice"]:
            if packet == "spawn_entity" and data["type"] == kind:
                return data["entityId"], born
        raise ProbeError(f"missing {kind} spawn")

    def trade(kind):
        clear()
        server.setup("gamemode survival alice", "give alice emerald")
        extra = 'VillagerData:{profession:"minecraft:librarian",level:2,type:"minecraft:plains"},' if kind == "villager" else ""
        target, born = entity(kind, extra + 'NoAI:1b,Offers:{Recipes:[{buy:{id:"minecraft:emerald",count:1},'
                              'sell:{id:"minecraft:glass",count:4},uses:0,maxUses:8}]}')
        a.send("use_entity", target=target, mouse=0, hand=0, sneaking=False)
        opened = read()
        menu = window(opened["alice"])
        result = [born, opened]
        for slot in (30, 0, 0, 0, 2, 31):
            server.step(24)
            a.click(menu, slot, state=view.state.get((a, menu), 0))
            result.append([slot, read()])
        a.close(menu)
        server.setup("gamemode creative alice")
        return [*result, read(), inventory(server, "alice")]

    def shear(copy):
        clear()
        server.setup("gamemode survival alice", *player_slots("alice", ["shears[damage=237]"] + ["stone 64"] * 35))
        target, born = entity("sheep", "NoAI:1b,Color:11b")
        a.send("use_entity", target=target, mouse=0, hand=0, sneaking=False)
        result = [born, read(), inventory(server, "alice")]
        late = server.join(f"late{copy}")
        server.setup(f"tp late{copy} 3.5 -60 1.5")
        result.append([read(), view.read(late, KEEP)])
        server.setup("tick unfreeze")
        server._reach(server.game_time() + 5, 10)
        server.freeze()
        result.append([read(), view.read(late, KEEP), inventory(server, "alice")])
        late.quit()
        late = server.join(f"late{copy}")
        result.append([view.read(late, KEEP), check(server, "data get entity @e[type=sheep,limit=1] Sheared")])
        late.quit()
        server.setup("gamemode creative alice")
        return result

    for kind in ("wolf", "mooshroom", "squid", "snow_golem"):
        for i in range(8):
            context.case(f"{kind} {i}", lambda: voice(kind))
    for kind in ("villager", "wandering_trader"):
        context.case(kind, lambda: trade(kind))
    for i in range(8):
        context.case(f"shear {i}", lambda: shear(i))

    def egg(kind):
        clear()
        item = 'cow_spawn_egg[entity_data={id:"minecraft:giant"}]' if kind == "giant" else kind + "_spawn_egg"
        server.setup(f"item replace entity alice weapon.mainhand with {item}")
        a.use_on(0, -61, 0)
        result = [read()]
        server.step(2)
        result.append(read())
        result.append(server.ask(f"execute if entity @e[type={kind}]"))
        return result

    for kind in ("creaking", "cow", "giant"):
        context.case(f"{kind} egg", lambda: egg(kind))
    listeners = [server.join(f"ear{i}") for i in range(4)]
    for client, distance in zip(listeners, (15.99, 16, 63.99, 64)):
        server.setup(f"gamemode creative {client.name}", f"tp {client.name} {distance + .5:.2f} -60 0.5")
    server.step(5)
    view.both(listeners, HEARD)

    def warden():
        result = {"source": egg("warden"), "egg": view.both(listeners, HEARD)}
        result["before injury"] = server.ask("data get entity @e[type=warden,limit=1] Pos")
        server.setup("damage @e[type=warden,limit=1] 1 generic")
        server.step()
        result["hurt"] = view.both([a, b, *listeners], HEARD)
        server.step(300)
        result["ambient"] = view.both([a, b, *listeners], HEARD)
        result["position"] = server.ask("data get entity @e[type=warden,limit=1] Pos")
        return result

    for i in range(8):
        context.case(f"warden {i}", warden)
