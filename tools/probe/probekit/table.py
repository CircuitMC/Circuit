# SPDX-License-Identifier: AGPL-3.0-only
"""The support table: what Circuit's recordings say against the official ones, by family and version."""
from . import compare, recording
from .runner import location

NOT_RUN = "not-run"


def build(probes, versions, recordings, families):
    rows = []
    for probe in probes.values():
        for version in versions.values():
            row = {"probe": probe.id, "families": probe.families, "version": str(version)}
            official = recording.read(location(recordings, "official", version, probe))
            if version.missing(probe.requires):
                row["result"] = compare.NOT_APPLICABLE
            elif not location(recordings, "circuit", version, probe).is_file() or not official.header:
                row["result"] = NOT_RUN
            else:
                circuit = recording.read(location(recordings, "circuit", version, probe))
                if official.header.get("revision") != probe.revision:
                    result = compare.Result(compare.FAILED, reason="recorded by another revision of the probe")
                else:
                    result = compare.compare(official, circuit, probe.tolerance)
                row |= {"result": result.kind, "counts": result.counts(), "binary": circuit.header.get("identity")}
                if result.reason:
                    row["reason"] = result.reason
            rows.append(row)
    summary = []
    for family, name in families.items():
        cells = {}
        for version in versions:
            mine = [row for row in rows if family in row["families"] and row["version"] == version]
            counts = {kind: sum(row.get("counts", {}).get(kind, 0) for row in mine) for kind in compare.RESULTS}
            present = {row["result"] for row in mine}
            order = (compare.FAILED, NOT_RUN, *compare.WORST_FIRST[1:])
            cells[version] = {"result": next((kind for kind in order if kind in present), "no-probe"),
                              "probes": len(mine), "counts": counts}
        summary.append({"family": family, "name": name, "versions": cells})
    return {"schema": "circuit-probe-table-1", "versions": list(versions), "families": summary, "probes": rows}


def cell(entry):
    if entry["result"] in ("no-probe", NOT_RUN):
        return entry["result"].replace("-", " ")
    counts = ", ".join(f"{count} {kind}" for kind, count in entry["counts"].items() if count)
    return f"**{entry['result']}**" + (f" ({counts})" if counts else "")


def markdown(table):
    head = ["Family", *table["versions"]]
    lines = ["# Probe results by family", "",
             "A probe covers the cases it lists, not its whole family. Only `same` is evidence of support.", "",
             "| " + " | ".join(head) + " |", "|" + " --- |" * len(head)]
    for row in table["families"]:
        lines.append("| " + " | ".join([f"{row['family']} {row['name']}",
                                        *(cell(row["versions"][version]) for version in table["versions"])]) + " |")
    lines += ["", "| Probe | Families | Version | Result | Reason |", "| --- | --- | --- | --- | --- |"]
    for row in table["probes"]:
        counts = {"result": row["result"], "counts": row.get("counts", {})}
        reason = row.get("reason", "").replace("|", "\\|")
        lines.append(f"| `{row['probe']}` | {', '.join(row['families'])} | {row['version']} | {cell(counts)} | {reason} |")
    return "\n".join(lines) + "\n"
