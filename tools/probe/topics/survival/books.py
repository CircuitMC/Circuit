# SPDX-License-Identifier: AGPL-3.0-only
"""An empty main hand never clicks. Check the offhand, block, inventory and ejected
book independently. A stale second window after taking, death or dimension change
would require per-viewer close rules. Compare a full inventory with room to spare.
In the block-data trials a successful second merge suggests a discarded or rewritten
field. A changed record or shelf bit only on the following tick requires a deferred
update. Seed 173, one run per fixed input. No random selection is compared.
"""
import re

from probekit import ProbeError
from probekit.talk import snbt
from topics.survival.scene import Scene, travel

WINDOW = ("open_window", "close_window", "window_items", "set_slot", "craft_progress_bar", "respawn", "update_health")


def score(lines):
    found = re.search(r"has (-?\d+) \[", " ".join(lines))
    if not found:
        raise ProbeError(f"missing stored score {lines}")
    return int(found[1])


def run(context):
    s = Scene(context)
    s.setup("tp bob 10.5 -60 10.5", "gamemode survival bob")

    def book(block, full, action):
        lectern = block == "lectern"
        s.clear(f"setblock 8 -60 8 {block}[facing=south]", "?clear bob")
        if full:
            s.setup(*(f"item replace entity alice container.{n} with dirt 64" for n in range(36)))
        s.hold("writable_book", "weapon.offhand")
        s.flush()

        def read():
            alive = action != "die" or s.check("entity @e[type=player,name=alice]")
            return {"block": s.data("block 8 -60 8"), "inventory": s.data("entity alice Inventory") if alive else None,
                    "items": s.items(), "packets": s.watch(*WINDOW)}

        def use(client):
            client.use_on(8, -60, 8, face=3, hand=1, cursor=(.5, .75, 1))
            client.request(op="settle")
        use(s.alice)
        s.step()
        out = {"insert": read()}
        if not lectern:
            use(s.alice)
        else:
            for client in s.players:
                use(client)
            s.step()
            opened = out["open"] = read()
            windows = {who: [row[1]["windowId"] for row in rows if row[0] == "open_window"]
                       for who, rows in opened["packets"].items()}
            if not all(windows.values()):
                for client in s.players:
                    for window in windows[client.name]:
                        client.close(window)
                return out
            if action == "take":
                # Protocol packet table and tests/view/workstation_cases.cpp. Window ids and
                # button 3 (take book) are both single-byte VarInts.
                packet = s.version.name("packet", "container_button_click")
                s.alice.request(op="raw", hex=packet + bytes([windows["alice"][-1], 3]).hex())
                s.alice.request(op="settle")
            elif action == "die":
                s.setup("kill alice")
            else:
                s.setup("execute in minecraft:the_nether run tp alice 8.5 150 8.5")
        for tick in range(1, 5):
            s.step()
            out[str(tick)] = read()
        if lectern:
            if action == "die":
                s.alice.send("client_command", actionId=0)
                s.alice.rows()
                if s.version.can("player_loaded_packet"):
                    s.alice.send("player_loaded")
                s.step(4)
                s.setup("tp alice 8.5 -60 11.5")
            if action == "leave":
                travel(s, s.alice, "overworld", "8.5 -60 11.5")
            for client in s.players:
                client.close(windows[client.name][-1])
            s.step(2)
            out["closed"] = read()
        return out

    for full in (False, True):
        context.case(f"shelf full {full}", lambda: book("chiseled_bookshelf", full, "take"))
        for action in ("take", "leave", "die"):
            context.case(f"lectern {action} full {full}", lambda: book("lectern", full, action))

    # The block-data cases of tests/fixtures/probes/README.md, at their original coordinates.
    if s.server.kind == "official":
        s.setup("op alice")
    s.setup("scoreboard objectives add zR dummy", "scoreboard objectives add zS dummy", "tp alice 0.5 -60 4.5")

    def send(command):
        s.setup("scoreboard players set r zR -99", "scoreboard players set s zS -99")
        s.alice.rows()
        s.alice.send("chat_command", command=f"execute store result score r zR store success score s zS run {command}")
        messages = [snbt(params["content"]) for way, packet, params in s.alice.rows()
                    if way == "rx" and packet == "system_chat"]
        success, result = s.server.answers(["scoreboard players get s zS", "scoreboard players get r zR"], asking=True)
        return [command, score(success), score(result), messages]

    def merge(block, patch, bit):
        log = []
        for command in ("setblock 0 -60 2 air", f"setblock 0 -60 2 {block}", *[f"data merge block 0 -60 2 {patch}"] * 2):
            result = send(command)
            result.append(send("data get block 0 -60 2"))
            if bit:
                result.append(send(f"execute if block 0 -60 2 {bit}"))
                s.step()
                result.append(send(f"execute if block 0 -60 2 {bit}"))
            log.append(result)
        return log

    name = s.version.fill("{CustomName:${text:Named}}")
    sign = "{front_text:{messages:[" + ",".join(s.version.text(word) for word in ("a", "", "", "")) + "]}}"
    for block, patch, bit in (
            ('chest{Items:[{Slot:0b,id:"minecraft:stick",count:1}]}', name, None),
            ("beacon", name, None), ("oak_sign", sign, None),
            ("decorated_pot", '{item:{id:"minecraft:brick",count:3}}', None),
            ("jukebox", '{RecordItem:{id:"minecraft:music_disc_cat",count:1}}', "jukebox[has_record=true]"),
            ("chiseled_bookshelf", '{Items:[{Slot:1b,id:"minecraft:book",count:1}]}', "chiseled_bookshelf[slot_1_occupied=true]")):
        context.case(f"merge {block}", lambda: merge(block, patch, bit))
