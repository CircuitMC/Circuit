# SPDX-License-Identifier: AGPL-3.0-only
"""A scripted protocol client (client.cjs) and the player's actions that differ between versions."""
import json
import os
import queue
import subprocess
import threading
import time
from pathlib import Path

from . import ProbeError

SCRIPT = Path(__file__).with_name("client.cjs")
# Large or periodic packets that no comparison wants; a probe asks for one of them with `want`.
QUIET = ("map_chunk", "update_light", "light_update", "keep_alive", "chunk_batch_start", "chunk_batch_finished", "ping",
         "bundle_delimiter", "unload_chunk", "update_view_position", "declare_commands", "registry_data", "tags",
         "recipe_book_add", "declare_recipes", "advancements", "update_time", "set_ticking_state", "step_tick",
         "player_info", "server_data", "level_chunk_with_light")
NUMBERS = ("byte", "short", "int", "long", "float", "double", "string")


def simple(value):
    """The protocol library's typed NBT as plain JSON."""
    if isinstance(value, list):
        return [simple(item) for item in value]
    if not isinstance(value, dict):
        return value
    if set(value) == {"type", "value"} and isinstance(value["type"], str):
        kind, inner = value["type"], value["value"]
        if kind == "compound":
            return {key: simple(item) for key, item in inner.items()}
        if kind == "list":
            return [simple({"type": inner["type"], "value": item}) for item in inner["value"]]
        if kind in NUMBERS or kind.endswith("Array"):
            return inner
    return {key: simple(item) for key, item in value.items()}


class Client:
    def __init__(self, server, name, modules, want=(), timeout=120, timed=False, heartbeat=None, refusal=False,
                 hold=False, selection=None, pack=None, defer_selection=False, transfer=False, settled=True):
        if not modules:
            raise ProbeError("a protocol client needs --modules or CIRCUIT_PROBE_NODE_MODULES")
        self.server, self.name, self.at, self.sequence = server, name, 0, 0
        self.record = server.directory / f"{name}-{len(list(server.directory.glob('*.packets')))}.packets"
        start = {"host": "127.0.0.1", "port": server.port, "name": name, "record": str(self.record),
                 "version": server.version.client_version, "loaded": settled and server.version.can("player_loaded_packet"),
                 "quiet": [packet for packet in QUIET if packet not in want], "timed": timed, "heartbeat": heartbeat}
        if timed:
            start["origin"] = server.client_origin
        if transfer:
            start["transfer"] = True
        if hold:
            start.update(hold="login_start" if hold == "login" else "finish_configuration",
                         finish=server.version.name("configuration_input", "finish_configuration"))
        if selection is not None:
            start["selection"] = selection.hex()
        if defer_selection:
            start["deferSelection"] = True
        if pack is not None:
            start["pack"] = pack
        self.process = subprocess.Popen(["node", str(SCRIPT), json.dumps(start)], stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE, text=True, bufsize=1, cwd=server.directory,
                                        env={**os.environ, "NODE_PATH": str(modules)})
        self.replies = queue.Queue()
        threading.Thread(target=self._read, daemon=True).start()
        if pack is not None or defer_selection:
            # This client may wait in configuration until timeout. Observe it passively.
            self.entity, self.held = None, False
            return
        try:
            joined = self._reply(timeout)
        except ProbeError:
            self.quit()
            raise
        self.held = hold and joined.get("ok") == "held"
        if self.held or (refusal and joined.get("ok") == "end"):
            self.entity = None
            return
        if joined.get("ok") != "joined":
            self.process.kill()
            self.process.wait()
            raise ProbeError(f"client {name} did not join: {joined}")
        self.entity = joined["entity"]

    def release(self):
        """Release several pending joins before waiting for any of them."""
        if self.held:
            try:
                self.process.stdin.write('{"op":"release"}\n')
                self.process.stdin.flush()
            except BrokenPipeError:
                pass  # a refusal may have arrived before the acknowledgement

    def admitted(self, timeout=40):
        if self.held:
            reply = self._reply(timeout)
            if reply.get("ok") not in ("joined", "end"):
                raise ProbeError(f"unexpected admission reply: {reply}")
            self.entity = reply.get("entity")
            self.held = False
        return self.entity is not None

    def _read(self):
        for line in self.process.stdout:
            self.replies.put(json.loads(line))
        self.replies.put({"error": "the client has ended"})

    def _reply(self, timeout=60):
        try:
            return self.replies.get(timeout=timeout)
        except queue.Empty:
            raise ProbeError(f"client {self.name} does not answer") from None

    def request(self, **request):
        try:
            self.process.stdin.write(json.dumps(request) + "\n")
            self.process.stdin.flush()
        except BrokenPipeError:
            raise ProbeError(f"client {self.name} has ended") from None
        reply = self._reply()
        if "error" in reply or reply["ok"] == "end":
            raise ProbeError(f"client {self.name}: {reply}")
        return reply

    def send(self, packet, **params):
        self.request(op="send", packet=packet, params=params)

    def batch(self, *packets):
        """Sends [packet, params] pairs back to back, before anything that arrives meanwhile is answered."""
        self.request(op="batch", packets=list(packets))

    def rows(self, timeout=300):
        """[kind, packet, params] of everything up to now, including the effects of what this client sent."""
        self.server.marks += 1
        mark = f"probe-mark-{self.server.marks}-end"
        self.server.mark_client(self, mark)
        data = self.until(mark, timeout)
        self.at += len(data)
        rows = [json.loads(line)[1:] for line in data.splitlines()]
        return [row for row in rows if "probe-mark-" not in json.dumps(row)]

    def until(self, mark, timeout=300):
        """The unread part of the record, up to and with the line that brought `mark` from the server."""
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            with open(self.record, "rb") as handle:
                handle.seek(self.at)
                data = handle.read()
            for start, end in _lines(data):
                if b'"rx"' in data[start:start + 24] and mark.encode() in data[start:end]:
                    return data[:end + 1]
            if b'"status","end"' in data:
                raise ProbeError(f"client {self.name} was disconnected")
            time.sleep(0.02)
        raise ProbeError(f"client {self.name} never saw the marker")

    def skip(self):
        """Forgets what has arrived so far."""
        self.at = self.record.stat().st_size

    def timeline(self, packets):
        """Read complete lines without sending a marker or resetting an idle player.
        Timed clients share the same millisecond origin throughout a server run."""
        data = self.record.read_bytes()
        rows = (json.loads(data[start:end]) for start, end in _lines(data))
        return [row for row in rows if (row[1] == "status" or row[2].split(":")[-1] in packets)
                and "probe-mark-" not in json.dumps(row)]

    # Actions. Where versions differ, a form or capability of the description decides.
    def click(self, window, slot, button=0, mode=0, state=0):
        carried = {"itemCount": 0} if self.server.version.form("window_click_carried") == "item" else None
        self.send("window_click", windowId=window, stateId=state, slot=slot, mouseButton=button, mode=mode,
                  changedSlots=[], cursorItem=carried)

    def close(self, window):
        self.send("close_window", windowId=window)

    def use_on(self, x, y, z, face=1, hand=0, cursor=(0.5, 0.5, 0.5)):
        self.sequence += 1
        self.send("block_place", hand=hand, location={"x": x, "y": y, "z": z}, direction=face, cursorX=cursor[0],
                  cursorY=cursor[1], cursorZ=cursor[2], insideBlock=False, worldBorderHit=False,
                  sequence=self.sequence)

    def use(self, yaw, pitch, hand=0):
        self.sequence += 1
        self.send("use_item", hand=hand, sequence=self.sequence, rotation={"x": yaw, "y": pitch})

    def look(self, yaw, pitch):
        self.send("look", yaw=yaw, pitch=pitch, flags={"onGround": True, "hasHorizontalCollision": False})

    def sneak(self, on):
        if self.server.version.form("sneaking") == "player_input":
            self.send("player_input", inputs={"shift": on})
        else:
            self.send("entity_action", entityId=self.entity, actionId="start_sneaking" if on else "stop_sneaking", jumpBoost=0)

    def respawn(self, settled=True):
        """Ask for a new body and, as the game does, say when its surroundings have arrived.
        Until then, or for some turns, the server protects the player and ignores their hands."""
        if self.server.kind == "circuit" and self.server.frozen:
            self.server.step()  # a death by command waits there for the next tick
        self.send("client_command", actionId="perform_respawn")
        self.request(op="settle")
        if settled:
            self.settled()

    def settled(self):
        if self.server.version.can("player_loaded_packet"):
            self.send("player_loaded")
            self.request(op="settle")

    def quit(self):
        if self in self.server.clients:
            self.server.clients.remove(self)
        try:
            self.process.stdin.write('{"op":"quit"}\n')
            self.process.stdin.close()
            self.process.wait(10)
        except (BrokenPipeError, ValueError, subprocess.TimeoutExpired):
            self.process.kill()
            self.process.wait()


def _lines(data):
    start = 0
    while (end := data.find(b"\n", start)) >= 0:
        yield start, end
        start = end + 1
