# SPDX-License-Identifier: AGPL-3.0-only
"""Each row names one input of one player. `got` has the packets that followed it until the
second answer of the game thread, `end` whether the connection was closed. Alice is an
operator, bob is not. A closed connection is replaced by a new one of the same name, so a
later row does not start from an earlier mistake. Entity numbers vary between runs.
"""
import re
import time

from probekit import ProbeError
from probekit.bare import Bare, Packets, f32, f64, i16, i32, i64, i8, position, text, unvar, uuid, varint

NAN, INF = float("nan"), float("inf")
ID = uuid(7, 9)
MARKS = {uuid(1 << 32 | 2, 3 << 32 | 4): "stand", uuid(1 << 32 | 2, 3 << 32 | 5): "item"}


def inputs(own, stand, item, modern):
    """[row name, packet, fields]. A name that starts with '!' is for the operator alone."""
    near, far = position(2, -60, 2), position(5000, 70, 5000)
    chest = position(2, -60, 4)
    flat = lambda mode=0: (varint(0), b"\0", b"\1", b"\1")[mode]
    empty = b"\0"   # an empty stack in both window click layouts
    rows = [
        ["ping", "ping_request", i64(0x0102030405060708)],
        ["ping short", "ping_request", i32(5)],
        ["entity tag own", "entity_tag_query", varint(3) + varint(own)],
        ["entity tag stand", "entity_tag_query", varint(4) + varint(stand)],
        ["entity tag missing", "entity_tag_query", varint(5) + varint(999999)],
        ["block tag chest", "block_entity_tag_query", varint(6) + chest],
        ["block tag stone", "block_entity_tag_query", varint(7) + position(2, -61, 4)],
        ["block tag far", "block_entity_tag_query", varint(8) + far],
        ["difficulty hard", "change_difficulty", b"\3"],
        ["difficulty hard again", "change_difficulty", b"\3"],
        ["difficulty beyond", "change_difficulty", b"\4"],
        ["difficulty 255", "change_difficulty", b"\xff"],
        ["difficulty normal", "change_difficulty", b"\2"],
        ["sample kind 1", "debug_sample_subscription", b"\1"],
        ["pong", "pong", i32(77)],
        *([f"pack status {n}", "resource_pack", ID + varint(n)] for n in range(9)),
        ["configuration acknowledged", "configuration_acknowledged", b""],
        ["tick end", "client_tick_end", b""],
        ["tick end long", "client_tick_end", b"\1"],
        ["chat ack 0", "chat_ack", varint(0)],
        ["chat ack 1", "chat_ack", varint(1)],
        ["chat ack -1", "chat_ack", varint(-1)],
        ["cookie absent", "cookie_response", text("lab:cookie") + b"\0"],
        ["cookie present", "cookie_response", text("lab:cookie") + b"\1" + varint(3) + b"abc"],
        ["cookie bad name", "cookie_response", text("Lab cookie") + b"\0"],
        ["keep alive", "keep_alive", i64(12345)],
        ["teleport 9999", "accept_teleportation", varint(9999)],
        ["teleport -1", "accept_teleportation", varint(-1)],
        ["close window 9", "container_close", varint(9)],
        ["click window 9", "container_click", varint(9) + varint(0) + i16(3) + i8(0) + varint(0) + varint(0) + empty],
        ["click slot 500", "container_click", varint(0) + varint(0) + i16(500) + i8(0) + varint(0) + varint(0) + empty],
        ["click slot -5", "container_click", varint(0) + varint(0) + i16(-5) + i8(0) + varint(0) + varint(0) + empty],
        ["click mode 7", "container_click", varint(0) + varint(0) + i16(3) + i8(0) + varint(7) + varint(0) + empty],
        ["click mode -1", "container_click", varint(0) + varint(0) + i16(3) + i8(0) + varint(-1) + varint(0) + empty],
        ["click swap 99", "container_click", varint(0) + varint(0) + i16(3) + i8(99) + varint(2) + varint(0) + empty],
        ["click 129 changes", "container_click", varint(0) + varint(0) + i16(3) + i8(0) + varint(0) + varint(129)
         + (i16(3) + empty) * 129 + empty],
        ["button window 9", "container_button_click", varint(9) + varint(0)],
        ["held 4", "set_carried_item", i16(4)],
        ["held 9", "set_carried_item", i16(9)],
        ["held -1", "set_carried_item", i16(-1)],
        ["held 0", "set_carried_item", i16(0)],
        ["fly", "player_abilities", b"\2"],
        ["fly all bits", "player_abilities", b"\xff"],
        ["swing 0", "swing", varint(0)],
        ["swing 2", "swing", varint(2)],
        ["swing -1", "swing", varint(-1)],
        ["command action 1", "client_command", varint(1)],
        ["command action 0 alive", "client_command", varint(0)],
        ["command action 5", "client_command", varint(5)],
        ["move nan", "move_player_pos", f64(NAN, -60, 0) + b"\1"],
        ["move infinite", "move_player_pos", f64(INF, -60, 0) + b"\1"],
        ["move yaw nan", "move_player_rot", f32(NAN, 0) + b"\1"],
        ["move pitch infinite", "move_player_rot", f32(0, INF) + b"\1"],
        ["move pitch 400", "move_player_rot", f32(0, 400) + b"\1"],
        ["move 1e30", "move_player_pos", f64(1e30, -60, 0) + b"\1"],
        ["move 200 blocks", "move_player_pos", f64(200.5, -60, 0.5) + b"\1"],
        ["move short", "move_player_pos", f64(1, 2)],
        ["vehicle without one", "move_vehicle", f64(1, -60, 1) + f32(0, 0) + b"\1"],
        ["vehicle nan", "move_vehicle", f64(NAN, -60, 1) + f32(0, 0) + b"\1"],
        ["paddle without boat", "paddle_boat", b"\1\1"],
        ["place far", "use_item_on", varint(0) + far + varint(1) + f32(.5, .5, .5) + b"\0\0" + varint(900)],
        ["place cursor nan", "use_item_on", varint(0) + near + varint(1) + f32(NAN, .5, .5) + b"\0\0" + varint(901)],
        ["place cursor 9", "use_item_on", varint(0) + near + varint(1) + f32(9, .5, .5) + b"\0\0" + varint(902)],
        ["place face 9", "use_item_on", varint(0) + near + varint(9) + f32(.5, .5, .5) + b"\0\0" + varint(903)],
        ["place hand 3", "use_item_on", varint(3) + near + varint(1) + f32(.5, .5, .5) + b"\0\0" + varint(904)],
        ["place sequence -1", "use_item_on", varint(0) + near + varint(1) + f32(.5, .5, .5) + b"\0\0" + varint(-1)],
        ["use hand 2", "use_item", varint(2) + varint(905) + f32(0, 0)],
        ["use sequence -1", "use_item", varint(0) + varint(-1) + f32(0, 0)],
        ["use yaw nan", "use_item", varint(0) + varint(906) + f32(NAN, 0)],
        ["dig action 9", "player_action", varint(9) + near + b"\1" + varint(907)],
        ["dig face 9", "player_action", varint(0) + near + b"\x09" + varint(908)],
        ["dig far", "player_action", varint(0) + far + b"\1" + varint(909)],
        ["dig sequence -1", "player_action", varint(1) + near + b"\1" + varint(-1)],
        ["attack missing", "interact", varint(999999) + varint(1) + b"\0"],
        ["attack self", "interact", varint(own) + varint(1) + b"\0"],
        ["attack item", "interact", varint(item) + varint(1) + b"\0"],
        ["interact self", "interact", varint(own) + varint(0) + varint(0) + b"\0"],
        ["interact item", "interact", varint(item) + varint(0) + varint(0) + b"\0"],
        ["interact action 3", "interact", varint(stand) + varint(3) + varint(0) + b"\0"],
        ["interact point nan", "interact", varint(stand) + varint(2) + f32(NAN, 0, 0) + varint(0) + b"\0"],
        ["rename without anvil", "rename_item", text("name")],
        ["rename 32768", "rename_item", text("n" * 32768)],
        ["trade without window", "select_trade", varint(0)],
        ["beacon without window", "set_beacon", b"\0\0"],
        ["beacon effect 999", "set_beacon", b"\1" + varint(999) + b"\0"],
        ["recipe 99999", "place_recipe", varint(0) + varint(99999) + b"\0"],
        ["recipe -1", "place_recipe", varint(0) + varint(-1) + b"\0"],
        ["recipe window 9", "place_recipe", varint(9) + varint(0) + b"\0"],
        ["recipe seen 99999", "recipe_book_seen_recipe", varint(99999)],
        ["recipe book 4", "recipe_book_change_settings", varint(4) + b"\1\1"],
        ["recipe book 0", "recipe_book_change_settings", varint(0) + b"\1\1"],
        ["book slot 0 empty", "edit_book", varint(0) + varint(1) + text("page") + b"\0"],
        ["book slot 60", "edit_book", varint(60) + varint(1) + text("page") + b"\0"],
        ["book 101 pages", "edit_book", varint(0) + varint(101) + text("p") * 101 + b"\0"],
        ["sign far", "sign_update", far + b"\1" + text("a") * 4],
        ["sign not one", "sign_update", near + b"\1" + text("a") * 4],
        ["sign line 385", "sign_update", near + b"\1" + text("a" * 385) * 4],
        ["creative slot survival", "set_creative_mode_slot", i16(36) + varint(1) + varint(1) + b"\0\0"],
        ["creative slot short", "set_creative_mode_slot", i16(36) + varint(1)],
        ["bundle slot 1", "bundle_item_selected", varint(1) + varint(0)],
        ["bundle slot 900", "bundle_item_selected", varint(900) + varint(0)],
        ["bundle slot -1", "bundle_item_selected", varint(-1) + varint(0)],
        ["bundle index -1", "bundle_item_selected", varint(1) + varint(-1)],
        ["bundle index -2", "bundle_item_selected", varint(1) + varint(-2)],
        ["slot state without crafter", "container_slot_state_changed", varint(0) + varint(0) + b"\1"],
        ["chunk rate nan", "chunk_batch_received", f32(NAN)],
        ["chunk rate -1", "chunk_batch_received", f32(-1)],
        ["chunk rate 9", "chunk_batch_received", f32(9)],
        ["suggestions 32501", "command_suggestion", varint(4000) + text("/" + "a" * 32500)],
        ["suggestions text", "command_suggestion", varint(4001) + text("al")],
        ["brand", "custom_payload", text("minecraft:brand") + text("probe")],
        ["payload unknown", "custom_payload", text("lab:control") + b"probe"],
        ["payload 32767", "custom_payload", text("lab:control") + b"x" * 32767],
        ["payload 32768", "custom_payload", text("lab:control") + b"x" * 32768],
        ["payload bad name", "custom_payload", text("Lab Control") + b"x"],
        ["payload register", "custom_payload", text("minecraft:register") + b"lab:control"],
        ["settings view -5", "client_information", text("en_us") + bytes([251, 0, 1, 127, 1, 0, 1, 0])],
        ["settings view 120", "client_information", text("en_us") + bytes([120, 0, 1, 127, 1, 0, 1, 0])],
        ["settings chat 3", "client_information", text("en_us") + bytes([2, 3, 1, 127, 1, 0, 1, 0])],
        ["settings hand 2", "client_information", text("en_us") + bytes([2, 0, 1, 127, 2, 0, 1, 0])],
        ["settings locale 17", "client_information", text("a" * 17) + bytes([2, 0, 1, 127, 1, 0, 1, 0])],
        ["settings locale empty", "client_information", text("") + bytes([2, 0, 1, 127, 1, 0, 1, 0])],
        ["settings skin 0", "client_information", text("en_us") + bytes([2, 0, 1, 0, 0, 0, 1, 0])],
        ["player command 20", "player_command", varint(own) + varint(20) + varint(0)],
        ["player command other", "player_command", varint(999999) + varint(3) + varint(0)],
        ["player command jump 900", "player_command", varint(own) + varint(5) + varint(900)],
        ["player input", "player_input", b"\xff"],
        ["player loaded again", "player_loaded", b""],
        ["spectate self", "teleport_to_entity", uuid(1, 2)],
        ["pick block", "pick_item_from_block", near + b"\0"],
        ["pick block far", "pick_item_from_block", far + b"\0"],
        ["pick entity 999999", "pick_item_from_entity", varint(999999) + b"\0"],
        ["advancement tab", "seen_advancements", varint(0) + text("minecraft:story/root")],
        ["advancement tab missing", "seen_advancements", varint(0) + text("lab:none")],
        ["advancement tab bad", "seen_advancements", varint(0) + text("No Name")],
        ["advancement tab close", "seen_advancements", varint(1)],
        ["advancement action 2", "seen_advancements", varint(2)],
        ["command block", "set_command_block", near + text("say x") + varint(0) + b"\0"],
        ["command block mode 9", "set_command_block", near + text("say x") + varint(9) + b"\0"],
        ["command cart", "set_command_minecart", varint(stand) + text("say x") + b"\0"],
        ["jigsaw", "set_jigsaw_block", near + text("a:b") * 3 + text("air") + text("rollable") + varint(0) * 2],
        ["jigsaw generate", "jigsaw_generate", near + varint(3) + b"\0"],
        ["structure block", "set_structure_block", near + varint(0) + varint(0) + text("a:b") + bytes(6) + varint(0) + varint(0)
         + text("") + f32(1) + varint(0) + b"\0"],
        ["chat section sign", "chat", text("a\u00a7b") + i64(0) + i64(0) + b"\0" + varint(0) + bytes(3) + b"\0" * modern],
        ["chat 257", "chat", text("a" * 257) + i64(0) + i64(0) + b"\0" + varint(0) + bytes(3) + b"\0" * modern],
        ["chat old", "chat", text("hello") + i64(0) + i64(0) + b"\0" + varint(0) + bytes(3) + b"\0" * modern],
        ["chat offset 5", "chat", text("hello") + i64(0) + i64(0) + b"\0" + varint(5) + bytes(3) + b"\0" * modern],
        ["command empty", "chat_command", text("")],
        ["command section sign", "chat_command", text("say \u00a7")],
        ["command unknown", "chat_command", text("lab")],
        ["command 32768", "chat_command", text("a" * 32768)],
        ["command surrogate", "chat_command", text("say \ud800")],
        ["text not utf-8", "chat_command", varint(4) + b"\xff\xfe\xfd\xfc"],
        ["text negative length", "chat_command", varint(-1) + b"abc"],
        ["chat session", "chat_session_update", ID + i64(0) + varint(4) + b"abcd" + varint(4) + b"abcd"],
        ["truncated", "move_player_pos_rot", b"\0\1"],
        ["trailing", "swing", varint(0) + b"\1\2\3"],
        ["trailing move", "move_player_status_only", b"\1\1"],
    ]
    if modern:
        rows += [
            ["mode creative", "change_game_mode", varint(1)],
            ["mode survival", "change_game_mode", varint(0)],
            ["mode 9", "change_game_mode", varint(9)],
            ["click action", "custom_click_action", text("lab:act") + varint(1) + b"\0"],
            ["click action without length", "custom_click_action", text("lab:act") + varint(0)],
            ["click action string", "custom_click_action", text("lab:act") + varint(5) + b"\x08\0\2ab"],
            *([f"click action of {n}", "custom_click_action", text("lab:act") + varint(n) + b"\x07" + i32(n - 5) + bytes(n - 5)]
              for n in (65536, 65537)),
            ["click action compound", "custom_click_action", text("lab:act") + varint(2) + b"\x0a\0"],
            ["click action bad length", "custom_click_action", text("lab:act") + varint(9) + b"\x0a\0"],
            ["test block", "set_test_block", near + varint(0) + text("message")],
            ["test block real", "set_test_block", position(6, -60, 4) + varint(1) + text("message")],
            ["test block mode 9", "set_test_block", position(6, -60, 4) + varint(9) + text("message")],
            *([f"test instance action {n}", "test_instance_block_action", position(8, -60, 4) + varint(n) + b"\0"
               + varint(0) * 3 + varint(0) + b"\0" + varint(0) + b"\0"] for n in range(8)),
        ]
    return rows


def packed(data):
    """The bytes in hex, where `61*300` stands for 300 equal ones."""
    parts = []
    for run in re.finditer(rb"(.)\1{31,}|(?:(?!(.)\2{31}).)+", data, re.S):
        found = run.group()
        parts.append(f"{found[0]:02x}*{len(found)}" if run.group(1) else found.hex())
    return " ".join(parts)


def run(context):
    server, version = context.server, context.version
    packets = Packets(context.reports)
    modern = version.can("test_blocks")
    server.setup("fill -2 -61 -2 14 -61 14 stone", 'setblock 2 -60 4 chest{Items:[{Slot:3b,id:"stone",count:5}]}')
    # Entities summoned before the column has loaded its own do not always stay. Everyone who enters
    # summons them again until they are seen; a number that exists is refused.
    marked = ('summon armor_stand 2.5 -60 0.5 {Tags:["stand"],NoGravity:1b,UUID:[I;1,2,3,4]}',
              'summon item 1.5 -60 2.5 {Tags:["item"],NoGravity:1b,Age:-32768,PickupDelay:32767,UUID:[I;1,2,3,5],'
              'Item:{id:"minecraft:stone",count:1}}')
    if modern:
        server.setup("setblock 6 -60 4 test_block[mode=log]", "setblock 8 -60 4 test_instance_block")
    here = {}

    def enter(name):
        here.clear()
        client = Bare(server, packets, name)
        server.clients.append(client)
        server.ask(f"tp {name} 0.5 -60 0.5")
        client.fence()

        def found():
            for _, packet, fields in client.rows:
                if packet == "add_entity" and unvar(fields)[1][:16] in MARKS:
                    here[MARKS[unvar(fields)[1][:16]]] = unvar(fields)[0]
            return len(here) == len(MARKS)

        # Who stands still after joining is not shown what stands still, too.
        for turn in range(10):
            client.send("move_player_pos", f64(.5, -60, .7 if turn % 2 else .8) + b"\1")
            if client.wait(found, 3):
                server.ask(f"tp {name} 0.5 -60 0.5")
                break
            for command in marked:
                server.ask(command)
        else:
            rows = [row[1] for row in client.rows]
            raise ProbeError(f"{name} sees only {sorted(here)}: {rows.count('add_entity')} entities, "
                             f"{rows.count('level_chunk_with_light')} columns, {server.ask('execute as @e run data get entity @s Pos')}")
        client.fence()
        return client

    def outcome(name, packet, fields):
        client = players.get(name)
        if client is None or client.ended:
            client = players[name] = enter(name)
        begin = len(client.rows)
        client.send(packet, fields)
        return {"packet": packet, "sent": packed(fields), **client.result(begin)}

    players = {}
    for name in ("alice", "bob"):
        players[name] = enter(name)
    for name in ("alice", "bob"):
        for row, packet, fields in inputs(players[name].entity, here["stand"], here["item"], modern):
            # The own number changes with each entry.
            if row in ("entity tag own", "attack self", "interact self", "player command 20", "player command jump 900"):
                if players[name].ended:
                    players[name] = enter(name)
                fields = next(f for r, _, f in inputs(players[name].entity, here["stand"], here["item"], modern) if r == row)
            context.case(f"{name} {row}", lambda: outcome(name, packet, fields))
            if row == "fly all bits" or row.startswith("mode "):
                server.setup(f"?gamemode survival {name}")
                time.sleep(.2)

    def frames(name, data, compressed=True):
        client = enter("carol")
        begin = len(client.rows)
        client.bytes(data)
        result = client.result(begin, timeout=5)
        client.close()
        time.sleep(0.3)
        return result

    import zlib
    brand = varint(packets.id("play", "custom_payload")) + text("lab:a")
    squeezed = lambda declared, actual: varint(declared) + zlib.compress(brand + bytes(actual - len(brand)))
    sized = lambda body: varint(len(body)) + body
    for name, data in (("frame length 0", b"\0"), ("frame of 4 length bytes", b"\xff\xff\xff\xff\1"),
                       ("frame inner size 1", varint(2) + varint(1) + b"x"),
                       ("frame inner size 9000000", varint(5) + varint(9000000) + b"x"),
                       ("frame bad deflate", varint(6) + varint(400) + b"abcd"),
                       ("frame unknown packet", varint(3) + b"\0" + varint(200)),
                       ("frame plain of 255", sized(b"\0" + brand + bytes(255 - len(brand)))),
                       ("frame plain of 256", sized(b"\0" + brand + bytes(256 - len(brand)))),
                       ("frame plain of 30000", sized(b"\0" + brand + bytes(30000 - len(brand)))),
                       ("frame inner size right", sized(squeezed(400, 400))),
                       ("frame inner size more than declared", sized(squeezed(400, 500))),
                       ("frame inner size less than declared", sized(squeezed(400, 300))),
                       ("frame inner size and more input", sized(squeezed(400, 400) + b"more")),
                       ("frame inner size cut", sized(squeezed(400, 400)[:-6])),
                       ("frame inner size -1", sized(varint(-1) + b"x")),
                       ("frame negative packet", sized(b"\0" + varint(-1))),
                       ("frame without packet", varint(1) + b"\0")):
        context.case(name, lambda: frames(name, data))

    def sampling(name):
        """Two subscriptions ten seconds apart show how long one of them lasts."""
        client = players[name] = enter(name) if players[name].ended else players[name]
        begin, start, seen = len(client.rows), time.monotonic(), []
        client.send("debug_sample_subscription", b"\0")
        client.wait(lambda: False, 14)
        for _, packet, fields in client.rows[begin:]:
            if packet == "debug_sample":
                seen.append(fields)
        return {"first": seen[0].hex()[:2] if seen else None, "lengths": sorted({len(f) for f in seen}),
                "kinds": sorted({f[-1] for f in seen}), "more than 150": len(seen) > 150, "fewer than 260": len(seen) < 260,
                "count": len(seen), "seconds": round(time.monotonic() - start)}

    for name in ("alice", "bob"):
        context.case(f"{name} samples", lambda: sampling(name))

    def spam():
        client = players["bob"] = enter("bob")
        begin = len(client.rows)
        body = lambda n: text(f"m{n}") + i64(int(time.time() * 1000)) + i64(0) + b"\0" + varint(0) + bytes(3) + b"\0" * modern
        for n in range(15):
            client.send("chat", body(n))
        return client.result(begin)

    context.case("chat spam", spam)

    # A lock cannot be taken back, so it comes last.
    change = lambda value: ("change_difficulty", bytes([value]))
    for name, row, packet, fields in (
            ("bob", "lock", "lock_difficulty", b"\1"), ("alice", "lock off", "lock_difficulty", b"\0"),
            ("alice", "lock byte", "lock_difficulty", b"\5"), ("alice", "locked change", *change(3)),
            ("alice", "locked command", "chat_command", text("difficulty easy")), ("alice", "locked change again", *change(3)),
            ("alice", "lock off again", "lock_difficulty", b"\0"), ("alice", "unlocked change", *change(1))):
        context.case(f"{name} {row}", lambda: outcome(name, packet, fields))
    context.case("still online", lambda: server.ask("list"))
