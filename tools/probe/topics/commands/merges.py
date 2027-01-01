# SPDX-License-Identifier: AGPL-3.0-only
"""Compare the initial record, first merge and identical second merge. A successful write
with unchanged state bits needs independent block data and state. A change only after the
step needs a delayed update. A failed second merge distinguishes equality from re-encoding.
"""
from probekit.exchange import Exchange


def run(context):
    server, text = context.server, context.version.text
    player = server.join("alice")
    server.setup("tick rate 100", "op alice", "tp alice 0.5 -60 0.5", "?setblock 0 -61 2 stone")
    exchange = Exchange(context, player)
    at = "0 -60 2"

    def one(block, data, bit):
        writes = [exchange.say(f"setblock {at} air"), exchange.say(f"execute if block {at} air"),
                  exchange.say(f"setblock {at} {block}")]

        def read():
            rows = [exchange.say(f"data get block {at}")]
            if bit:
                rows.extend(exchange.say(f"execute if block {at} {block}[{bit}={value}]") for value in ("true", "false"))
            return rows

        writes.append(read())
        for _ in range(2):
            writes.append(exchange.say(f"data merge block {at} {data}"))
            writes.append(read())
            server.step()
            writes.append(read())
        return writes

    name = "{CustomName:" + text("Named") + "}"
    sign = "{front_text:{messages:[" + ",".join(map(text, ["a", "", "", ""])) + "]}}"
    for block, data, bit in (
            ('chest{Items:[{Slot:0b,id:"minecraft:stick",count:1}]}', name, None), ("beacon", name, None),
            ("oak_sign", sign, None), ("decorated_pot", '{item:{id:"minecraft:brick",count:3}}', None),
            ("jukebox", '{RecordItem:{id:"minecraft:music_disc_cat",count:1}}', "has_record"),
            ("chiseled_bookshelf", '{Items:[{Slot:1b,id:"minecraft:book",count:1}]}', "slot_1_occupied")):
        context.case(block.split("{")[0], lambda: one(block, data, bit))
