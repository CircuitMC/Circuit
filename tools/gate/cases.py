"""Check Suite::finish output against an unfiltered list from the same binary."""

import re
import sys
from itertools import zip_longest
from pathlib import Path


def check(program, inventory, log, shard):
    names = Path(inventory).read_bytes().splitlines()
    if not names or any(not name for name in names):
        raise SystemExit("empty case list or case name")
    if names != sorted(set(names)):
        raise SystemExit("duplicate or unsorted case names in inventory")
    if shard == "list":
        return f"{len(names)} registered cases"

    index, count = map(int, (shard or "0/1").split("/"))
    expected = names[index::count]
    lines = Path(log).read_bytes().splitlines()
    # The runner prints a timing line only after the case body succeeds.
    timing = re.compile(rb"  \[[0-9]+\.[0-9] s\] (.*)")
    actual = [match[1] for line in lines if (match := timing.fullmatch(line))]
    for position, (want, got) in enumerate(zip_longest(expected, actual), 1):
        if want != got:
            raise SystemExit(f"case {position} expected {want!r}, got {got!r}")

    summary = f"{program}: {len(expected)} passed, 0 failed, 0 skipped for a missing jar".encode()
    if not lines or lines[-1] != summary or sum(line.startswith(program.encode() + b": ") for line in lines) != 1:
        raise SystemExit(f"expected one final summary for {len(expected)} passed cases")
    return f"{len(actual)} passed, 0 failed"


if __name__ == "__main__":
    print(check(*sys.argv[1:]))
