# SPDX-License-Identifier: AGPL-3.0-only
"""A command in chat with witnesses. Preserve components and both score replies, even on failure."""
from . import ProbeError
from .scene import CHAT, View, check


class Exchange:
    def __init__(self, context, sender, *others, create=True):
        self.server = context.server
        self.clients = (sender, *others)
        self.view = View(context)
        if create:
            self.server.setup("scoreboard objectives add zProbe dummy")

    def read(self):
        return self.view.both(self.clients, CHAT)

    def reload(self):
        """Keep the initiating command's replies and wait for the asynchronous reload."""
        begin = len(self.server.lines)
        result = self.say("reload")
        if self.server.kind == "official":
            self.server.wait(r"Loaded \d+ advancements|Failed to execute reload", begin, 45)
        self.server.step(3)
        return {**result, "later": self.read()}

    def say(self, command, store=True, keep=CHAT):
        if store:
            self.server.setup("scoreboard players set result zProbe -99", "scoreboard players set success zProbe -99")
        self.read()
        prefix = "execute store result score result zProbe store success score success zProbe run " if store else ""
        self.clients[0].send("chat_command", command=prefix + command)
        result = {"command": command, "messages": self.view.both(self.clients, keep)}
        if store:
            scores = check(self.server, "scoreboard players get result zProbe", "scoreboard players get success zProbe")
            if not all(scores.values()):
                raise ProbeError("no reply for the stored command scores")
            result["scores"] = scores
        return result
