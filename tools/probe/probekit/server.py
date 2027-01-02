# SPDX-License-Identifier: AGPL-3.0-only
"""Starts one server on a fresh world, talks to its console and stops exactly that process.

Two servers have the same interface: OfficialServer runs the version's unmodified jar;
CircuitServer runs a circuit-server binary, whose console knows the clock commands only, so
everything else goes through a client that is allowed to use commands.
"""
import ctypes
import hashlib
import json
import os
import re
import secrets
import signal
import socket
import subprocess
import threading
import time
import uuid
import zipfile
from pathlib import Path

from . import ProbeError, Unsupported, nbt
from .client import Client, simple
from .rcon import Rcon

OPERATOR = "ProbeOp"
EXIT = "<<exit>>"
# The parser of the official server marks the place of a mistake like this.
REFUSED = "<--[HERE]"
# Failures of commands that set a scene up; asking commands may print them as their result.
TROUBLE = re.compile(r"<--\[HERE\]|^(Unable to|Could not|Cannot|Can't|No entity|No player|Unknown|Invalid|Incorrect|"
                     r"Expected|That position|The entity|Too many blocks|An unexpected error|Failed)")
# Lines of the server thread that no command asked for.
CHATTER = re.compile(r"^Can't keep up! |^\S+ (moved too quickly|moved wrongly|lost connection|joined the game|left the game)")
LOG_LINE = re.compile(r"^\[\d\d:\d\d:\d\d\] \[([^\]]*)/([A-Z]+)\]: (.*)$")
FLAT = {"layers": [{"height": 1, "block": "minecraft:bedrock"}, {"height": 3, "block": "minecraft:stone"}],
        "biome": "minecraft:plains", "features": False, "lakes": False, "structure_overrides": []}


def offline_uuid(name):
    raw = bytearray(hashlib.md5(("OfflinePlayer:" + name).encode()).digest())
    raw[6] = raw[6] & 15 | 48
    raw[8] = raw[8] & 63 | 128
    return str(uuid.UUID(bytes=bytes(raw)))


def operators(settings):
    levels = {OPERATOR: 4, **settings.get("operators", {})}
    return json.dumps([{"uuid": offline_uuid(name), "name": name, "level": level, "bypassesPlayerLimit": False}
                       for name, level in levels.items()])


def file_hash(path, kind="sha256"):
    digest = hashlib.new(kind)
    with open(path, "rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def free_port():
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


def _end_with_parent():
    """The kernel ends the server when this program dies, so nothing is left behind."""
    try:
        ctypes.CDLL(None).prctl(1, signal.SIGTERM)
    except (AttributeError, OSError):
        pass


def core(version):
    """The answer of a client that knows the core pack of its release."""
    words = [b"minecraft", b"core", version.client_version.encode()]
    return bytes([version.name("configuration_input", "select_known_packs"), 1]) + b"".join(bytes([len(w)]) + w for w in words)


class Server:
    kind = None

    def __init__(self, version, work, world=None, seed=0, port=None, modules=None):
        self.version, self.seed, self.modules = version, seed, modules
        self.protocol = version.protocol
        self.settings = dict(world or {})
        # Several probes restart with different properties. Keep the definition reusable.
        if "properties" in self.settings:
            self.settings["properties"] = dict(self.settings["properties"])
        self.port = port or free_port()
        self.directory = Path(work).resolve()
        if self.directory.exists():
            raise ProbeError(f"{self.directory} already exists")
        self.directory.mkdir(parents=True)
        self.world = self.directory / "world"
        self.client_origin = time.time_ns() // 1_000_000
        self.process, self.lines, self.marks, self.clients, self.rate = None, [], 0, [], 20
        self.changed = threading.Condition()

    # The process.
    def launch(self, command, ready, timeout):
        self.rate = 20
        self.process = subprocess.Popen(command, cwd=self.directory, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=subprocess.STDOUT, text=True, bufsize=1, errors="replace",
                                        start_new_session=True, preexec_fn=_end_with_parent)
        begin = len(self.lines)
        self.reader = threading.Thread(target=self._read, args=(self.process,), daemon=True)
        self.reader.start()
        self.wait(ready, begin, timeout)

    def _read(self, process):
        for line in process.stdout:
            with self.changed:
                self.lines.append(line.rstrip("\n"))
                self.changed.notify_all()
        process.wait()
        with self.changed:
            self.lines.append(EXIT)
            self.changed.notify_all()

    def wait(self, pattern, begin, timeout=300):
        """The index of the first line from `begin` on that matches; the end of the server is an error."""
        pattern, deadline, at = re.compile(pattern), time.monotonic() + timeout, begin
        with self.changed:
            while True:
                while at < len(self.lines):
                    if self.lines[at] == EXIT:
                        said = [line for line in self.lines[:-1] if not re.match(r"\s*(at |\.\.\. \d+ more)", line)]
                        raise ProbeError(f"the server ended with status {self.process.poll()}: " + " | ".join(said[-12:])[-1500:])
                    if pattern.search(self.lines[at]):
                        return at
                    at += 1
                left = deadline - time.monotonic()
                if left <= 0:
                    raise ProbeError(f"no line {pattern.pattern!r} in {timeout} s")
                self.changed.wait(min(left, 1))

    def raw(self, *lines):
        try:
            self.process.stdin.write("".join(line + "\n" for line in lines))
            self.process.stdin.flush()
        except (BrokenPipeError, ValueError) as error:
            raise ProbeError(f"the console is closed: {error}") from error

    def stop(self):
        for client in list(self.clients):
            client.quit()
        if self.process and self.process.poll() is None:
            try:
                self.raw("stop")
                self.process.wait(240)
            except (ProbeError, subprocess.TimeoutExpired):
                self.process.kill()
                self.process.wait()
        if self.process:
            self.reader.join(30)
            self.process.stdout.close()
            try:
                self.process.stdin.close()
            except BrokenPipeError:
                pass
            (self.directory / "console.log").write_text("\n".join(self.lines), encoding="utf-8")

    def __enter__(self):
        try:
            self.start()
        except BaseException:
            self.stop()
            raise
        return self

    def __exit__(self, *_):
        self.stop()

    # Commands.
    def setup(self, *commands):
        """Commands that must work; a refusal ends the case, because its scene does not exist.
        A leading '?' marks a command that may find nothing to do, such as clearing an empty place."""
        for command, answer in zip(commands, self.answers([command.lstrip("?") for command in commands])):
            if command.startswith("tick rate "):
                self.rate = float(command.split()[2])
            for line in answer:
                if TROUBLE.search(line) and (not command.startswith("?") or REFUSED in line):
                    raise ProbeError(f"setup {command[:200]!r}: {line[:200]}")

    def ask(self, command):
        """The lines the server prints as the answer to one command; errors are answers too."""
        return self.answers([command], asking=True)[0]

    def rules(self, **rules):
        """Sets game rules by their name in capabilities.json; rules the version lacks are left out."""
        for key, value in rules.items():
            name = self.version.name("rule", key)
            if name is not None:
                self.setup(f"gamerule {name} {str(value).lower()}")

    # The clock. Nothing here sleeps for a guessed time: game time is read until it has moved.
    def freeze(self):
        if not self.version.can("tick_command"):
            raise ProbeError(f"{self.version} cannot stop its clock")
        self.setup("tick freeze")

    def game_time(self):
        for line in self.answers(["time query gametime"])[0]:
            if (match := re.search(r"The time is (\d+)", line)):
                return int(match.group(1))
        raise ProbeError("no answer to time query gametime")

    def _reach(self, goal, timeout):
        deadline = time.monotonic() + timeout
        while (now := self.game_time()) < goal:
            if time.monotonic() > deadline:
                raise ProbeError(f"game time {now} did not reach {goal} in {timeout} s")
            time.sleep(0.01)
        return now

    def step(self, ticks=1, timeout=600):
        """Exactly `ticks` ticks of the frozen server."""
        goal = self.game_time() + ticks
        self.raw(f"tick step {ticks}")
        now = self._reach(goal, timeout)
        if now != goal:
            raise ProbeError(f"stepped to {now} instead of {goal}; is the server frozen?")

    def sprint(self, ticks, timeout=3600):
        begin = len(self.lines)
        self.raw(f"tick sprint {ticks}")
        self.wait(r"Sprint (completed|of)", begin, timeout)

    def load(self, x1, z1, x2, z2, timeout=600):
        """Keeps the chunks between two block columns loaded and waits until they are."""
        first, last = (x1 >> 4, z1 >> 4), (x2 >> 4, z2 >> 4)
        side = 16   # one command takes at most 256 chunks
        for x in range(first[0], last[0] + 1, side):
            for z in range(first[1], last[1] + 1, side):
                self.setup(f"forceload add {x * 16} {z * 16} {min(x + side - 1, last[0]) * 16} "
                           f"{min(z + side - 1, last[1]) * 16}")
        tests = [f"execute if loaded {x * 16} 0 {z * 16}"
                 for x in range(first[0], last[0] + 1) for z in range(first[1], last[1] + 1)]
        deadline = time.monotonic() + timeout
        while not all("Test passed" in answer for answer in self.answers(tests)):
            if time.monotonic() > deadline:
                raise ProbeError("the chunks did not load")
            time.sleep(0.2)

    def join(self, name=OPERATOR, **options):
        # A server counts the time that a login may take in ticks, so a fast clock can end it.
        fast = self.rate > 100
        if fast:
            self.answers(["tick rate 20"])
        try:
            client = Client(self, name, self.modules, **options)
        finally:
            if fast:
                self.answers([f"tick rate {self.rate}"])
        self.clients.append(client)
        return client


class OfficialServer(Server):
    kind = "official"

    def __init__(self, version, work, jar, cache, java="java", memory="2G", rcon=False, packs=(), **options):
        super().__init__(version, work, **options)
        self.jar, self.cache, self.java, self.memory = Path(jar).resolve(), Path(cache).resolve(), java, memory
        self.packs, self.password = list(packs), secrets.token_hex(16) if rcon else None
        self.identity = file_hash(self.jar, "sha1")
        if self.identity != version.server_sha1:
            raise ProbeError(f"the jar for {version} is not the one of its description (sha1 {self.identity[:12]}...)")
        for folder in self.packs:
            if folder not in version.feature_packs:
                raise ProbeError(f"{version} has no feature pack {folder}")

    def properties(self):
        flat = self.settings.get("flat", FLAT)
        result = {
            "server-ip": "127.0.0.1", "server-port": self.port, "online-mode": False, "level-seed": self.seed,
            "level-type": "minecraft\\:flat", "generator-settings": json.dumps(flat, separators=(",", ":")),
            "generate-structures": False, "view-distance": 4, "simulation-distance": 4, "spawn-protection": 0,
            "difficulty": "normal", "gamemode": "survival", "enforce-secure-profile": False, "allow-flight": True,
            "pause-when-empty-seconds": -1, "max-tick-time": -1, "sync-chunk-writes": False,
            "enable-command-block": True, "spawn-monsters": True,
        }
        if self.packs:
            result["initial-enabled-packs"] = ",".join(["vanilla", *self.packs])
        if self.password:
            self.rcon_port = free_port()
            result |= {"enable-rcon": True, "rcon.port": self.rcon_port, "rcon.password": self.password}
        return result | self.settings.get("properties", {})

    def start(self):
        write = lambda name, text: (self.directory / name).write_text(text, encoding="utf-8")
        write("eula.txt", "eula=true\n")
        plain = lambda value: str(value).lower() if isinstance(value, bool) else value
        write("server.properties", "".join(f"{key}={plain(value)}\n" for key, value in self.properties().items()))
        write("ops.json", operators(self.settings))
        self.cache.mkdir(parents=True, exist_ok=True)
        self.launch([self.java, f"-Xmx{self.memory}", f"-DbundlerRepoDir={self.cache / self.identity}", "-jar",
                     str(self.jar), "nogui"], r"\]: Done \(", 900)

    def rcon(self):
        if not self.password:
            raise ProbeError("the server was started without RCON")
        return Rcon(self.rcon_port, self.password)

    def _marker(self):
        self.marks += 1
        return f"probe-mark-{self.marks}-end"

    def answers(self, commands, timeout=600, asking=False):
        """One list of lines per command. Only the server thread answers: anything else that happens to be
        printed meanwhile, such as a stack trace, does not count. Warnings and errors in the log can be part of an
        observation, but most are about the machine, so they do not make a setup command fail."""
        begin, marks, levels = len(self.lines), [], ("INFO", "WARN", "ERROR") if asking else ("INFO",)
        for command in commands:
            marks.append(self._marker())
            self.raw(command, f"say {marks[-1]}")
        result, at = [], begin
        for mark in marks:
            end = self.wait(rf"\] {mark}$", at, timeout)
            found = (LOG_LINE.match(line) for line in self.lines[at:end])
            result.append([match.group(3) for match in found
                           if match and match.group(1) == "Server thread" and match.group(2) in levels
                           and not CHATTER.search(match.group(3))])
            at = end + 1
        return result

    def mark_client(self, client, mark):
        """The console and a client's connection are not ordered. So first the client's packets have to be
        handled, then a whole tick has to pass, in which windows and players send their changes."""
        client.request(op="settle")
        self.answers(["seed"])
        self.answers(["seed"])
        self.raw(f"say {mark}")

    def pack(self, name, files):
        write_pack(self.world / "datapacks" / name, name, self.version, files)

    def reload(self):
        begin = len(self.lines)
        self.raw("reload")
        self.wait(r"Loaded \d+ advancements|Failed to execute reload", begin)
        self.answers(["seed"])


class CircuitServer(Server):
    kind = "circuit"
    CLOCK = re.compile(r"(tick|time query gametime|seed|save-all|save-on|save-off|stop)\b")
    # Refusals that only say 'not in this tick'.
    LATER = re.compile(r"Retry after a complete tick|not yet available|settled entity source|Placement result capacity exceeded|Wait for the current")

    EACH = re.compile(r"execute as (@e(?:\[\S*\])?) ")

    def __init__(self, version, work, binary, jar, builtin=(), turns=False, **options):
        super().__init__(version, work, **options)
        self.binary, self.jar = Path(binary).resolve(), jar
        self.builtin = list(builtin)
        if version.circuit_bundle is None:
            raise ProbeError(f"Circuit does not serve {version}")
        self.identity = file_hash(self.binary)
        self.operator, self.packs, self.frozen = None, [], False
        self.turns = turns      # whether what a client sends takes effect while the clock is frozen
        self.patient = turns    # whether an answer may come from a later tick than the question
        if not jar:
            raise ProbeError(f"Circuit's answers need the texts in the jar of {version}")
        self.language = language(jar, version)
        self.errors = message_pattern(self.language)

    def start(self):
        self.operator = None
        flat = self.settings.get("flat", FLAT)
        # "circuit" in the world of a scene replaces properties here alone: its superflat worlds have no End island.
        wanted = self.settings.get("properties", {}) | self.settings.get("circuit", {})
        lines = {
            "online-mode": "false", "bind-address": "127.0.0.1", "port": self.port, "level-seed": self.seed,
            "level-type": "minecraft:flat", "generator-settings": json.dumps(flat, separators=(",", ":")),
            "allow-local-commands": "true", "player-rules": "v15", "pause-when-empty-seconds": 0,
            "entity-namespace": str(uuid.uuid5(uuid.NAMESPACE_URL, "circuit-probe")), "difficulty": "normal",
            "view-distance": 4, "simulation-distance": 4, "vanilla-server-jar": self.jar,
        }
        if "operators" in self.settings:
            # Local commands give everyone level four and disable spawn protection.
            lines["allow-local-commands"] = "false"
            self.world.mkdir(exist_ok=True)
            (self.world / "ops.json").write_text(operators(self.settings), encoding="utf-8")
        for key in ("difficulty", "view-distance", "simulation-distance", "allow-nether", "allow-flight", "hardcore", "enable-command-block", "max-players",
                    "spawn-monsters", "spawn-water-ambient", "experimental-passive-spawning", "generate-structures", "accepts-transfers",
                    "spawn-protection", "entity-broadcast-range-percentage", "op-permission-level",
                    "enable-query", "query.port", "hide-online-players", "require-resource-pack"):
            if key in wanted:
                lines[key] = str(wanted[key]).lower()
        for key in ("resource-pack", "resource-pack-id", "bug-report-link"):
            if key in wanted:
                lines[key] = wanted[key]
        if wanted.get("level-type") == "minecraft:normal":
            reports = self.version.jar_variable.replace("VANILLA_JAR", "BIOME_REPORTS")
            if not os.environ.get(reports):
                raise ProbeError(f"a normal world needs {reports}")
            del lines["generator-settings"]
            lines.update({"biome-reports": os.environ[reports], "level-type": "minecraft:normal",
                          "generate-structures": str(wanted["generate-structures"]).lower()})
        config = self.directory / "circuit.properties"
        config.write_text("".join(f"{key}={value}\n" for key, value in lines.items())
                          + "".join(f"builtin-pack={pack}\n" for pack in self.builtin)
                          + "".join(f"data-pack={pack}\n" for pack in self.packs), encoding="utf-8")
        # The prompt and the hash go through a file like the official one: its reader, too, goes on without a broken value.
        offered = {key: wanted[key] for key in ("resource-pack", "resource-pack-id", "resource-pack-prompt", "resource-pack-sha1") if key in wanted}
        official = []
        if "resource-pack-prompt" in offered or "resource-pack-sha1" in offered:
            file = self.directory / "server.properties"
            file.write_text("".join(f"{key}={value}\n" for key, value in offered.items()), encoding="utf-8")
            official = ["--properties", str(file)]
        try:
            self.launch([str(self.binary), "--serve", "--console", "--game-version", self.version.circuit_bundle, *official,
                         "--world", str(self.world), "--config", str(config)], r"^Serving ", 300)
        except ProbeError:
            # It says so when it does not accept a world or a data pack; a crash says nothing of the kind.
            refusal = [line for line in self.lines if line.startswith("circuit-server: ")]
            if refusal and self.process.poll() == 1:
                raise Unsupported(refusal[-1]) from None
            raise

    def _operator(self):
        if self.operator is None:
            self.operator = self.join()
        return self.operator

    def join(self, name=OPERATOR, **options):
        # Circuit keeps a client without the core pack out of generated worlds and other dimensions. A real one has it.
        if not options.get("defer_selection") and options.get("pack") is None:
            options.setdefault("selection", core(self.version))
        client = super().join(name, **options)
        if self.frozen and client.entity is not None:
            self.step(1)   # Circuit makes the player in the next tick, and loses what a command gives before
        return client

    def answers(self, commands, timeout=300, asking=False):
        result = []
        for command in commands:
            if self.CLOCK.match(command):
                self.frozen = command == "tick freeze" or self.frozen and command != "tick unfreeze"
                begin = len(self.lines)
                self.raw(command, "seed")
                end = self.wait(r"^Seed: ", begin, timeout)
                result.append([line for line in self.lines[begin:end]])
                continue
            for attempt in range(10):
                answer = self._say(command)
                if not any(self.LATER.search(line) for line, _ in answer):
                    break
                if self.frozen:
                    # Circuit reads the world only while its clock runs. A scene may take a few ticks longer
                    # to build, but a question must be answered for the tick it was asked in.
                    if asking and not self.patient:
                        break
                    self.raw("tick unfreeze")
                time.sleep(0.05 * (attempt + 1))
            if self.frozen and attempt:
                self.raw("tick freeze")
            if asking and not answer and self.turns and self.frozen:
                self.step(2)   # some commands answer once the tick has run them
                answer = self._heard()
            refusal = [line for line, refused in answer if refused]
            if asking and not answer and (nobody := self.EACH.match(command)) and \
                    self.ask(f"execute if entity {nobody[1]}") == ["Test failed"]:
                result.append([])   # the command ran for nobody, and the game says nothing either
                continue
            if refusal or (asking and not answer):
                # Silence is no answer: a command that Circuit drops would agree with an official command
                # that prints nothing. Many setup commands succeed silently, and they prove nothing.
                raise Unsupported(f"{command[:120]}: {refusal[0] if refusal else 'no answer'}")
            result.append([line for line, _ in answer])
        return result

    def _say(self, command):
        client = self._operator()
        client.skip()   # and no marker first: with a frozen clock that would open the next tick
        client.send("chat_command", command=command)
        return self._heard()

    def _heard(self):
        answer = []
        for kind, packet, params in self._operator().rows():
            if kind == "rx" and packet == "system_chat":
                content = simple(params["content"])
                text = render(content, self.language)
                # Circuit refuses in red words of its own. Errors of the game are red, too, but are
                # translated messages or the plain text of one.
                own = isinstance(content, dict) and content.get("color") == "red" and "translate" not in content
                answer.append((text, own and not self.errors.fullmatch(text)))
        return answer

    def mark_client(self, client, mark):
        """Chat overtakes what an earlier packet does to the world. So first the client's packets have to be
        handled, then two ticks have to pass."""
        early = f"{mark.removesuffix('-end')}-early"
        sender = client
        if self.frozen and self.turns and client is not self.operator:
            client.request(op="settle")
            self.step(3)   # one takes the input, the next ones show what it did
        if "operators" in self.settings and client is not self.operator:
            client.request(op="settle")
            sender = self._operator()
        sender.send("chat_command", command=f"say {early}")
        client.until(early)
        if not self.frozen:
            self._reach(self.game_time() + 2, 60)
        sender.send("chat_command", command=f"say {mark}")

    def pack(self, name, files):
        root = self.directory / "packs" / name
        if root in self.packs:
            write_pack(root, name, self.version, files)
            return
        if self.process:
            raise Unsupported("a data pack installed while the server runs")
        self.packs.append(write_pack(root, name, self.version, files))

    def reload(self):
        raise Unsupported("reload")

    def sprint(self, ticks, timeout=3600):
        begin = len(self.lines)
        self.raw(f"tick sprint {ticks}")
        self.wait(r"[Ss]print.*(complete|finish)", begin, timeout)


def write_pack(root, name, version, files):
    """Keys of `files` are '<pack folder>:<namespace>/<path>', with the folder's name from the description. What a key that
    ends in .nbt holds is written as a compressed compound."""
    meta = {"pack": {"pack_format": version.pack_formats["data"], "description": name}}
    for key, content in {"pack.mcmeta": meta, **files}.items():
        if ":" in key:
            folder, _, rest = key.partition(":")
            namespace, _, path = rest.partition("/")
            key = f"data/{namespace}/{version.name('pack_folder', folder)}/{path}"
        path = root / key
        path.parent.mkdir(parents=True, exist_ok=True)
        if key.endswith(".nbt"):
            path.write_bytes(nbt.packed(content))
        else:
            path.write_text(content if isinstance(content, str) else json.dumps(content), encoding="utf-8")
    return root


def language(jar, version):
    """The English texts of the official server, read from its jar while a run needs them."""
    inner_name = f"META-INF/versions/{version}/server-{version}.jar"
    with zipfile.ZipFile(jar) as outer:
        source = outer.open(inner_name) if inner_name in outer.namelist() else open(jar, "rb")
        with source, zipfile.ZipFile(source) as inner:
            return json.loads(inner.read(version.path("language")))


def message_pattern(texts):
    """Matches the messages that commands print. Those that are little more than a placeholder match anything."""
    parts = []
    for key, text in texts.items():
        if key.startswith(("commands.", "argument", "parsing.", "clear.")) and len(re.sub(r"%(\d+\$)?s", "", text)) >= 6:
            parts.append(".*".join(re.escape(piece) for piece in re.split(r"%(?:\d+\$)?s", text)))
    return re.compile("|".join(parts) or r"(?!)", re.DOTALL)


def render(content, texts):
    """A chat message as the console would print it."""
    if isinstance(content, list):
        return "".join(render(part, texts) for part in content)
    if not isinstance(content, dict):
        return str(content)
    if "translate" in content:
        values = [render(value, texts) for value in content.get("with", [])]
        position = iter(range(len(values)))

        def one(match):
            if match.group(0) == "%%":
                return "%"
            index = int(match.group(1)) - 1 if match.group(1) else next(position, len(values))
            return values[index] if index < len(values) else match.group(0)
        text = re.sub(r"%%|%(?:(\d+)\$)?[sd]", one, texts.get(content["translate"], content["translate"]))
    else:
        text = str(content.get("text", content.get("", "")))
    return text + "".join(render(part, texts) for part in content.get("extra", []))
