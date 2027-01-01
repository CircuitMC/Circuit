# SPDX-License-Identifier: AGPL-3.0-only
"""Every case is a connection of its own. `got` has the packets the server sent after the
named input and `end` whether the connection had ended after the wait.
The input arrives either as the first login packet, after the login was accepted, in place
of the pack selection, after the selection, or together with the last acknowledgement.
"""
import struct
import time

from probekit import ProbeError
from probekit.bare import Bare, Packets, i32, i64, text, uuid, unvar, varint
from probekit.server import offline_uuid

SKIP = {"registry_data", "update_tags", "keep_alive"}


def run(context):
    server, version = context.server, context.version
    packets = Packets(context.reports)
    modern = version.can("dialogs")
    protocol = server.protocol

    def connect(**options):
        return Bare(server, packets, "early", join=False, answer=False, **options)

    def outcome(client, begin, wait=1.5, skip=SKIP):
        client.wait(lambda: False, wait)
        result = {"got": client.since(begin, skip), "end": client.ended}
        client.quit()
        return result

    def waiting(client, name):
        if not client.wait(lambda: any(row[1] == name for row in client.rows), 90):
            raise ProbeError(f"no {name}: {client.since(0, SKIP)[-3:]}")

    def first(packet, fields, **options):
        client = connect(**options)
        client.send(packet, fields, state="login")
        return outcome(client, 0)

    hello = lambda name: text(name) + bytes.fromhex(offline_uuid(name).replace("-", ""))
    for name in ("a", "a b", "x" * 16, "x" * 17, "", "n\u00e9", "a\u00a7b", "1_2"):
        context.case(f"name {name!r}", lambda: first("hello", hello(name)))
    context.case("name without id", lambda: first("hello", text("early")))
    context.case("name with more", lambda: first("hello", hello("early") + b"\1"))
    context.case("key first", lambda: first("key", varint(1) + b"a" + varint(1) + b"b"))
    context.case("plugin answer first", lambda: first("custom_query_answer", varint(1) + b"\0"))
    context.case("acknowledged first", lambda: first("login_acknowledged", b""))
    context.case("cookie first", lambda: first("cookie_response", text("lab:c") + b"\0"))
    for other in (0, -1, 47, 753, 754, protocol - 1, protocol + 1, 1 << 30):
        context.case(f"protocol {other}", lambda: first("hello", hello("early"), version=other))
    for intention in (0, 4, -1):
        context.case(f"intention {intention}", lambda: first("hello", hello("early"), intention=intention))

    def status(*sent):
        client = connect(intention=1)
        client.state = "status"
        for packet, fields in sent:
            client.send(packet, fields)
            client.wait(lambda: False, .3)
        result = outcome(client, 0, 1)
        for row in result["got"]:
            if row[0].endswith("status_response"):
                row[1] = "status"
        return result

    request, ping = ("status_request", b""), ("ping_request", i64(5))
    for name, sent in (("request", [request]), ("request ping", [request, ping]), ("ping", [ping]), ("twice", [request, request]),
                       ("ping request", [ping, request]), ("ping twice", [request, ping, ping]),
                       ("request with more", [("status_request", b"\1")]), ("ping short", [("ping_request", i32(5))])):
        context.case("status " + name, lambda: status(*sent))

    def accepted():
        client = connect()
        client.hello()
        waiting(client, "login_finished")
        return client

    def after_login(*sent):
        client = accepted()
        begin = len(client.rows)
        for packet, fields in sent:
            client.send(packet, fields, state="login")
        return outcome(client, begin)

    for name, sent in (("hello again", [("hello", hello("early"))]), ("key", [("key", varint(1) + b"a" + varint(1) + b"b")]),
                       ("plugin answer", [("custom_query_answer", varint(1) + b"\0")]),
                       ("cookie", [("cookie_response", text("lab:c") + b"\0")]),
                       ("acknowledged with more", [("login_acknowledged", b"\1")]), ("nothing", [])):
        context.case("accepted, " + name, lambda: after_login(*sent))

    information = text("en_us") + bytes([2, 0, 1, 127, 1, 0, 1, 0])

    def configuring(client):
        client.state = "configuration"   # before the answers to the next packet arrive
        client.send("login_acknowledged", state="login")
        client.send("client_information", information)
        waiting(client, "select_known_packs")
        return next(row[2] for row in client.rows if row[1] == "select_known_packs")

    def early(sent, stage):
        client = accepted()
        offer = configuring(client)
        if stage == "selected":
            client.send("select_known_packs", offer)
            waiting(client, "finish_configuration")
        begin = len(client.rows)
        for packet, fields in sent:
            client.send(packet, offer if fields is None else fields)
        return outcome(client, begin)

    pack = uuid(7, 9)
    inputs = [
        ("nothing", []), ("ping answer", [("pong", i32(5))]), ("keep alive", [("keep_alive", i64(5))]),
        ("cookie absent", [("cookie_response", text("lab:c") + b"\0")]),
        ("cookie present", [("cookie_response", text("lab:c") + b"\1" + varint(2) + b"ab")]),
        *((f"pack status {n}", [("resource_pack", pack + varint(n))]) for n in (0, 1, 3, 8)),
        ("finish", [("finish_configuration", b"")]), ("finish twice", [("finish_configuration", b"")] * 2),
        ("information again", [("client_information", information)] * 3),
        ("information bad chat", [("client_information", text("en_us") + bytes([2, 3, 1, 127, 1, 0, 1, 0]))]),
        ("information short", [("client_information", text("en_us"))]),
        ("information long locale", [("client_information", text("a" * 17) + bytes([2, 0, 1, 127, 1, 0, 1, 0]))]),
        ("selection", [("select_known_packs", None)]), ("selection twice", [("select_known_packs", None)] * 2),
        ("selection of 65", [("select_known_packs", varint(65) + (text("a") + text("b") + text("c")) * 65)]),
        ("selection empty", [("select_known_packs", varint(0))]),
        ("brand", [("custom_payload", text("minecraft:brand") + text("probe"))]),
        ("payload unknown", [("custom_payload", text("lab:x") + b"abc")]),
        ("payload 32768", [("custom_payload", text("lab:x") + bytes(32768))]),
        ("unknown packet", [(99, b"")]), ("trailing bytes", [("keep_alive", i64(5) + b"\1")]),
        ("70 payloads", [("custom_payload", text("lab:x") + b"abc")] * 70),
    ]
    if modern:
        inputs += [("click action", [("custom_click_action", text("lab:act") + varint(1) + b"\0")]),
                   ("click action bad", [("custom_click_action", text("lab:act") + varint(9) + b"\x0a\0")])]
    for stage in ("offered", "selected"):
        for name, sent in inputs:
            context.case(f"{stage}, {name}", lambda: early(sent, stage))

    def admitted(sent):
        """A play packet in the same write as the acknowledgement that begins play."""
        client = accepted()
        offer = configuring(client)
        client.send("select_known_packs", offer)
        waiting(client, "finish_configuration")
        begin = len(client.rows)
        client.send("finish_configuration")
        client.state, client.answer = "play", True
        for packet, fields in sent:
            client.send(packet, fields, state="play")
        client.fence()
        rows = [row[1] for row in client.rows[begin:]]
        result = {"login": "login" in rows, "end": client.ended, "last": client.since(max(begin, len(client.rows) - 2))}
        client.quit()
        time.sleep(.3)
        return result

    for name, sent in (("nothing", []), ("swing", [("swing", varint(0))]), ("move", [("move_player_status_only", b"\1")]),
                       ("command", [("chat_command", text("list"))]), ("finish of play", [("configuration_acknowledged", b"")])):
        context.case("admitted, " + name, lambda: admitted(sent))

    def raw(data, intention=None):
        client = connect(intention=intention)
        client.bytes(data)
        return outcome(client, 0)

    legacy = b"\xfe\1\xfa" + struct.pack(">H", 11) + "MC|PingHost".encode("utf-16-be")
    for name, data in (("legacy ping fe", b"\xfe"), ("legacy ping fe 01", b"\xfe\1"),
                       ("legacy ping host", legacy + struct.pack(">HB", 7 + 18, 127) + struct.pack(">H", 9)
                        + "127.0.0.1".encode("utf-16-be") + struct.pack(">i", server.port)),
                       ("handshake of 254", b"\xfe\1" + b"\0" + varint(protocol) + text("a" * (254 - 1 - len(varint(protocol)) - 2 - 3))
                        + b"\0\1" + varint(1) + b"\1\0"),
                       ("text", b"GET / HTTP/1.1\r\n\r\n"), ("length 0", b"\0\0\0"), ("long length", b"\xff\xff\xff\xff\xff"),
                       ("handshake name 256", varint(1 + len(varint(protocol)) + 258 + 2 + 1) + b"\0" + varint(protocol)
                        + text("a" * 256) + b"\0\1" + varint(2))):
        context.case("raw " + name, lambda: legacy_reply(server, data) if name.startswith("legacy") else raw(data))
    context.case("still online", lambda: server.ask("list"))


def legacy_reply(server, data):
    import socket
    with socket.create_connection(("127.0.0.1", server.port), 10) as connection:
        connection.sendall(data)
        connection.settimeout(3)
        reply, end = b"", None
        try:
            while True:
                part = connection.recv(4096)
                if not part:
                    end = "closed"
                    break
                reply += part
        except TimeoutError:
            pass
        except OSError as error:
            end = type(error).__name__
    return {"reply": reply.hex(), "end": end}
