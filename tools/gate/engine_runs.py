"""Check the engine matrix across the execution logs of one build mode."""
import sys
from collections import Counter
from pathlib import Path

VERSIONS = ("1.21.8", "1.21.4")


def expected_rows(catalogue, engine):
    """The reviewed inputs are independent of directory walks in the tests."""
    def row(program, version, name, seed=0, restores=0, packs="none", result="PASS", starts=1, executor=engine):
        return (program + "_tests", executor, "java-" + version, packs, str(seed), name, result, str(starts), str(restores))

    for version in VERSIONS:
        yield row("evidence", version, "placement", 7)
        # The newest rules start from a state.
        yield row("evidence", version, "placement", 7, restores=1)
        for seed in range(1, 65):
            yield row("simulation", version, "random_machine", seed)
    for line in catalogue.splitlines():
        fields = line.partition("#")[0].split()
        if not fields:
            continue
        kind, name, *params = fields
        if kind == "recovery":
            seed, restores = map(int, params)
            if restores < 1:
                raise ValueError(f"no restored state for {name}")
            for version in VERSIONS:
                yield row("storage", version, name, seed, restores, starts=0)
            continue
        if kind == "scenario":
            seed, samples = map(int, params)
            if samples < 1:
                raise ValueError(f"no Anvil samples for {name}")
            for version in VERSIONS:
                yield row("simulation", version, name, seed, 4)
            yield row("storage", "1.21.8", name, seed, 3)
            yield row("anvil", "1.21.8", name, seed, samples)
            continue
        if kind == "fixture":
            dependency, *params = params
            if dependency not in ("loot", "basic", "documented"):
                raise ValueError(f"unknown fixture type: {line}")
            outcome = "UNSUPPORTED" if dependency == "loot" else "PASS"
            directory = "documented" if dependency == "documented" else "reference"
            path = f"{directory}/{name}.ctrace"
            yield row("evidence", "1.21.8", path, result=outcome)
            if dependency == "loot":
                yield row("content", "1.21.8", path, packs="official")
        elif kind == "machine":
            rules, restores, *params = params
        elif kind != "open":
            raise ValueError(f"unknown engine input: {line}")
        if not params or not set(params) <= set(VERSIONS):
            raise ValueError(f"missing or unknown version: {line}")
        for version in params:
            suffix = "" if version == "1.21.8" else "-" + version
            if kind == "machine":
                directory = "machines" + suffix + ("" if rules == "plain" else "-" + rules)
                yield row("content", version, f"{directory}/{name}.ctrace", restores=int(restores), packs="official", starts=0)
            elif kind == "open":
                yield row("evidence", version, f"open{suffix}/{name}.ctrace", result="KNOWN_MISMATCH")
            else:
                path = f"harness{suffix}/{name}.ctrace"
                for executor in dict.fromkeys((engine, "oracle")):
                    yield row("evidence", version, path, result=outcome, executor=executor)
                    yield row("content", version, path, packs="official", executor=executor)


def observed_rows(logs):
    for program, log in logs:
        for line in log.read_bytes().splitlines():
            if line.startswith(b"ENGINE_RUN"):
                fields = line.decode().split("\t")
                if len(fields) != 9 or fields[0] != "ENGINE_RUN":
                    raise ValueError(f"malformed run in {log}: {line!r}")
                yield (program, *fields[1:])


def check(catalogue, logs, engine):
    expected = Counter(expected_rows(catalogue, engine))
    if any(count != 1 for count in expected.values()):
        raise ValueError("duplicate input in the engine matrix")
    actual = Counter(observed_rows(logs))
    if first := next(iter(expected - actual), None):
        raise ValueError(f"missing engine run: {first}")
    if first := next(iter(actual - expected), None):
        raise ValueError(f"unexpected or duplicated engine run: {first}")
    return sorted(actual)


if __name__ == "__main__":
    catalogue, engine, *logs = sys.argv[1:]
    try:
        rows = check(Path(catalogue).read_text(),
                     [(name, Path(path)) for name, path in (item.split("=", 1) for item in logs)], engine)
    except (OSError, ValueError) as error:
        sys.exit(str(error))
    print("program\tengine\tbundle\tpacks\tseed\tinput\toutcome\tstarts\trestores")
    for record in rows:
        print(*record, sep="\t")
    totals = Counter(r[6] for r in rows)
    print(f"# {len(rows)} inputs, {totals['PASS']} passed, {totals['UNSUPPORTED']} unsupported, "
          f"{totals['KNOWN_MISMATCH']} known mismatches")
