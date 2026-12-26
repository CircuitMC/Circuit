# SPDX-License-Identifier: AGPL-3.0-only
"""Names of data pack files that are longer than 256 characters, in what the server saves."""
import re

from probekit import ProbeError, nbt


def run(context):
    server = context.server
    server.pack("probe", context.data["pack"])
    server.reload()

    def sequence():
        server.setup("loot spawn 8 -60 8 loot demo:long", "save-all flush")
        root = nbt.read(server.world / "data" / "random_sequences.dat")
        return sorted(name for name in root["data"]["sequences"] if name.startswith("demo:"))

    def recipe():
        server.setup('setblock 4 -60 4 furnace{lit_time_remaining:200s,lit_total_time:200s,cooking_total_time:20s,'
                     'Items:[{Slot:0b,id:"minecraft:diamond",count:1}]}')
        server.sprint(40)
        answer = " ".join(server.ask("data get block 4 -60 4 RecipesUsed"))
        names = re.findall(r'"([^"]+)"\s*:', answer)
        if not names:
            raise ProbeError(f"no recipe history: {answer}")
        return names

    for case in context.data["cases"]:
        context.case(case["name"], {"sequence": sequence, "recipe": recipe}[case["read"]], case.get("requires", ()))
