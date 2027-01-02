# SPDX-License-Identifier: AGPL-3.0-only
"""A conversation: an operator's client sends commands and keeps every message it is shown, component for component.

The lines of a probe are those of tests/fixtures/commands, without the answers:
  > command       run under `execute store`, so that success and result are kept, too
  : command       run as it stands
  ~ command       the same, for commands whose answers nobody compares
  * ^ @ command   like >, with the looser comparison that tests/view/command_exchange.hpp gives these marks
  . n             wait n ticks
  # text          a comment
  $ pack/path     the content of a file of a data pack changes: the next element of the list is its JSON or text, or
                  null, which removes it (and the empty directories above it)
A line may be [requirement, line] when only some versions know the command.
"""
import json
import re
import shutil

from .server import write_pack

PLAYER = "alice"
UNTOUCHED = -99


def snbt(tag):
    """The protocol library's typed NBT as text with sorted keys; identities of entities and players become U."""
    kind, value = tag["type"], tag["value"]
    if kind == "compound":
        parts = []
        for key, item in sorted(value.items()):
            name = key if re.fullmatch(r"[A-Za-z0-9_]+", key) else _quote(key)
            parts.append(f"{name}:" + ("U" if key in ("uuid", "id", "insertion") and _identity(item) else snbt(item)))
        return "{" + ",".join(parts) + "}"
    if kind == "list":
        return "[" + ",".join(snbt({"type": value["type"], "value": item}) for item in value["value"]) + "]"
    if kind == "string":
        return _quote(value)
    if kind.endswith("Array"):
        if kind == "longArray":     # the client gives each as its upper and lower 32 bits
            value = [n if isinstance(n, int) else (n[0] << 32) | (n[1] & 0xffffffff) for n in value]
        return "[" + {"byteArray": "B", "intArray": "I", "longArray": "L"}[kind] + ";" + ",".join(map(str, value)) + "]"
    if kind in ("float", "double"):
        return f"{int(value) if float(value).is_integer() else value}{kind[0]}"
    if kind == "long" and isinstance(value, list):   # the protocol library reads a long as its two halves
        value = (value[0] << 32 | value[1] & 0xFFFFFFFF)
        value = value - (1 << 64) if value >= 1 << 63 else value
    return f"{value}" + {"byte": "b", "short": "s", "int": "", "long": "L"}[kind]


def _quote(text):
    return '"' + text.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n") + '"'


def _identity(item):
    value = item["value"]
    return item["type"] == "intArray" and len(value) == 4 or item["type"] == "string" and bool(re.fullmatch(r".{8}-.{4}-.{4}-.{4}-.{12}", value))


def packs(context):
    """Installs the packs of `defaults.packs`: {pack: {"<folder>:<namespace>/<path>": content}}."""
    for name, files in context.data["defaults"].get("packs", {}).items():
        write_pack(context.server.world / "datapacks" / name, name, context.version, files)


def _change(context, target, content):
    pack, _, path = target.partition("/")
    root = context.server.world / "datapacks" / pack
    if ":" in path:
        folder, _, rest = path.partition(":")
        namespace, _, rest = rest.partition("/")
        path = f"data/{namespace}/{context.version.name('pack_folder', folder)}/{rest}"
    file = root / path if path else root
    if content is None:
        shutil.rmtree(file) if file.is_dir() else file.unlink()
        return
    if path == "pack.mcmeta" and isinstance(content, dict):
        content = {"pack": {"pack_format": context.version.pack_formats["data"], "description": pack, **content}}
    file.parent.mkdir(parents=True, exist_ok=True)
    file.write_text(content if isinstance(content, str) else json.dumps(content), encoding="utf-8")


def run(context):
    converse(context, context.data["cases"])


def converse(context, cases):
    """Records each case of {name, lines, requires}."""
    server = context.server
    client = server.join(PLAYER)
    server.setup(f"op {PLAYER}", "scoreboard objectives add zR dummy", "scoreboard objectives add zS dummy")

    def heard():
        return ["< " + snbt(params["content"]) for kind, packet, params in client.rows() if kind == "rx" and packet == "system_chat"]

    def score(name):
        objective = "z" + name.upper()
        found = re.search(r"has (-?\d+) \[", " ".join(server.ask(f"scoreboard players get {name} {objective}")))
        return int(found.group(1))

    def talk(lines):
        client.rows()
        said, at = [], 0
        while at < len(lines):
            line = lines[at]
            at += 1
            if isinstance(line, list):
                needed, line = line
                if context.version.missing([needed]):
                    continue
            line = context.version.fill(line)
            kind, text = line[0], line[2:]
            if kind == "$":
                content = lines[at]
                at += 1
                _change(context, text, content)
                said.append(f"$ {text} " + json.dumps(content, ensure_ascii=False))
            elif kind == "#":
                said.append(line)
            elif kind == ".":
                server._reach(server.game_time() + int(text), 60)
                said += [line, *heard()]
            elif kind in ">*^@":
                server.setup(f"scoreboard players set r zR {UNTOUCHED}", f"scoreboard players set s zS {UNTOUCHED}")
                client.rows()
                client.send("chat_command", command=f"execute store result score r zR store success score s zS run {text}")
                answer = heard()
                result, success = score("r"), score("s")
                stored = "= -" if result == success == UNTOUCHED else f"= {success} {result}"
                said += [line, stored, *answer]
            else:
                client.send("chat_command", command=text)
                said += [("> " if kind == ":" else "~ ") + text, *heard()]
        return said

    for case in cases:
        context.case(case["name"], lambda: talk(case["lines"]), case.get("requires", ()))
