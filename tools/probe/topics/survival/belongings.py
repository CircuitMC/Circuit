# SPDX-License-Identifier: AGPL-3.0-only
"""One sequence per transition. A single restart tests maps and both creative flight flags.

Selecting slot index one should be distinguished by what a subsequent right click
extracts. Compare with a fresh selection in the active window and with no selection.
A different stack after a boundary means selection belongs to that menu or session.
Compare a second player's map icons before and after removing the decorated stack.
A retained marker only until restart belongs to the live map. Flight on login should
agree with the previous toggle if durable. Check the abilities packet as well as NBT.
"""
from probekit import ProbeError
from probekit.survival import Trial, restart

BAG = "bundle[bundle_contents=[{id:stone,count:3},{id:dirt,count:5},{id:stick,count:7}]]"
DECORATION = 'map_decorations={pin:{type:"minecraft:player",x:4.0,z:7.0,rotation:0.0}}'
WINDOW = ("window_items", "set_slot", "set_cursor_item", "set_player_inventory", "open_window")


def run(context):
    server = context.server
    trial = Trial(context, "alice", rate=60)
    server.setup("tp alice 0.5 -60 0.5 0 0", "setblock 0 -60 2 chest")

    def raw(name, packet, data):
        # One-byte VarInts for the small positive slot and index, one byte of ability flags.
        code = context.version.name("packet_hex", packet)
        trial.players[name].request(op="raw", hex=code + bytes(data).hex())

    def reconnect(name):
        trial.players[name].quit()
        server.step(4)
        trial.players[name] = server.join(name)
        server.step(4)
        return trial.players[name]

    def bundle(when):
        alice = trial.players["alice"]
        server.setup("?clear alice", f"item replace entity alice hotbar.0 with {BAG}")
        server.step(2)
        trial.events()
        if when not in ("plain", "in chest"):
            raw("alice", "bundle_item_selected", [36, 1])
        window, slot = 0, 36
        if when in ("into chest", "in chest", "after chest"):
            alice.use_on(0, -60, 2, face=2)
            opened = [p["windowId"] for way, packet, p in alice.rows() if way == "rx" and packet == "open_window"]
            if not opened:
                raise ProbeError("chest did not open")
            window, slot = opened[-1], 54
            if when == "in chest":
                raw("alice", "bundle_item_selected", [slot, 1])
            if when == "after chest":
                alice.close(window)
                window, slot = 0, 36
        if when == "reconnect":
            alice.request(op="settle")
            alice = reconnect("alice")
        alice.click(window, slot, button=1)
        alice.click(window, slot + 1)
        seen = trial.events(extra=WINDOW)
        alice.close(window)
        server.step(3)
        return {"clicks": seen, **trial.data("alice", ("Inventory",))}

    for when in ("plain", "selected", "in chest", "into chest", "after chest", "reconnect"):
        context.case(f"bundle {when}", lambda: bundle(when))

    trial.players["bob"] = server.join("bob")

    def maps(events):
        return {name: [{k: v for k, v in packet.items() if k != "data"} for key, packet in packets if key == "map"]
                for name, packets in events.items()}

    def sample():
        server.step(12)
        return maps(trial.events(extra=("map",)))

    def share():
        server.setup("?clear alice", "tp bob 2.5 -60 0.5", "item replace entity alice weapon.mainhand with map")
        trial.players["alice"].use(0, 0)
        trial.players["alice"].request(op="settle")
        server.step(10)
        original = trial.data("alice", ("Inventory",))["Inventory"]
        ids = [one["components"]["minecraft:map_id"] for one in original if one["id"] == "minecraft:filled_map"]
        if not ids:
            raise ProbeError("empty map did not fill")
        server.setup("item replace entity bob weapon.mainhand from entity alice weapon.mainhand")

        result = {"plain": sample()}
        server.setup(f"item replace entity alice weapon.mainhand with filled_map[map_id={ids[0]},{DECORATION}]")
        result["pin"] = sample()
        server.setup("clear alice")
        result["plain again"] = sample()
        reconnect("bob")
        return {**result, "map on join": sample()}

    context.case("shared map after removing the decorated copy", share)

    def flight(events):
        return {name: {**trial.data(name, ("abilities",)),
                       "sent": [packet for key, packet in packets if key == "abilities"]}
                for name, packets in events.items()}

    def toggles():
        server.setup("gamemode creative alice", "gamemode creative bob")
        server.step(4)
        for name in ("alice", "bob"):
            raw(name, "player_abilities", [2])
        server.step(3)
        raw("bob", "player_abilities", [0])
        server.step(3)
        result = {"toggle": flight(trial.events())}
        for name in ("alice", "bob"):
            reconnect(name)
        return {**result, "join": flight(trial.events())}

    context.case("creative flight on and off through login", toggles)
    restart(server)
    trial.players = {name: server.join(name) for name in ("alice", "bob")}
    server.step(12)
    events = trial.events(extra=("map",))
    context.case("map after restart", lambda: maps(events))
    context.case("creative flight after restart", lambda: flight(events))
