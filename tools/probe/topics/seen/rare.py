# SPDX-License-Identifier: AGPL-3.0-only
"""Alice rides and bob watches. A row has every `teleport_entity`, `entity_position_sync`, `move_vehicle`
and `player_position` packet that an action caused, by player. The last case lists which of the rarest
packets came at all while both players did everything that this scene, its commands and its clients do.
"""
import time

from probekit.bare import Bare, Packets, text, unvar, varint

PLACES = {"teleport_entity", "entity_position_sync", "move_vehicle", "player_position", "set_passengers"}
RARE = ("custom_chat_completions", "custom_report_details", "debug_sample", "delete_chat", "ping", "reset_chat", "resource_pack_pop",
        "resource_pack_push", "set_chunk_cache_radius", "set_simulation_distance", "start_configuration", "tab_list", "teleport_entity",
        "test_instance_block_status", "custom_query", "cookie_request", "show_dialog", "clear_dialog", "store_cookie", "transfer",
        "projectile_power", "ticking_step", "ticking_state", "bundle_delimiter")


def run(context):
    server = context.server
    packets = Packets(context.reports)
    players = {}
    server.setup("fill -3 -61 -3 20 -61 20 stone")
    for name in ("alice", "bob"):
        players[name] = Bare(server, packets, name)
        server.clients.append(players[name])
    server.setup("?tp alice 0.5 -60 0.5", "?tp bob 4.5 -60 0.5")
    names = set()

    def caused(*commands, settle=1.0):
        begin = {name: len(client.rows) for name, client in players.items()}
        for command in commands:
            server.ask(command)
        time.sleep(settle)
        found = {}
        for name, client in players.items():
            client.fence()
            rows = client.rows[begin[name]:]
            riding = {unvar(row[2])[0] for row in client.rows if row[1] == "set_passengers"}
            found[name] = [[packet, ("vehicle " if unvar(fields)[0] in riding else "") + unvar(fields)[1].hex()]
                           for _, packet, fields in rows if packet in PLACES]
        return found

    for kind, nbt in (("oak_boat", ""), ("minecart", ""), ("pig", ",NoAI:1b"), ("horse", ",Tame:1b,NoAI:1b"), ("armor_stand", "")):
        context.case(f"{kind} mounted", lambda: caused(f'summon {kind} 2.5 -60 2.5 {{Tags:["ridden"]{nbt}}}', "ride alice mount @e[tag=ridden,limit=1]"))
        context.case(f"{kind} moved 3 blocks", lambda: caused("tp @e[tag=ridden] 5.5 -60 2.5"))
        context.case(f"{kind} moved and turned", lambda: caused("tp @e[tag=ridden] 5.5 -60 5.5 90 10"))
        context.case(f"{kind} moved 12 blocks", lambda: caused("tp @e[tag=ridden] 5.5 -60 17.5"))
        context.case(f"{kind} moved back relative", lambda: caused("execute as @e[tag=ridden] at @s run tp @s ~ ~ ~-12"))
        context.case(f"{kind} rider moved", lambda: caused("tp alice 0.5 -60 0.5"))
        context.case(f"{kind} empty moved 12 blocks", lambda: caused("tp @e[tag=ridden] 5.5 -60 17.5"))
        context.case(f"{kind} empty moved 3 blocks", lambda: caused("tp @e[tag=ridden] 5.5 -60 14.5"))
        server.ask("kill @e[tag=ridden]")
    context.case("bob moved 12 blocks", lambda: caused("tp bob 4.5 -60 12.5"))
    context.case("bob to alice", lambda: caused("tp bob alice"))

    def everything():
        for command in ("reload", "datapack list", "tick freeze", "tick step 2", "tick unfreeze", "difficulty hard", "defaultgamemode creative",
                        "gamerule reducedDebugInfo true", "gamerule reducedDebugInfo false", "gamerule doImmediateRespawn true", "title alice title \"a\"",
                        "worldborder set 100 1", "scoreboard objectives add a dummy", "team add a", "bossbar add lab:a \"a\"",
                        "summon fireball 4 -50 4 {Motion:[0.0,0.1,0.0],acceleration_power:0.1d}", "stopsound alice", "recipe give alice *",
                        "advancement grant alice everything", "spectate", "spawnpoint alice", "setworldspawn 1 -60 1", "kick bob"):
            server.ask(command)
        client = players["alice"]
        for command in ("me a", "say a", "tell alice a", "list", "help"):
            client.send("chat_command", text(command))
            time.sleep(.5)
        client.send("client_information", text("de_de") + bytes([8, 0, 1, 127, 1, 0, 1, 0]))
        time.sleep(1)
        client.fence()
        for other in players.values():
            names.update(row[1] for row in other.rows)
        return {name: name in names for name in RARE}

    context.case("rare packets", everything)
