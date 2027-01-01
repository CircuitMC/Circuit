# SPDX-License-Identifier: AGPL-3.0-only
"""Everything a traveller is told when the level or the body changes, in the order it arrives.
Two watchers stand at both ends. `order` is the list of packets without chunks and movement of
others, `told` the content of those that describe the traveller. The traveller has experience,
hunger, effects that raise the speed and the maximum health, a full hotbar slot, a second held slot and armor, so a missing or
repeated message shows. Turns are steps of the frozen world. Compare the three ways into the
same level: a portal, a command and a new body. Seed 1729, one trial each.
"""
from probekit.client import simple
from probekit.gates import frame
from probekit.scene import body, load, packets, samples

END = "execute in minecraft:the_end run "
NETHER = "execute in minecraft:the_nether run "
WANT = ("player_info", "update_time", "unload_chunk", "update_view_position", "chunk_batch_start", "advancements")
NOISE = {"rel_entity_move", "entity_move_look", "entity_look", "entity_head_rotation", "sync_entity_position", "sound_effect",
         "entity_sound_effect", "chunk_batch_finished", "keep_alive", "ping", "world_event", "system_chat"}
TOLD = ("respawn", "position", "abilities", "experience", "update_health", "entity_effect", "remove_entity_effect", "held_item_slot",
        "game_state_change", "difficulty", "spawn_position", "update_view_distance", "simulation_distance", "initialize_world_border",
        "set_passengers", "entity_update_attributes", "death_combat_event", "entity_status", "close_window", "attach_entity",
        "entity_teleport", "set_cooldown")


def run(context):
    s = context.server
    s.setup("tick rate 100", "setworldspawn 20 -60 20", "fill 0 -61 0 31 -61 31 stone")
    load(s, "the_nether", -16, -16, 31, 31)
    load(s, "the_end", 80, -16, 127, 15)
    s.setup(NETHER + "fill -6 99 -6 16 99 16 stone", *(f"?{NETHER}fill -6 {y} -6 16 {y + 5} 16 air" for y in (100, 106)),
            END + "fill 94 79 -6 106 79 6 obsidian", END + "fill 94 80 -6 106 86 6 air", "time set 6000")
    frame(s, 8, -60, 8)
    frame(s, 1, 100, 1, "z", "the_nether")
    here, there = s.join("here"), s.join("there")
    s.setup("gamemode spectator here", "gamemode spectator there", "tp here 12.5 -58 12.5")

    def dress(name, at):
        s.setup(f"gamemode survival {name}", at, f"clear {name}", f"effect clear {name}", f"xp set {name} 7 levels",
                f"effect give {name} speed 600 1", f"effect give {name} night_vision infinite 0 true",
                f"effect give {name} health_boost infinite 2 true", f"give {name} apple 5", f"item replace entity {name} armor.chest with iron_chestplate",
                f"item replace entity {name} hotbar.3 with diamond_sword", f"spawnpoint {name} 24 -60 24")

    def go(name, at, act, to, turns, want=6):
        s.setup(f"{to}tp there {'4.5 104 4.5' if to == NETHER else '100.5 84 3.5' if to == END else '24.5 -56 24.5'}")
        c = s.join(name, want=WANT)
        dress(name, at)
        c.send("held_item_slot", slotId=3)
        s.step(5)
        for client in (c, here, there):
            client.rows()
        act(c, name)
        c.request(op="settle")
        s.step(turns)

        def views(t):
            rows = c.rows()
            order = []
            for way, packet, _ in rows:
                if way == "rx" and packet not in NOISE and (not order or order[-1] != packet):
                    order.append(packet)
            return {"order": order, "told": [row for row in packets(context, rows, TOLD)],
                    "window": [[p, simple(q).get("windowId"), len(simple(q)["items"])] for way, p, q in rows if way == "rx" and p == "window_items"],
                    "body": body(s, name, "Pos Rotation Dimension PortalCooldown", optional=True),
                    "watchers": [packets(context, w.rows(), ("spawn_entity", "entity_destroy", "set_passengers")) for w in (here, there)]}
        result = samples(s, want, views)
        c.settled()
        s.step(2)
        result.append(views(0))
        c.quit()
        s.step(2)
        return result

    inside = "tp {} 9.0 -60 8.5 30 10".format
    context.case("nether portal, creative", lambda: go("able", inside("able"), lambda c, n: s.setup("gamemode creative able"), NETHER, 1))
    context.case("nether portal, survival", lambda: go("baker", inside("baker"), lambda c, n: None, NETHER, 78))
    context.case("command to the Nether", lambda: go("carla", "tp carla 12.5 -60 12.5 30 10",
                                                      lambda c, n: s.setup(NETHER + "tp carla 4.5 100 4.5"), NETHER, 0, 3))
    context.case("command within the level", lambda: go("dora", "tp dora 12.5 -60 12.5 30 10",
                                                         lambda c, n: s.setup("tp dora 22.5 -60 22.5"), "", 0, 3))
    context.case("end portal", lambda: go("edgar", "tp edgar 16.5 -60 4.5 30 10",
                                           lambda c, n: s.setup("setblock 16 -60 4 end_portal"), END, 0, 4))
    s.setup("?setblock 16 -60 4 air")

    def back(c, name):
        s.setup("?" + END + "setblock 104 80 0 end_portal")
        s.step(4)
        c.respawn(False)
    context.case("first way back from the End", lambda: go("frank", END + "tp frank 104.5 80 0.5 30 10", back, "", 0, 4))

    def again(c, name):
        s.setup("?" + END + "setblock 104 80 0 end_portal")
    context.case("second way back from the End", lambda: go("frank", END + "tp frank 104.5 80 0.5 30 10", again, "", 0, 5))

    def die(c, name):
        s.setup(f"kill {name}")
        c.respawn(False)
    context.case("new body in the same level", lambda: go("gina", "tp gina 12.5 -60 12.5 30 10", die, "", 0, 3))
    context.case("new body from the Nether", lambda: go("harry", NETHER + "tp harry 4.5 100 4.5 30 10", die, "", 0, 3))
    s.rules(keep_inventory=True)
    context.case("new body with its belongings", lambda: go("irene", "tp irene 12.5 -60 12.5 30 10", die, "", 0, 3))

    def seated(kind, extra=""):
        def act(c, name):
            s.setup("?kill @e[type=!player]", f"summon {kind} 9.0 -60 8.5 {{Tags:[mount],NoAI:1b{extra}}}", f"ride {name} mount @e[tag=mount,limit=1]")
        return act
    for i, (kind, extra) in enumerate((("oak_boat", ""), ("minecart", ""), ("camel", ""), ("oak_boat", ",Passengers:[{id:pig,NoAI:1b}]"))):
        context.case(f"seated on {kind}{' with a pig' if extra else ''}",
                     lambda: go(f"rider{i}", f"tp rider{i} 12.5 -60 12.5", seated(kind, extra), NETHER, 0, 12))
    context.case("open window", lambda: go("julia", "tp julia 9.0 -60 7.0 0 30", lambda c, n: (
        s.setup("setblock 9 -60 6 chest"), c.use_on(9, -60, 6, face=3), c.request(op="settle"), s.setup("gamemode creative julia", "tp julia 9.0 -60 8.5")), NETHER, 0, 6))
