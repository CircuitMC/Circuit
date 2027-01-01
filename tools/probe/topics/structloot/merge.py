# SPDX-License-Identifier: AGPL-3.0-only
"""One initialized block apiece in world 1729. Compare both stored scores
and the translated reply with the actual tag after each identical merge.
A state bit that changes a tick later needs a deferred update. An unchanged
tag with success on the second command needs distinct no-op handling.
"""
from probekit.server import OPERATOR
from probekit.talk import snbt


def run(context):
    s = context.server
    op = s.join(OPERATOR) if s.kind == "official" else s._operator()
    s.setup("tick rate 100", "scoreboard objectives add outcome dummy", "?setblock 0 -61 2 stone")
    named = "{CustomName:" + context.version.text("Named") + "}"
    messages = ",".join(context.version.text(x) for x in ("a", "", "", ""))
    cases = [('chest{Items:[{Slot:0b,id:"minecraft:stick",count:1}]}', named, ""),
             ("beacon", named, ""), ("oak_sign", "{front_text:{messages:[" + messages + "]}}", ""),
             ("decorated_pot", '{item:{id:"minecraft:brick",count:3}}', ""),
             ("jukebox", '{RecordItem:{id:"minecraft:music_disc_cat",count:1}}', "has_record"),
             ("chiseled_bookshelf", '{Items:[{Slot:1b,id:"minecraft:book",count:1}]}', "slot_1_occupied")]

    def ask(command):
        s.setup("scoreboard players set result outcome -99", "scoreboard players set success outcome -99")
        op.rows()
        op.send("chat_command", command="execute store result score result outcome store success score success outcome run " + command)
        lines = [snbt(p["content"]) for k, n, p in op.rows() if k == "rx" and n == "system_chat"]
        scores = s.answers([f"scoreboard players get {key} outcome" for key in ("success", "result")], asking=True)
        return [command, lines, scores]

    def merge(block, compound, bit):
        s.setup("?setblock 0 -60 2 air", f"setblock 0 -60 2 {block}")
        state = "data get block 0 -60 2"
        rows = [ask(state)]
        for _ in range(2):
            rows.extend([ask(f"data merge block 0 -60 2 {compound}"), ask(state)])
            if bit:
                test = f"execute if block 0 -60 2 {block}[{bit}=true]"
                rows.append(ask(test))
                s.step()
                rows.extend([ask(test), ask(state)])
        return rows
    for block, compound, bit in cases:
        context.case(block.split("{")[0], lambda: merge(block, compound, bit))
