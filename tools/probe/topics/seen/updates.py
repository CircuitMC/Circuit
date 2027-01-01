# SPDX-License-Identifier: AGPL-3.0-only
"""A changed record with no incremental packet needs a separate chunk path. Compare the
existing viewer, the same column resent to a returning viewer and both after restart. A level
change without a beacon data update distinguishes periodic recomputation from a field write.
"""
from probekit.views import BLOCK, View, check

COLUMNS = {"map_chunk", "level_chunk_with_light", "unload_chunk"}
KEEP = BLOCK | COLUMNS


def run(context):
    server, view = context.server, View(context)

    def join(name):
        client = server.join(name, want=COLUMNS)
        server.setup(f"tp {name} 0.5 -60 2.5")
        server.step(6)
        return client

    def snapshot():
        return {"watchers": view.both((a, b), KEEP), **check(server, "data get block 0 -60 0", "data get block 4 -60 0")}

    a, b = join("alice"), join("bob")
    server.setup("tick rate 200", "fill 3 -61 -1 5 -61 1 iron_block", "setblock 4 -60 0 beacon",
                 "setblock 0 -60 0 white_banner{CustomName:" + context.version.text("First") + "}")
    server.step(165)
    context.case("first level", snapshot)
    b.quit()
    server.setup("data merge block 0 -60 0 {CustomName:" + context.version.text("Second") + "}",   # the older release refuses setblock with an equal state
                 "fill 2 -62 -2 6 -62 2 iron_block")

    def watch():
        result = []
        for tick in range(1, 91):
            server.step()
            if rows := view.read(a, KEEP):
                result.append([tick, rows])
        return [*result, check(server, "data get block 0 -60 0", "data get block 4 -60 0")]

    context.case("replacement and second level", watch)
    b = join("bob")
    context.case("second level on return", snapshot)
    b.quit()
    server.setup("setblock 4 -61 0 stone")
    context.case("lost base", watch)
    b = join("bob")
    context.case("lost base on return", snapshot)
    server.stop()
    server.start()
    server.freeze()
    a, b = join("alice"), join("bob")
    context.case("reopened", snapshot)
