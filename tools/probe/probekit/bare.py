# SPDX-License-Identifier: AGPL-3.0-only
"""A connection without a protocol library, for bytes that a library would not send.

Packet numbers come from the official report of the same version. Everything received is
kept as [state, packet, hex]. A connection in play answers what a silent client must answer
and nothing else. `fence` waits until the game thread has handled everything sent so far.
"""
import json
import socket
import struct
import threading
import time
import zlib

from . import ProbeError, nbt
from .server import offline_uuid

# Periodic packets, and the ones that depend on where a chunk sender happens to be.
NOISE = {"keep_alive", "set_time", "chunk_batch_start", "chunk_batch_finished", "level_chunk_with_light", "light_update",
         "set_chunk_cache_center", "forget_level_chunk", "command_suggestions", "update_advancements", "ticking_state",
         "ticking_step", "player_info_update", "server_data", "commands", "update_recipes", "recipe_book_add",
         "recipe_book_settings", "update_tags"}


def varint(value):
    value &= 0xFFFFFFFF
    out = b""
    while value > 127:
        out += bytes([value & 127 | 128])
        value >>= 7
    return out + bytes([value])


def text(value):
    raw = value.encode("utf-8", "surrogatepass")
    return varint(len(raw)) + raw


def position(x, y, z):
    return struct.pack(">Q", (x & 0x3FFFFFF) << 38 | (z & 0x3FFFFFF) << 12 | y & 0xFFF)


def uuid(high, low):
    return struct.pack(">QQ", high, low)


def i8(value):
    return struct.pack(">b", value)


def u16(value):
    return struct.pack(">H", value)


def i16(value):
    return struct.pack(">h", value)


def i32(value):
    return struct.pack(">i", value)


def i64(value):
    return struct.pack(">q", value)


def f32(*values):
    return struct.pack(f">{len(values)}f", *values)


def f64(*values):
    return struct.pack(f">{len(values)}d", *values)


def network_nbt(data):
    """The value of a nameless root, and the number of bytes it takes."""
    reader = nbt._Reader(data)
    kind, = reader.take("b")
    return (reader.value(kind) if kind else None), reader.at


class Packets:
    """Names and numbers of the packets, as the official server reports them."""

    def __init__(self, reports):
        self.ids, self.names = {}, {}
        for state, bounds in reports._report("packets").items():
            for bound, table in bounds.items():
                for name, entry in table.items():
                    name = name.removeprefix("minecraft:")
                    self.ids[state, bound, name] = entry["protocol_id"]
                    self.names[state, bound, entry["protocol_id"]] = name

    def id(self, state, name):
        return self.ids[state, "serverbound", name]


class Bare:
    def __init__(self, server, packets, name="bare", intention=2, port=None, join=True, loaded=True, version=None,
                 answer=True):
        self.server, self.packets, self.protocol, self.name = server, packets, server.version.protocol, name
        self.state, self.threshold, self.answer = "login", -1, answer
        self.rows, self.ended, self.entity, self.question = [], False, None, 0
        self.changed = threading.Condition()
        self.sending = threading.Lock()
        self.begun = time.monotonic()
        self.socket = socket.create_connection(("127.0.0.1", port or server.port), 30)
        self.socket.settimeout(None)
        threading.Thread(target=self._read, daemon=True).start()
        if intention is not None:
            self.frame(b"\0" + varint(self.protocol if version is None else version) + text("127.0.0.1") + u16(port or server.port)
                       + varint(intention))
        if join:
            self.hello()
            self.wait(lambda: self.entity is not None, 60)
            if self.ended:
                raise ProbeError(f"{name} did not join: {self.rows[-3:]}")
            if loaded and ("play", "serverbound", "player_loaded") in packets.ids:
                self.send("player_loaded")
            self.fence()

    def hello(self, name=None):
        name = self.name if name is None else name
        self.send("hello", text(name) + bytes.fromhex(offline_uuid(name).replace("-", "")))

    # Sending.
    def bytes(self, data):
        try:
            with self.sending:
                self.socket.sendall(data)
        except OSError:
            pass   # the reader notices the end

    def frame(self, packet):
        if self.threshold >= 0:
            packet = (varint(len(packet)) + zlib.compress(packet) if len(packet) >= self.threshold else b"\0" + packet)
        self.bytes(varint(len(packet)) + packet)

    def send(self, name, fields=b"", state=None):
        self.frame(varint(name if isinstance(name, int) else self.packets.id(state or self.state, name)) + fields)

    # Receiving.
    def _take(self, count):
        data = b""
        while len(data) < count:
            part = self.socket.recv(count - len(data))
            if not part:
                raise EOFError
            data += part
        return data

    def _varint(self, take):
        value = shift = 0
        while True:
            byte = take(1)[0]
            value |= (byte & 127) << shift
            if byte < 128:
                return value
            shift += 7

    def _read(self):
        try:
            while True:
                body = self._take(self._varint(self._take))
                if self.threshold >= 0:
                    size, body = unvar(body)
                    if size:
                        body = zlib.decompress(body)
                number, fields = unvar(body)
                self._handle(self.packets.names.get((self.state, "clientbound", number), str(number)), fields)
        except (EOFError, OSError):
            pass   # whether unread input resets the socket is a matter of timing
        with self.changed:
            self.ended = True
            self.changed.notify_all()

    def _handle(self, name, fields):
        state = self.state
        if name == "login_compression":
            self.threshold = unvar(fields)[0]
        elif self.answer and state == "login" and name == "login_finished":
            self.send("login_acknowledged")
            self.state = "configuration"
            self.send("client_information", text("en_us") + bytes([4, 0, 1, 127, 1, 0, 1, 0]))
        elif self.answer and state == "configuration" and name == "select_known_packs":
            self.send("select_known_packs", fields)
        elif self.answer and state == "configuration" and name == "finish_configuration":
            self.send("finish_configuration")
            self.state = "play"
        elif self.answer and name == "keep_alive":
            self.send("keep_alive", fields)
        elif self.answer and state == "play" and name == "player_position":
            self.send("accept_teleportation", varint(unvar(fields)[0]))
        elif self.answer and state == "play" and name == "chunk_batch_finished":
            self.send("chunk_batch_received", f32(20))
        with self.changed:
            self.rows.append([state, name, fields])
            if state == "play" and name == "login":
                self.entity = struct.unpack(">i", fields[:4])[0]
            self.changed.notify_all()

    def wait(self, ready, timeout=30):
        """True once `ready` holds, and false when the connection or the time has ended first."""
        deadline = time.monotonic() + timeout
        with self.changed:
            while not ready():
                left = deadline - time.monotonic()
                if self.ended or left <= 0:
                    return ready()
                self.changed.wait(min(left, 1))
        return True

    def fence(self, timeout=30):
        """A question to the game thread. Its answer follows everything that was sent before."""
        self.question += 1
        number = varint(self.question)
        begin = len(self.rows)
        self.send("command_suggestion", number + text("/zz"))
        return self.wait(lambda: any(row[1] == "command_suggestions" and row[2].startswith(number)
                                     for row in self.rows[begin:]), timeout)

    def since(self, begin, noise=NOISE):
        return [[name if state == "play" else f"{state}:{name}", self.shown(state, name, fields)]
                for state, name, fields in self.rows[begin:] if name not in noise and b"probe-mark-" not in fields]

    def shown(self, state, name, fields):
        if name == "login_disconnect":
            size, rest = unvar(fields)
            return json.loads(rest[:size])
        if name in ("disconnect", "system_chat"):
            value, used = network_nbt(fields)
            return value if name == "disconnect" else [value, fields[used:].hex()]
        return fields.hex()

    def result(self, begin, settle=0.15, timeout=30):
        """What the packets sent after `begin` caused, including the following ticks."""
        alive = self.fence(timeout)
        if alive:
            time.sleep(settle)
            alive = self.fence(timeout)
        if not alive:
            self.wait(lambda: False, 2)
        return {"got": self.since(begin), "end": self.ended}

    def quit(self):
        self.close()

    def close(self):
        try:
            self.socket.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        self.socket.close()


def unvar(data):
    value = shift = at = 0
    while True:
        byte = data[at]
        value |= (byte & 127) << shift
        shift, at = shift + 7, at + 1
        if byte < 128:
            return value, data[at:]
