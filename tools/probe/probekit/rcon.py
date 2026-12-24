# SPDX-License-Identifier: AGPL-3.0-only
"""The public RCON protocol: length, id, type, body, two zero bytes; little endian."""
import socket
import struct

from . import ProbeError

LOGIN, COMMAND = 3, 2


class Rcon:
    def __init__(self, port, password, host="127.0.0.1", timeout=60):
        self.socket = socket.create_connection((host, port), timeout)
        self.last = 0
        if self._ask(LOGIN, password)[0] == -1:
            self.close()
            raise ProbeError("RCON refused the password")

    def _read(self, size):
        data = b""
        while len(data) < size:
            part = self.socket.recv(size - len(data))
            if not part:
                raise ProbeError("RCON closed the connection")
            data += part
        return data

    def _packet(self):
        size, = struct.unpack("<i", self._read(4))
        data = self._read(size)
        return struct.unpack("<i", data[:4])[0], data[8:-2].decode("utf-8", "replace")

    def _send(self, kind, body):
        self.last += 1
        data = struct.pack("<ii", self.last, kind) + body.encode() + b"\0\0"
        self.socket.sendall(struct.pack("<i", len(data)) + data)
        return self.last

    def _ask(self, kind, body):
        self._send(kind, body)
        return self._packet()

    def command(self, line):
        """The whole answer. Every part but the last carries 4096 bytes."""
        first = self._send(COMMAND, line)
        parts = []
        number, text = self._packet()
        while True:
            if number != first:
                raise ProbeError(f"RCON answered {number} to {first}")
            parts.append(text)
            if len(text.encode()) < 4096:
                return "".join(parts)
            number, text = self._packet()

    def close(self):
        self.socket.close()
