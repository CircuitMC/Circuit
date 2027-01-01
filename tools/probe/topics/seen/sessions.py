# SPDX-License-Identifier: AGPL-3.0-only
"""Alice acts and bob watches from four blocks away. Each case is one action and has all packets that
either of them received until the action was over, in order. Own entity numbers read as the name
of the player. Long packets are a hash and a length, chunks also have their column. Answers to
keep-alives and the world time, which comes every second, are left out.
"""
import hashlib
import struct
import time

from probekit.bare import Bare, Packets, f32, f64, i16, i8, position, text, unvar, varint

SKIP = {"keep_alive", "set_time", "command_suggestions"}
NUMBERED = {"add_entity", "animate", "entity_event", "entity_position_sync", "hurt_animation", "move_entity_pos", "move_entity_pos_rot",
            "move_entity_rot", "player_combat_kill", "remove_mob_effect", "rotate_head", "set_entity_data", "set_entity_motion",
            "set_equipment", "update_attributes", "update_mob_effect", "teleport_entity", "take_item_entity", "damage_event", "login"}


def run(context):
    server, version = context.server, context.version
    packets = Packets(context.reports)
    players, numbers = {}, {}

    def shown(state, name, fields):
        label = name if state == "play" else f"{state}:{name}"
        if state != "play":
            return [label, fields.hex() if len(fields) < 200 else f"{hashlib.sha1(fields).hexdigest()[:12]} {len(fields)}"]
        prefix = ""
        if name in NUMBERED:
            number, rest = unvar(fields)
            if name in ("entity_event", "login"):   # a plain integer
                number, rest = struct.unpack(">i", fields[:4])[0], fields[4:]
            prefix, fields = numbers.get(number, "other") + " ", rest
        if name in ("level_chunk_with_light", "light_update"):
            prefix, fields = ("{} {} ".format(*struct.unpack(">ii", fields[:8])), fields[8:]) if name != "light_update" else ("", fields)
        return [label, prefix + (fields.hex() if len(fields) < 300 else f"{hashlib.sha1(fields).hexdigest()[:12]} {len(fields)}")]

    def enter(name):
        client = Bare(server, packets, name)
        server.clients.append(client)
        players[name] = client
        numbers[client.entity] = name
        return client

    def watched(action, settle=1.0):
        """The packets of everyone who is there, from just before the action to the end of the wait."""
        begin = {id(client): len(client.rows) for client in players.values()}
        action()
        time.sleep(settle)
        for client in players.values():
            if not client.ended:
                client.fence()
        return {name: [shown(*row) for row in client.rows[begin.get(id(client), 0):] if row[1] not in SKIP and b"probe-mark-" not in row[2]]
                for name, client in players.items()}

    def case(name, action, settle=1.0):
        context.case(name, lambda: watched(action, settle))

    console = lambda *lines: lambda: server.setup(*["?" + line for line in lines])
    server.setup("fill -3 -61 -3 20 -61 20 stone", "fill 4 -61 4 6 -61 6 dirt", 'setblock 3 -60 0 chest{Items:[{Slot:0b,id:"stone",count:5}]}')
    case("alice joins", lambda: enter("alice"), 2)
    case("bob joins", lambda: enter("bob"), 2)
    alice = lambda: players["alice"]
    case("teleports", console("tp alice 0.5 -60 0.5 0 0", "tp bob 4.5 -60 0.5 90 0"))
    sequence = [0]

    def next_sequence():
        sequence[0] += 1
        return varint(sequence[0])

    def walk(steps, start, step, flags=b"\1", turn=None):
        for n in range(1, steps + 1):
            x, z = start[0], start[1] + step * n
            if turn is None:
                alice().send("move_player_pos", f64(x, -60, z) + flags)
            else:
                alice().send("move_player_pos_rot", f64(x, -60, z) + f32(turn * n, 10) + flags)
            time.sleep(.05)

    case("walk", lambda: walk(10, (.5, .5), .2))
    case("walk and turn", lambda: walk(10, (.5, 2.5), -.2, turn=9))
    case("turn", lambda: alice().send("move_player_rot", f32(45, -20) + b"\1"))

    def jump():
        for height in (.42, .753, 1.001, 1.166, 1.249, 1.249, 1.171, 1.015, .783, .477, .099, 0):
            alice().send("move_player_pos", f64(.5, -60 + height, .5) + (b"\0" if height else b"\1"))
            time.sleep(.05)

    case("jump", jump)
    command = lambda action: alice().send("player_command", varint(alice().entity) + varint(action) + varint(0))
    modern = version.can("test_blocks")
    sneak = lambda on: alice().send("player_input", b"\x20" if on else b"\0") if modern else command(0 if on else 1)
    case("sneak", lambda: sneak(True))
    case("stand up", lambda: sneak(False))
    case("sprint", lambda: command(1 if modern else 3))
    case("stop sprinting", lambda: command(2 if modern else 4))
    case("swing", lambda: alice().send("swing", varint(0)))
    case("armor and sword", console("item replace entity alice armor.chest with iron_chestplate", "item replace entity alice hotbar.0 with iron_sword",
                                    "item replace entity alice hotbar.1 with cobblestone 8", "item replace entity alice hotbar.2 with bread 3"))
    case("select the second slot", lambda: alice().send("set_carried_item", i16(1)))

    def dig():
        place = position(1, -61, 1)
        alice().send("player_action", varint(0) + place + i8(1) + next_sequence())
        for _ in range(3):
            alice().send("swing", varint(0))
            time.sleep(.2)
        alice().send("player_action", varint(1) + place + i8(1) + next_sequence())

    case("dig and give up", dig)

    def dig_dirt():
        place = position(4, -61, 4)
        alice().send("player_action", varint(0) + place + i8(1) + next_sequence())
        time.sleep(1)
        alice().send("player_action", varint(2) + place + i8(1) + next_sequence())

    case("dig dirt", dig_dirt, 2)
    use_on = lambda place: alice().send("use_item_on", varint(0) + place + varint(1) + f32(.5, 1, .5) + b"\0\0" + next_sequence())
    case("place a block", lambda: use_on(position(2, -61, 2)))
    case("open a chest", lambda: use_on(position(3, -60, 0)))

    def window():
        for _, name, fields in reversed(alice().rows):
            if name == "open_screen":
                return unvar(fields)[0]
        return 1

    case("take a stack", lambda: alice().send("container_click", varint(window()) + varint(1) + i16(0) + i8(0) + varint(1) + varint(0) + b"\0"))
    case("close the chest", lambda: alice().send("container_close", varint(window())))

    def hit():
        alice().send("set_carried_item", i16(0))
        time.sleep(1)
        alice().send("interact", varint(players["bob"].entity) + varint(1) + b"\0")
        alice().send("swing", varint(0))

    case("near bob", console("tp bob 2.5 -60 0.5 90 0"))
    case("hit bob", hit)
    case("chat", lambda: alice().send("chat", text("hello") + bytes(16) + b"\0" + varint(0) + bytes(3) + b"\0" * modern))
    case("whisper", lambda: alice().send("chat_command", text("tell bob hi")))
    case("effect", console("effect give alice speed 1 1"), 2)
    case("experience", console("xp add alice 10 points"))
    case("a pig", console('summon pig 2.5 -60 5.5 {NoAI:1b,Tags:["pig"]}'))
    case("the pig dies", console("kill @e[tag=pig]"), 2)
    case("creative", console("gamemode creative alice"))
    case("survival", console("gamemode survival alice"))
    case("time and weather", console("time set 6000", "weather rain 1000"))
    case("clear weather", console("weather clear"))
    case("to the nether", console("execute in the_nether run tp alice 0.5 200 0.5"), 2)
    case("back", console("execute in overworld run tp alice 0.5 -60 0.5"), 2)
    case("bob dies", console("kill bob"), 2)
    case("bob respawns", lambda: players["bob"].send("client_command", varint(0)), 2)

    def leave():
        alice().quit()
        time.sleep(1)

    case("alice leaves", leave)
    case("alice returns", lambda: enter("alice"), 2)
