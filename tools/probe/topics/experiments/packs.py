# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 1729, two cold logins in the same ordinary world. A refused enable
can still change the stored result or success. Compare the translation keys,
scores, enabled list, configuration flags and saved selection independently.
A changed list on restart means selection is not just a login property.
"""
from probekit import nbt
from probekit.client import simple
from probekit.scene import restart
from probekit.server import OPERATOR


def run(context):
    s = context.server

    def login():
        visitor = s.join("visitor")
        rows = visitor.rows()
        heard = [[p, simple(v)] for k, p, v in rows if k == "rx" and p.startswith("configuration:")
                 and any(word in p for word in ("feature", "pack", "known"))]
        s.setup("save-all flush")
        path = s.world / "level.dat"
        saved = {}
        if s.kind == "official" and path.is_file():
            root = nbt.read(path)["Data"]
            saved = {k: root.get(k) for k in ("enabled_features", "DataPacks")}
            saved["speed"] = root.get("GameRules", {}).get("minecartMaxSpeed")
        return {"login": heard, "saved": saved, "enabled": s.ask("datapack list enabled"),
                "available": s.ask("datapack list available")}

    context.case("created", login)
    if not context.data.get("feature_packs"):
        op = s.join(OPERATOR) if s.kind == "official" else s._operator()
        s.setup("scoreboard objectives add outcome dummy")

        def attempt(pack, verb):
            s.setup("scoreboard players set result outcome -1", "scoreboard players set success outcome -1")
            op.rows()
            command = f"datapack {verb} {pack}"
            feedback = []
            for line in (command, "execute store result score result outcome store success score success outcome run " + command):
                op.send("chat_command", command=line)
                feedback.append([simple(p["content"]) for k, n, p in op.rows() if k == "rx" and n == "system_chat"])
            return {"reply": feedback, "scores": s.answers([f"scoreboard players get {key} outcome"
                                                            for key in ("result", "success")], asking=True),
                    "enabled": s.ask("datapack list enabled")}
        for pack in context.version.feature_packs:
            for verb in ("enable", "disable"):
                context.case(f"{verb} {pack}", lambda: attempt(pack, verb))
    restart(s)
    context.case("reopened", login)
