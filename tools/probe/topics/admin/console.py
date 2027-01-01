# SPDX-License-Identifier: AGPL-3.0-only
"""Console broadcast is a startup property. Command feedback is a world rule. Compare
the four combinations with two operators and an ordinary player. Check progress and
completion separately. Read shutdown passively, since a marker cannot follow stop.
"""
from probekit import Unsupported
from probekit.scene import CHAT, View

KEEP = CHAT | {"kick_disconnect", "disconnect", "set_ticking_state", "step_tick"}


def run(context):
    server, view = context.server, View(context)

    def trial(broadcast, feedback):
        if not broadcast and server.kind == "circuit":
            raise Unsupported("native config has no broadcast-console-to-ops switch")
        if not broadcast or not feedback:
            server.settings["properties"]["broadcast-console-to-ops"] = broadcast
            server.start()
        operators = [server.join(name, want=KEEP) for name in ("alice", "bob", "guest")]
        server.setup("?op alice", "?op bob", f"gamerule sendCommandFeedback {str(feedback).lower()}")
        view.both(operators, KEEP)
        result = []
        for command in ("save-off", "save-on", "save-all flush", "tick freeze", "tick step 1", "tick sprint 4", "tick unfreeze"):
            begin = len(server.lines)
            if command == "tick sprint 4":
                server.sprint(4, timeout=30)
            else:
                server.ask(command)
            rows = view.both(operators, KEEP)
            result.append([command, [line for line in server.lines[begin:] if "probe-mark-" not in line], rows])
        server.raw("stop")
        server.process.wait(timeout=90)
        result.append(["stop", {p.name: p.timeline(KEEP) for p in operators}])
        server.stop()
        return result

    for broadcast in (True, False):
        for feedback in (True, False):
            context.case(f"broadcast {broadcast} feedback {feedback}", lambda: trial(broadcast, feedback))
