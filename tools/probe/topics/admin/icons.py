# SPDX-License-Identifier: AGPL-3.0-only
"""The status of an empty server, and the picture that the status and the joining player get, for files that are right, of
another size, no picture at all and a mere start of one. Rows hold the status text with long pictures cut to their length and
the fields of `server_data` in hex, likewise.
"""
import base64
import json
import re
import struct
import time
import zlib

from probekit import ProbeError, listing
from probekit.bare import Bare, Packets, unvar


def picture(width, height):
    """A solid RGB picture."""
    def part(name, body):
        return struct.pack(">I", len(body)) + name + body + struct.pack(">I", zlib.crc32(name + body))

    return (b"\x89PNG\r\n\x1a\n" + part(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)) +
            part(b"IDAT", zlib.compress((b"\0" + b"\x0b\x48\x61" * width) * height)) + part(b"IEND", b""))


def run(context):
    server = context.server
    packets = Packets(context.reports)
    right = picture(64, 64)
    files = {"none": None, "64 by 64": right, "32 by 32": picture(32, 32), "64 by 128": picture(64, 128), "text": b"no picture",
             "the head alone": right[:33], "without its end": right[:-20], "with more behind it": right + b"more"}

    def read(data):
        def cut(text):
            return re.sub(r'(base64,)([^"]*)', lambda found: found[1] + str(len(found[2])), text)

        for _ in range(20):   # a server that has just started closes such connections
            try:
                raw = bytes.fromhex(listing.status(server))
                break
            except (ProbeError, OSError):
                time.sleep(.3)
        text = unvar(unvar(unvar(raw)[1])[1])[1].decode()
        client = Bare(server, packets, "alice", loaded=False)
        fields = next(fields for _, name, fields in client.rows if name == "server_data")
        client.socket.close()
        whole = fields.hex()
        return {"status": cut(text), "same picture": bool(data) and json.loads(text).get("favicon") == "data:image/png;base64," +
                base64.b64encode(data).decode(), "server_data": whole.replace(data.hex(), f"<{len(data)} bytes>") if data else whole}

    for name, data in files.items():
        server.stop()
        path = (server.directory if server.kind == "official" else server.world) / "server-icon.png"
        path.unlink(missing_ok=True)
        if data is not None:
            path.write_bytes(data)
        server.start()
        context.case(name, lambda: read(data))
