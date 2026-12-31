#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Write the version, profile, behavior and evidence inventory as JSON Lines.

Unlike a release qualification, the inventory includes missing and unverified
work. Use --official to include resources from both pinned server artifacts.
"""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import subprocess
import sys
from zipfile import BadZipFile

import compat_ledger
import official_inventory

PROFILES = compat_ledger.PROFILES
# A resource needs an owner even when no mechanic names that resource yet.
# Each row gives its primary group, package, source and acceptance test area.
FAMILIES = {
    "V01": ("A0", "CI4", "tools/gate", "tests/tools"),
    "V02": ("A1", "BL4", "src/gameplay", "tests/rules"),
    "V03": ("A1", "PL1", "src/gameplay", "tests/content"),
    "V04": ("A5", "CI2", "src/data", "tests/data"),
    "V05": ("A1", "CH1", "src/runtime", "tests/sim"),
    "V06": ("A1", "LI1", "src/gameplay", "tests/sim"),
    "V07": ("A1", "RT1", "src/runtime", "tests/sim"),
    "V08": ("A3", "WG1", "src/server", "tests/view"),
    "V09": ("A3", "WG9", "src/server", "tests/view"),
    "V10": ("A3", "WG3", "src/gameplay", "tests/sim"),
    "V11": ("A1", "BL4", "src/gameplay", "tests/rules"),
    "V12": ("A1", "BL3", "src/gameplay", "tests/rules"),
    "V13": ("A1", "BL4", "src/gameplay", "tests/rules"),
    "V14": ("A1", "BL1", "src/gameplay", "tests/rules"),
    "V15": ("A1", "TM1", "src/gameplay", "tests/sim"),
    "V16": ("A1", "BL5", "src/gameplay", "tests/rules"),
    "V17": ("A1", "TM1", "src/gameplay", "tests/sim"),
    "V18": ("A1", "TM1", "src/gameplay", "tests/sim"),
    "V19": ("A2", "EF2", "src/gameplay", "tests/sim"),
    "V20": ("A2", "EF4", "src/gameplay", "tests/rules"),
    "V21": ("A2", "EF6", "src/gameplay", "tests/rules"),
    "V22": ("A2", "PL2", "src/gameplay", "tests/view"),
    "V23": ("A2", "EF9", "src/gameplay", "tests/rules"),
    "V24": ("A2", "PL1", "src/gameplay", "tests/rules"),
    "V25": ("A1", "BL7", "src/view", "tests/view"),
    "V26": ("A4", "MB1", "src/entity", "tests/rules"),
    "V27": ("A4", "MB4", "src/gameplay", "tests/sim"),
    "V28": ("A4", "MB5", "src/entity", "tests/rules"),
    "V29": ("A4", "MB5", "src/entity", "tests/sim"),
    "V30": ("A5", "CD3", "src/data", "tests/content"),
    "V31": ("A5", "CD1", "src/view", "tests/view"),
    "V32": ("A5", "VIEW1", "src/view", "tests/view"),
    "V33": ("A5", "NET1", "src/net", "tests/net"),
    "V34": ("A5", "CI3", "src/storage", "tests/anvil"),
    "V35": ("A0", "XP1", "src/data", "tests/data"),
    "V36": ("A6", "QA1", "tools/gate", "tests/sim"),
}

# Keep cross-system requirements even when their individual parts are covered.
INTERACTIONS = {
    "unload_pending_and_restart": ("V05", "V07", "V17", "V19", "V21", "V34"),
    "technical_machine_at_chunk_edges": ("V18", "V05", "V07", "V14", "V15", "V16", "V17"),
    "light_growth_and_automation": ("V13", "V05", "V06", "V07", "V16"),
    "survival_progression": ("V29", "V08", "V10", "V22", "V23", "V24", "V25", "V30"),
    "portal_travel_with_passengers": ("V10", "V05", "V19", "V21", "V22", "V34"),
    "farm_mob_cap_loot_and_storage": ("V27", "V16", "V20", "V26", "V28", "V30"),
    "multiplayer_menu_prediction": ("V25", "V03", "V20", "V22", "V32", "V33"),
    "fresh_and_imported_exploration": ("V34", "V05", "V08", "V09", "V10", "V32"),
    "operator_reload_and_resync": ("V31", "V04", "V30", "V32", "V33", "V35"),
    "multiplayer_endurance_and_recovery": ("V36", "V05", "V19", "V22", "V33", "V34"),
}

# Performance depends on accepted behavior. Later execution models must never
# block, substitute for or implicitly satisfy single-threaded verification.
PERFORMANCE = {"V36.performance": "B1", "V36.island_performance": "phase4",
               "V36.worker_performance": "phase5"}


OWNERS = {
    "A0": "integration", "A1": "sim", "A2": "entity", "A3": "worldgen", "A4": "mob",
    "A5": "view", "A6": "integration", "B1": "sim", "phase4": "sim", "phase5": "sim",
}


def validate(ledger, manifests):
    errors = []
    if set(ledger["versions"]) != set(manifests):
        errors.append("expected a manifest for every version")
    if {f["id"] for f in ledger["families"]} != set(FAMILIES):
        errors.append("each behavior family needs its own assignment")
    errors += compat_ledger.validate_profiles(ledger, manifests)
    known = {p["id"] for p in ledger["packages"]}
    for family, (_, package, source, tests) in FAMILIES.items():
        if package not in known or package == compat_ledger.HOLDING:
            errors.append(f"{family}: missing primary package {package}")
        for folder in (source, tests):
            if not (Path(compat_ledger.ROOT) / folder).is_dir():
                errors.append(f"{family}: missing area {folder}")
    for f in ledger["features"]:
        if f["family"] not in FAMILIES:
            errors.append(f"{f['id']}: family lacks coverage assignment")
        if isinstance(f.get("packages"), list) and compat_ledger.HOLDING in f["packages"]:
            errors.append(f"{f['id']}: needs an assigned package")
    return errors


def route(family, feature=None):
    group, primary, source, tests = FAMILIES[family]
    packages = (feature or {}).get("packages") or [primary]
    group = PERFORMANCE.get((feature or {}).get("id"), group)
    owner = "net" if family == "V33" else "storage" if family == "V34" else OWNERS[group]
    return dict(group=group, owner=owner, family=family,
                packages=packages, source=source, tests=tests)


def linked_cases(feature, bundle, profile):
    record = feature["versions"][bundle]
    if profile == "default":
        return record["cases"]
    if "experiment_cases" in record:
        return [c for c in record["experiment_cases"] if c.endswith("@" + profile)]
    case = feature.get("profile_cases", {}).get(profile)
    return [case] if case and record["impl"] != "not_applicable" else []


def features(ledger, bundle, profile):
    for f in ledger["features"]:
        record = f["versions"][bundle]
        scope = dict(id=f["id"], milestone=f["milestone"], kind=f["kind"], tier=f["tier"],
                     **route(f["family"], f))
        if "sources" in f:
            scope["sources"] = f["sources"]
        if profile == "default":
            row = {**scope, **record, "planned": f.get("cases_planned", [])}
            row.pop("experiment_cases", None)
            if f.get("note"):
                row["note"] = f["note"]
            if record["impl"] != "not_applicable":
                if record["evidence"] == "mismatch":
                    row["gap"] = "A linked comparison still differs from its recording"
                elif record["evidence"] == "external":
                    row["gap"] = "The prior comparison requires evidence kept outside this repository"
                elif record["evidence"] != "compared":
                    row["gap"] = "No current comparison with a recording for this feature"
                elif record["impl"] != "implemented":
                    row["gap"] = "The linked examples cover part of this feature"
            yield row
        elif cases := linked_cases(f, bundle, profile):
            gap = ("Only the recorded machine layouts were compared" if cases[0].startswith("machine/") else
                   "Only pack identity and flags were checked across restart and conversion"
                   if cases[0].endswith("/metadata") else
                   "Only initial configuration with this built-in experiment was compared")
            yield {**scope, "impl": "partial", "evidence": "compared", "cases": cases, "gap": gap}
        else:
            yield {**scope, "impl": "unknown", "evidence": "none", "cases": [],
                   "gap": "Profile-specific applicability and behavior are unverified"}
    for name, families in INTERACTIONS.items():
        yield dict(id=f"interaction/{name}", kind="interaction", **route(families[0]), related=families[1:],
                   impl="unknown", evidence="none", cases=[], gap="Combined observation and restart required")


def observations(ledger, bundle, manifest, profile="default"):
    schemas = manifest["circuit_schemas"]
    links = {}
    for f in ledger["features"]:
        for name in linked_cases(f, bundle, profile):
            links.setdefault(name, []).append(f["id"])
    for case in ledger["cases"]:
        if bundle not in case["versions"] or case.get("profile", "default") != profile:
            continue
        name = case["id"]
        row = dict(id="case/" + name, kind="case", category=case["kind"], status=case["status"],
                   location=case["location"], features=sorted(links.get(name, [])), basis=case["basis"],
                   description=case["description"], **route("V01"))
        for key in ("results", "checks"):
            if key in case:
                row[key] = case[key]
        if case["kind"] == "official_trace":
            location = Path(compat_ledger.trace_location(schemas, case))
            row.update(location=str(location), sha256=sha256((Path(compat_ledger.ROOT) / location).read_bytes()).hexdigest())
        if not row["features"]:
            row["gap"] = "No ledger feature references this case"
        yield row


def reconcile(ledger, bundle, names):
    """Reject drift in the inventories shared with the official reports."""
    reported = {"command": {path for path in names["command"] if " " not in path},
                "packet": {k.removeprefix("packet/") + "/" + p for k, entries in names.items()
                           if k.startswith("packet/") for p in entries}}
    for kind, registry in (("block", "block"), ("item", "item"), ("entity", "entity_type"),
                           ("effect", "mob_effect"), ("particle", "particle_type"), ("attribute", "attribute")):
        reported[kind] = set(names["registry/" + registry])
    # Air is the empty-stack sentinel. Keep it in the report inventory.
    reported["item"].remove("air")
    for kind, actual in reported.items():
        expected = {f["name"] for f in ledger["features"] if f["kind"] == kind and
                    f["versions"][bundle]["impl"] != "not_applicable"}
        if actual != expected:
            raise ValueError(f"{bundle}/{kind}: only in reports {sorted(actual - expected)}, "
                             f"only in ledger {sorted(expected - actual)}")


def registry_family(kind):
    for prefix, family in (
        ("packet/", "V32"), ("state/", "V02"), ("pack_format/", "V30"),
        ("command", "V31"), ("server_property", "V31"), ("registry/worldgen/", "V09"),
        ("registry/loot_", "V30"), ("registry/enchantment", "V23"), ("registry/recipe", "V25"),
    ):
        if kind.startswith(prefix):
            return family
    return {
        "point_of_interest_type": "V28", "game_event": "V14", "trigger_type": "V30",
        "stat_type": "V31", "custom_stat": "V31", "ticket_type": "V05", "chunk_status": "V05",
        "menu": "V25", "entity_type": "V19", "block": "V02", "item": "V03", "fluid": "V12",
        "mob_effect": "V23", "attribute": "V23", "sound_event": "V32", "particle_type": "V32",
        "activity": "V26", "memory_module_type": "V26", "sensor_type": "V26",
        "villager_profession": "V28", "villager_type": "V28",
    }.get(kind.removeprefix("registry/"), "V03")


def resource_family(name):
    if name == "pack.mcmeta":
        return "V04"
    path = name.removeprefix("data/minecraft/").removeprefix("tags/")
    for prefix, family in (("worldgen/biome/", "V08"), ("worldgen/", "V09"), ("structure/", "V09"),
                           ("recipe/", "V25"), ("loot_table/", "V25"), ("enchantment", "V23"),
                           ("dimension_type/", "V10"), ("damage_type/", "V23"), ("dialog/", "V33")):
        if path.startswith(prefix):
            return family
    return "V30"


def resources(observed, profile):
    names, packs = observed
    for kind, entries in sorted(names.items()):
        scope = route(registry_family(kind))
        for name in entries:
            yield dict(id=f"report/{kind}/{name}", kind="report", **scope, impl="unknown", evidence="none",
                       gap="Generator identifier only. Verify availability and behavior in this profile")
    base = packs["vanilla"]
    overlay = {} if profile == "default" else packs[profile]
    for name in sorted(base.keys() | overlay.keys()):
        sources = {k: v[name] for k, v in (("vanilla", base), (profile, overlay)) if name in v}
        yield dict(id=f"pack/{name}", kind="resource", **route(resource_family(name)), sources=sources,
                   impl="unknown", evidence="none", gap="Compare the loaded value and its effects")


def rows(ledger, manifests, official=False, summary=False):
    for bundle in ledger["versions"]:
        manifest = manifests[bundle]
        observed = official_inventory.collect(manifest) if official else None
        if observed:
            reconcile(ledger, bundle, observed[0])
        stats = dict(totals=ledger["totals"][bundle], observations=ledger["observations"][bundle])
        if summary:
            yield dict(bundle=bundle, profile="default", protocol=manifest["protocol"], **stats)
            continue
        for profile in manifest["profiles"]:
            key = dict(bundle=bundle, profile=profile["id"])
            yield dict(**key, kind="profile", id="profile", flags=profile["feature_flags"], packs=profile["packs"],
                       status=profile["status"], official_inventory=official,
                       **(stats if profile["id"] == "default" else {}))
            for row in features(ledger, **key):
                yield {**key, **row}
            for row in observations(ledger, bundle, manifest, profile["id"]):
                yield {**key, **row}
            if observed:
                for row in resources(observed, profile["id"]):
                    yield {**key, **row}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--official", action="store_true", help="run Java on both pinned official server jars")
    parser.add_argument("--summary", action="store_true", help="only the default-profile totals for each version")
    args = parser.parse_args()
    ledger, manifests, errors = compat_ledger.produce()
    if not errors:
        errors = validate(ledger, manifests)
    if errors:
        sys.exit("\n".join(errors))
    for row in rows(ledger, manifests, args.official, args.summary):
        print(json.dumps(row, sort_keys=True, ensure_ascii=False))


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, KeyError, subprocess.SubprocessError, BadZipFile) as error:
        sys.exit(f"coverage: {error}")
