#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Generate areas on an unmodified official server and keep the saved columns.

The server starts frozen, so no block, fluid or random tick changes what the
generator wrote. Areas are force-loaded, waited for and saved. The caller must
have accepted the Minecraft EULA. Example:

    record.py --jar server.jar --version 1.21.8 --seed 20261223 --port 25700 \\
        --work /tmp/w --out recordings/a --area overworld:32,32,63,63
"""
import argparse
import hashlib
import json
import queue
import re
import shutil
import subprocess
import threading
import time
from pathlib import Path

FOLDERS = {"overworld": "", "the_nether": "DIM-1", "the_end": "DIM1"}


class Server:
    def __init__(self, jar, work, memory, bundle):
        self.lines = queue.Queue()
        self.log = open(work / "console.log", "w")
        self.process = subprocess.Popen(
            ["nice", "java", f"-Xmx{memory}", f"-DbundlerRepoDir={bundle}", "-jar", str(jar), "--nogui"], cwd=work, text=True,
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        for line in self.process.stdout:
            self.log.write(line)
            self.log.flush()
            self.lines.put(line)
        self.lines.put(None)

    def send(self, command):
        self.process.stdin.write(command + "\n")
        self.process.stdin.flush()

    def expect(self, pattern, seconds):
        end = time.monotonic() + seconds
        while True:
            line = self.lines.get(timeout=max(0.01, end - time.monotonic()))
            if line is None:
                raise RuntimeError("the server stopped; see console.log")
            if re.search(pattern, line):
                return line


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--jar", type=Path, required=True)
    parser.add_argument("--version", required=True)
    parser.add_argument("--seed", type=int, required=True)
    parser.add_argument("--port", type=int, required=True)
    parser.add_argument("--work", type=Path, required=True, help="an empty or absent scratch directory")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--memory", default="2G")
    parser.add_argument("--area", action="append", required=True, help="dimension:x0,z0,x1,z1 in columns, inclusive")
    parser.add_argument("--property", action="append", default=[], help="an extra server.properties line")
    parser.add_argument("--pack", type=Path, action="append", default=[], help="a data pack directory of the new world")
    parser.add_argument("--command", action="append", default=[], help="a console command after the areas exist")
    parser.add_argument("--collect", action="store_true", help="only copy the files of a run that has saved")
    args = parser.parse_args()
    areas = []
    for text in args.area:
        dimension, _, box = text.partition(":")
        x0, z0, x1, z1 = (int(v) for v in box.split(","))
        if dimension not in FOLDERS or x1 < x0 or z1 < z0:
            parser.error(f"invalid area {text}")
        areas.append((dimension, x0, z0, x1, z1))
    args.work.mkdir(parents=True, exist_ok=True)
    if not args.collect and any(args.work.iterdir()):
        parser.error("the work directory is not empty")
    (args.work / "eula.txt").write_text("eula=true\n")
    properties = [f"level-seed={args.seed}", f"server-port={args.port}", "server-ip=127.0.0.1", "online-mode=false",
                  "pause-when-empty-seconds=-1", "max-tick-time=-1", "sync-chunk-writes=false", *args.property]
    (args.work / "server.properties").write_text("\n".join(properties) + "\n")
    for pack in args.pack if not args.collect else ():
        shutil.copytree(pack, args.work / "world" / "datapacks" / pack.name)
    if not args.collect:
        # The jar unpacks its libraries here; recordings of one version share them.
        bundle = args.work.resolve().parent / f"bundle-{args.version}"
        bundle.mkdir(exist_ok=True)
        server = Server(args.jar.resolve(), args.work, args.memory, bundle)
        try:
            server.expect(r"Done \(", 900)
            server.send("tick freeze")
            server.expect(r"frozen", 60)
            for dimension, x0, z0, x1, z1 in areas:
                inside = f"execute in minecraft:{dimension} "
                for z in range(z0, z1 + 1, 16):
                    for x in range(x0, x1 + 1, 16):
                        server.send(f"{inside}run forceload add {x * 16} {z * 16} "
                                    f"{min(x + 15, x1) * 16} {min(z + 15, z1) * 16}")
                        server.expect(r"to be force loaded|No chunks were marked", 900)
                for z in range(z0, z1 + 1):
                    for x in range(x0, x1 + 1):
                        while True:
                            server.send(f"{inside}if loaded {x * 16} 0 {z * 16}")
                            if "passed" in server.expect(r"Test (passed|failed)", 900):
                                break
                            time.sleep(0.5)
            for command in args.command:
                server.send(command)
                time.sleep(0.2)
            server.send("save-all flush")
            server.expect(r"Saved the game", 3600)
            server.send("stop")
            try:
                server.process.wait(600)
            except subprocess.TimeoutExpired:
                # The flush above has already written every chunk.
                print("the server did not stop in time and is killed after its flush")
        finally:
            if server.process.poll() is None:
                server.process.kill()
                server.process.wait()
    args.out.mkdir(parents=True, exist_ok=True)
    kept = {}
    for dimension in sorted({a[0] for a in areas}):
        source = args.work / "world" / FOLDERS[dimension]
        for folder in ("region", "entities"):
            target = args.out / dimension / folder
            target.mkdir(parents=True, exist_ok=True)
            for path in (source / folder).glob("*.mca"):
                if path.stat().st_size:
                    shutil.copy2(path, target / path.name)
                    kept[f"{dimension}/{folder}/{path.name}"] = digest(path)
    shutil.copy2(args.work / "world" / "level.dat", args.out / "level.dat")
    shutil.copy2(args.work / "console.log", args.out / "console.log")
    (args.out / "manifest.json").write_text(json.dumps({
        "version": args.version, "jar_sha256": digest(args.jar), "seed": args.seed, "properties": properties,
        "areas": args.area, "commands": args.command, "files": kept}, indent=1) + "\n")


if __name__ == "__main__":
    main()
