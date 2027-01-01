# SPDX-License-Identifier: AGPL-3.0-only
"""Read the status and Query services of this run's own loopback server."""
import socket
import struct
import zlib

from . import ProbeError
from .scene import varint


def icon():
    """A solid 64 by 64 RGB PNG fixture."""
    def part(name, body):
        return struct.pack(">I", len(body)) + name + body + struct.pack(">I", zlib.crc32(name + body))

    return (b"\x89PNG\r\n\x1a\n" + part(b"IHDR", struct.pack(">IIBBBBB", 64, 64, 8, 2, 0, 0, 0)) +
            part(b"IDAT", zlib.compress((b"\0" + b"\x0b\x48\x61" * 64) * 64)) + part(b"IEND", b""))


def status(server):
    host = b"127.0.0.1"
    handshake = b"\0" + varint(server.version.protocol) + varint(len(host)) + host + struct.pack(">HB", server.port, 1)
    with socket.create_connection((host.decode(), server.port), timeout=5) as peer, peer.makefile("rb") as stream:
        peer.sendall(varint(len(handshake)) + handshake + b"\x01\x00")
        length, header = 0, bytearray()
        for shift in range(0, 35, 7):
            byte = stream.read(1)
            if not byte:
                raise ProbeError("status closed without a length")
            header.extend(byte)
            length |= (byte[0] & 127) << shift
            if byte[0] < 128:
                if not 0 < length <= 1 << 21:
                    break
                data = stream.read(length)
                if len(data) != length or data[0] != 0:
                    raise ProbeError("incomplete status response")
                return (header + data).hex()
    raise ProbeError("bad status length")


def query(server):
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as peer:
        peer.settimeout(2)
        peer.connect(("127.0.0.1", server.port))
        session = b"\x01\x02\x03\x04"
        peer.send(b"\xfe\xfd\x09" + session)
        challenge = peer.recv(1024)
        if not challenge.startswith(b"\x09" + session):
            raise ProbeError("wrong Query challenge header")
        token = int(challenge[5:].rstrip(b"\0"))
        request = b"\xfe\xfd\0" + session + struct.pack(">i", token)
        answers = []
        for extra in (b"", bytes(4), bytes(4), b""):
            peer.send(request + extra)
            try:
                answers.append(peer.recv(65535).hex())
            except TimeoutError:
                answers.append(None)
        if not any(answers):
            raise ProbeError("no Query answer")
        return answers
