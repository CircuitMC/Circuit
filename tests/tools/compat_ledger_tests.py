#!/usr/bin/env python3
"""Checks that tools/compat_ledger.py accepts the committed ledger inputs and
rejects inputs with the defects its validation exists to catch."""
import copy
import json
import os
import shutil
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "tools"))
import compat_ledger  # noqa: E402
import compat_sources  # noqa: E402
import official_inventory  # noqa: E402
import vanilla_coverage as coverage  # noqa: E402


def setUpModule():
    """The suite builds the ledger about seventy times. The committed inputs,
    the trace fixtures and the server sources do not change during a run, so
    each is read once."""
    global INPUTS
    INPUTS = compat_ledger.read_inputs()
    read_traces, read_packets = compat_ledger.trace_cases, compat_ledger.referenced_packets
    read = {}

    def trace_cases(bundles):
        key = tuple(bundles)
        if key not in read:
            read[key] = read_traces(bundles)
        cases, blocks = read[key]
        return copy.deepcopy(cases), blocks

    def referenced_packets(directory=None):
        if directory is not None:
            return read_packets(directory)
        if None not in read:
            read[None] = read_packets()
        return set(read[None])
    compat_ledger.trace_cases, compat_ledger.referenced_packets = trace_cases, referenced_packets
    unittest.addModuleCleanup(setattr, compat_ledger, "trace_cases", read_traces)
    unittest.addModuleCleanup(setattr, compat_ledger, "referenced_packets", read_packets)


class Coverage(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.ledger, cls.manifests, errors = compat_ledger.produce(INPUTS)
        if errors:
            raise ValueError(errors)

    def test_groups_and_profiles(self):
        self.assertEqual(coverage.validate(self.ledger, self.manifests), [])
        profiles = set()
        ids = set()
        for row in coverage.rows(self.ledger, self.manifests):
            key = (row["bundle"], row["profile"], row["id"])
            self.assertNotIn(key, ids)
            ids.add(key)
            if row["kind"] == "profile":
                profiles.add(key[:2])
                continue
            self.assertTrue(row["owner"] and row["packages"] and row["source"] and row["tests"])
            self.assertNotIn(compat_ledger.HOLDING, row["packages"])
            if row["kind"] == "case":
                if row["profile"] != "default":
                    if row["category"] == "official_trace":
                        self.assertTrue(row["id"].endswith("@" + row["profile"]))
                    else:
                        self.assertTrue(row["id"].startswith(f"case/observation/profiles/{row['profile']}/"))
                    self.assertTrue(row["features"])
                continue
            if row["profile"] != "default":
                if row["kind"] == "mechanic" and row["impl"] != "unknown":
                    self.assertEqual((row["impl"], row["evidence"]), ("partial", "compared"))
                    self.assertTrue(row["gap"])
                else:
                    self.assertEqual((row["impl"], row["evidence"], row["cases"]), ("unknown", "none", []))
        self.assertEqual(profiles, {(b, p) for b in self.ledger["versions"] for p in coverage.PROFILES})

    def test_wrong_pack_order_duplicate_missing_flag(self):
        for damage in (lambda p: p[1]["packs"].reverse(), lambda p: p.append(p[1]),
                       lambda p: p.pop(), lambda p: p[1]["feature_flags"].pop()):
            manifests = copy.deepcopy(self.manifests)
            damage(next(iter(manifests.values()))["profiles"])
            self.assertTrue(coverage.validate(self.ledger, manifests))

    def test_profile_observations_and_links(self):
        for bundle, manifest in self.manifests.items():
            anvil = "V34.anvil_" + manifest["release"].replace(".", "_")
            for profile in manifest["profiles"]:
                name = profile["id"]
                packs = ["vanilla"] if name == "default" else ["vanilla", name]
                self.assertEqual(profile["packs"], packs)
                flags = [f"minecraft:{p}" for p in packs]
                if name == "redstone_experiments":
                    flags.reverse()
                self.assertEqual(profile["feature_flags"], flags)
                self.assertEqual(profile["status"], "partial")
                expected = {"selection": {"V04.known_packs", "V04.experimental_profiles", "V33.configuration"},
                            "synchronization": {"V04.registry_sync", "V04.tags"}}
                if name != "default":
                    expected["metadata"] = {"V04.pack_stack", "V34.internal_world_directory", anvil}
                prefix = f"observation/profiles/{name}/"
                observed = {r["id"].removeprefix("case/"): r
                            for r in coverage.observations(self.ledger, bundle, manifest, name)
                            if r["id"].startswith("case/observation/profiles/")}
                self.assertEqual(set(observed), {prefix + scope for scope in expected})
                for scope, ids in expected.items():
                    case = observed[prefix + scope]
                    self.assertEqual(case["status"], "passing")
                    self.assertEqual(case["category"], "round_trip" if scope == "metadata" else "black_box")
                    self.assertEqual(case["features"], sorted(ids))
                if name != "default":
                    rows = {r["id"]: r for r in coverage.features(self.ledger, bundle, name)
                            if any(c.startswith("observation/profiles/") for c in r["cases"])}
                    self.assertEqual(set(rows), set().union(*expected.values()))
                    for scope, ids in expected.items():
                        for fid in ids:
                            self.assertEqual(rows[fid]["cases"], [prefix + scope])

    def test_machine_cases_only_support_the_selected_experiment(self):
        for bundle, manifest in self.manifests.items():
            for profile, target in compat_ledger.EXPERIMENT_TARGETS.items():
                machines = [r for r in coverage.observations(self.ledger, bundle, manifest, profile)
                            if r["category"] == "official_trace"]
                self.assertTrue(machines)
                for row in machines:
                    self.assertEqual(row["features"], [target])
                    self.assertIn("-" + profile + "/", row["location"])
            for row in coverage.features(self.ledger, bundle, "default"):
                self.assertFalse(any("@" in c for c in row["cases"]))

    def test_cases_follow_the_resources_the_test_uses(self):
        for b in self.manifests:
            rows = {r["id"]: r for r in coverage.features(self.ledger, b, "default")}
            self.assertIn("collision/fuel", rows["item/minecraft:oak_boat"]["cases"])
            self.assertNotIn("collision/fuel", rows["item/minecraft:stone"]["cases"])
            self.assertIn("data/item_attributes", rows["item/minecraft:chainmail_boots"]["cases"])
            self.assertIn("data/block_drops", rows["block/minecraft:dirt"]["cases"])
            self.assertIn("data/block_drops", rows["block/minecraft:oak_leaves"]["cases"])
            gaps = INPUTS["recordings"][b]["gaps"]["random_drops"]
            self.assertEqual("data/block_drops" in rows["block/minecraft:glowstone"]["cases"],
                             "minecraft:glowstone - -" not in gaps)
            for fid in ("biome/minecraft:the_void", "biome/minecraft:plains", "block/minecraft:potted_cactus",
                        "block/minecraft:command_block", "item/minecraft:bow", "packet/login/clientbound/cookie_request"):
                self.assertEqual(rows[fid]["impl"], "partial", fid)
            for name in ("entity/minecraft:villager", "V28.villagers"):
                links = rows[name]["cases"]
                self.assertIn("observation/village_gifts", links)
                failed = any(c["status"] == "failing" and b in c["versions"] and c["id"] in links
                             for c in self.ledger["cases"])
                self.assertEqual(rows[name]["evidence"], "mismatch" if failed else "compared", name)
            walkers = [c["results"] for c in self.ledger["cases"]
                       if c["id"].startswith("recording/navigation/") and c["id"].count("/") == 3 and b in c["versions"]]
            for key in ("matched", "different"):
                self.assertEqual(sum(row.get(key, 0) for row in walkers),
                                 self.ledger["observations"][b]["navigation"][key])
            components = self.ledger["inventories"][b]["data_component"]["names"]
            self.assertIn("custom_name", components)
            self.assertEqual("sheep/color" in components, self.manifests[b]["protocol"] == 772)

    def test_comparison_totals_reconcile_with_the_feature_rows(self):
        summaries = list(coverage.rows(self.ledger, self.manifests, summary=True))
        self.assertEqual(len(summaries), len(self.manifests))
        for summary in summaries:
            b = summary["bundle"]
            rows = {r["id"]: r for r in coverage.features(self.ledger, b, "default")
                    if r["kind"] not in ("interaction", "inventory") and r["impl"] != "not_applicable"}
            counts = summary["totals"]["all"]
            self.assertEqual(len(rows), counts["applicable"])
            self.assertEqual(counts["with_code"], counts["implemented"] + counts["partial"])
            self.assertEqual(len(rows), counts["with_code"] + counts["missing"] + counts["data_only"])
            for evidence, key in (("compared", "compared"), ("external", "external"), ("mismatch", "known_difference")):
                self.assertGreater(counts[key], 0)
                self.assertEqual(sum(r["evidence"] == evidence for r in rows.values()), counts[key])
            self.assertEqual(rows["V28.poi"]["evidence"], "compared")
            for name in ("V26.navigation",
                         "V31.grammar", "command/minecraft:loot", "command/minecraft:summon"):
                self.assertEqual(rows[name]["evidence"], "mismatch", name)
            self.assertFalse(INPUTS["recordings"][b]["gaps"]["acacia"])
            for name in ("V13.trees", "V13.bone_meal"):
                self.assertIn("growth/tree_acacia", rows[name]["cases"])
                self.assertEqual(rows[name]["evidence"], "compared", name)
            self.assertEqual(rows["V25.loot"]["evidence"], "compared")
            self.assertEqual(rows["V28.trading"]["evidence"], "compared")
            self.assertEqual(rows["V23.melee_combat"]["evidence"], "external")
            self.assertEqual(rows["V29.ender_dragon"]["evidence"], "none")
            self.assertEqual(rows["V33.handshake_status_login"]["impl"], "partial")
            self.assertEqual(rows["V08.noise_terrain"]["impl"], "partial")
            observed = summary["observations"]
            self.assertEqual(observed["entity_names"], summary["totals"]["entity"]["with_code"])
            for group in ("navigation", "commands"):
                self.assertEqual(observed[group]["different"], INPUTS["differences"][b][group]["count"])
            self.assertEqual(observed["village_differences"], INPUTS["differences"][b].get("villages", {"count": 0})["count"])
            drops = observed["block_drops"]
            self.assertEqual(drops["reachable"], INPUTS["differences"][b].get("random_drops", {"count": 0})["count"])
            self.assertEqual(drops["deterministic"] + drops["reachable"], 23)

    def test_profile_order_and_status_per_version(self):
        for bundle in self.manifests:
            manifests = copy.deepcopy(self.manifests)
            manifests[bundle]["release"] = "1.21.5"
            self.assertTrue(coverage.validate(self.ledger, manifests))
            for field, value in (("packs", ["redstone_experiments", "vanilla"]),
                                 ("feature_flags", ["minecraft:vanilla", "minecraft:redstone_experiments"]),
                                 ("status", "implemented")):
                manifests = copy.deepcopy(self.manifests)
                redstone = next(p for p in manifests[bundle]["profiles"] if p["id"] == "redstone_experiments")
                redstone[field] = value
                self.assertTrue(coverage.validate(self.ledger, manifests))

    def test_profile_provenance(self):
        name = "observation/profiles/trade_rebalance/selection"
        cases = self.ledger["cases"]
        case = next(c for c in cases if c["id"] == name)
        others = [c for c in cases if c["id"] != name]
        for damage in (dict(profile="default"), dict(profile="minecart_improvements"), dict(kind="round_trip"),
                       dict(versions=["java-1.21.8"]), dict(status="planned"), dict(location="tests/anvil/experiment_cases.cpp")):
            ledger = dict(self.ledger, cases=others + [{**case, **damage}])
            self.assertTrue(coverage.validate(ledger, self.manifests))
        for changed in (others, cases + [case]):
            self.assertTrue(coverage.validate(dict(self.ledger, cases=changed), self.manifests))

    def test_independent_performance_obligations(self):
        first = self.ledger["versions"][0]
        rows = {r["id"]: r for r in coverage.features(self.ledger, first, "default")}
        self.assertEqual(rows["V36.performance"]["group"], "B1")
        self.assertEqual(rows["V36.island_performance"]["group"], "phase4")
        self.assertEqual(rows["V36.worker_performance"]["group"], "phase5")
        self.assertEqual(rows["V36.endurance"]["group"], "A6")
        self.assertFalse({"ISL1", "WL1"} & set(rows["V36.performance"]["packages"]))

    def test_trace_locations_are_version_specific(self):
        for b, m in self.manifests.items():
            cases = {c["id"]: c for c in coverage.observations(self.ledger, b, m)}
            boat = cases["case/trace/boat_motion"]
            directory = "reference_traces" if boat["status"] == "passing" else "open_traces"
            self.assertEqual(boat["location"], m["circuit_schemas"][directory] + "/boat_motion.ctrace")
            self.assertEqual(len(boat["sha256"]), 64)
            self.assertIn("V21.boats", boat["features"])

    def test_pack_contributors_are_profile_specific(self):
        path = "data/minecraft/tags/item/synthetic.json"
        observed = ({}, {"vanilla": {path: "a"}, "trade_rebalance": {path: "b"}, "redstone_experiments": {}})
        for profile in ("default", "redstone_experiments", "trade_rebalance"):
            row, = coverage.resources(observed, profile)
            self.assertEqual(row["sources"], {"vanilla": "a", "trade_rebalance": "b"}
                             if profile == "trade_rebalance" else {"vanilla": "a"})

    def test_official_artifacts_required(self):
        manifest = self.manifests["java-1.21.4"]
        variable = "CIRCUIT_VANILLA_JAR_1_21_4"
        with mock.patch.dict(os.environ, {variable: ""}):
            with self.assertRaisesRegex(ValueError, "required"):
                official_inventory.collect(manifest)
        with mock.patch.dict(os.environ, {variable: __file__}):
            with self.assertRaisesRegex(ValueError, "does not match"):
                official_inventory.collect(manifest)

    def test_command_tree_supplement_and_drift(self):
        command = next(f for f in self.ledger["features"] if f["id"] == "command/minecraft:rotate")
        self.assertNotEqual(command["versions"]["java-1.21.4"]["impl"], "not_applicable")
        names = {"command": [], **{"registry/" + name: [] for name in
                 ("block", "item", "entity_type", "mob_effect", "particle_type", "attribute")}}
        names["registry/item"].append("air")
        with self.assertRaisesRegex(ValueError, "rotate"):
            coverage.reconcile(self.ledger, "java-1.21.4", names)
        self.assertEqual(list(official_inventory.command_paths({"children": {"rotate": {
            "type": "literal", "children": {"target": {"type": "argument"}}}}})), ["rotate", "rotate <target>"])


class Mutations(unittest.TestCase):
    """Tests that change a copy of the committed inputs in memory."""

    def errors_for(self, mutate):
        inputs = copy.deepcopy(INPUTS)
        mutate(inputs)
        _, _, errors = compat_ledger.produce(inputs)
        return errors

    def assert_rejected(self, mutate, fragment):
        errors = self.errors_for(mutate)
        self.assertTrue(any(fragment in e for e in errors), f"expected an error containing {fragment!r}, got {errors[:5]}")

    def mechanic(self, inputs, family, mechanic):
        fam = next(f for f in inputs["families"]["families"] if f["id"] == family)
        return next(m for m in fam["mechanics"] if m["id"] == mechanic)

    def package(self, inputs, pid):
        return next(p for p in inputs["packages"]["packages"] if p["id"] == pid)


class LedgerValidation(Mutations):
    def test_committed_inputs_are_valid(self):
        self.assertEqual(self.errors_for(lambda i: None), [])

    def test_review_is_independent_of_the_recordings(self):
        for bundle, rows in INPUTS["recordings"].items():
            for group in ("navigation", "villages", "commands", "stores", "random_drops", "traces", "acacia",
                          "declarations", "suggestions", "admission"):
                with self.subTest(bundle=bundle, group=group):
                    def close(i):
                        gaps = i["recordings"][bundle]["gaps"][group]
                        # A group without a gap must not gain one unseen either.
                        gaps.pop() if gaps else gaps.append("a new difference")
                    self.assert_rejected(close, f"{bundle}/{group}: known differences changed")

    def test_new_case_difference_needs_review(self):
        for bundle in INPUTS["recordings"]:
            def introduce(i):
                i["cases"]["cases"].append(dict(id="test/failure", kind="black_box", status="failing",
                                                versions=[bundle], location="test", description="test"))
            self.assert_rejected(introduce, f"{bundle}/cases: known differences changed")

    def test_swapping_two_gaps_is_not_invisible(self):
        def replace(i):
            i["recordings"]["java-1.21.8"]["gaps"]["navigation"][0] = "a different observation"
        self.assert_rejected(replace, "java-1.21.8/navigation: known differences changed")

    def test_command_markers_have_distinct_meanings(self):
        for rows in INPUTS["recordings"].values():
            self.assertTrue(all("echo-" not in line for line in rows["gaps"]["commands"]))
            self.assertTrue(any("%-op" in line for line in rows["gaps"]["commands"]))
            self.assertEqual(sum(row.get("different", 0) for row in rows["roots"].values()),
                             rows["commands"]["different"])
            self.assertNotIn("op2", rows["roots"])
            self.assertTrue(rows["commands"]["uncompared"])
            self.assertTrue(rows["commands"]["masked"])
            self.assertTrue(rows["navigation"]["unstable"])

    def test_every_enumerated_name_has_a_feature(self):
        ledger, _, _ = compat_ledger.produce(copy.deepcopy(INPUTS))
        ids = {f["id"] for f in ledger["features"]}
        for bundle, inv in INPUTS["inventories"].items():
            for name in inv["kinds"]["block"]["names"]:
                self.assertIn(f"block/minecraft:{name}", ids)

    def test_version_only_names_are_not_applicable_elsewhere(self):
        inputs = copy.deepcopy(INPUTS)
        ledger, _, _ = compat_ledger.produce(inputs)
        command = next(f for f in ledger["features"] if f["id"] == "command/minecraft:test")
        self.assertEqual(command["versions"]["java-1.21.8"]["impl"], "partial")
        # Exclude the root in the negative control only.
        inputs["recordings"]["java-1.21.8"]["declared"].remove("test")
        ledger, _, _ = compat_ledger.build(inputs)
        command = next(f for f in ledger["features"] if f["id"] == "command/minecraft:test")
        self.assertEqual(command["versions"]["java-1.21.4"]["impl"], "not_applicable")
        self.assertEqual(command["versions"]["java-1.21.8"]["impl"], "missing")

    def test_client_appearances_follow_the_protocol(self):
        ledger, _, errors = compat_ledger.produce(INPUTS)
        self.assertEqual(errors, [])
        entities = {f["name"]: f["versions"] for f in ledger["features"] if f["kind"] == "entity"}
        old, new = ledger["versions"]
        self.assertEqual(entities["happy_ghast"][old]["impl"], "not_applicable")
        self.assertEqual(entities["happy_ghast"][new]["impl"], "partial")
        self.assertEqual(entities["potion"][old]["entity_kind"], "splash")
        self.assertEqual(entities["lingering_potion"][new]["entity_kind"], "splash")
        self.assertEqual(entities["potion"][new]["impl"], "not_applicable")
        for bundle in (old, new):
            self.assertEqual(entities["tnt"][bundle]["entity_kind"], "primed_tnt")
            self.assertEqual(entities["bamboo_chest_raft"][bundle]["entity_kind"], "boat")
            self.assertEqual(entities["hopper_minecart"][bundle]["entity_kind"], "minecart")
            self.assertEqual(entities["spectral_arrow"][bundle]["entity_kind"], "arrow")
            self.assertIsNone(entities["player"][bundle]["entity_kind"])
            self.assertIsNone(entities["leash_knot"][bundle]["entity_kind"])

    def test_missing_client_appearance(self):
        root = compat_sources.Path(compat_ledger.ROOT)
        descriptors = compat_sources.entity_descriptors(root)
        descriptors["cow"] = ["no_such_type"]
        for bundle, manifest in INPUTS["manifests"].items():
            with self.assertRaisesRegex(ValueError, "cow.*client appearance"):
                compat_sources.appearances(root, manifest["protocol"], descriptors,
                                           INPUTS["inventories"][bundle]["kinds"]["entity"]["names"])

    def test_profile_observation_isolation(self):
        case = "observation/profiles/redstone_experiments/selection"
        self.assert_rejected(lambda i: self.mechanic(i, "V04", "known_packs")["cases"].append(case),
                             "wrong default profile evidence")
        self.assert_rejected(lambda i: self.mechanic(i, "V04", "known_packs")["profile_cases"].update(
            trade_rebalance=case), "wrong profile cases")
        self.assert_rejected(lambda i: self.mechanic(i, "V35", "experiment_redstone").update(
            profile_cases={"redstone_experiments": case}), "wrong profile cases")
        self.assert_rejected(lambda i: self.mechanic(i, "V04", "registry_sync").pop("profile_cases"),
                             "wrong profile cases")

    def test_profile_anvil_release(self):
        def change(i):
            m = self.mechanic(i, "V34", "anvil_1_21_4")
            m["impl"]["java-1.21.8"] = "partial"
        self.assert_rejected(change, "wrong profile storage version")

    def test_duplicate_case(self):
        self.assert_rejected(lambda i: i["cases"]["cases"].append(copy.deepcopy(i["cases"]["cases"][0])), "defined twice")

    def test_dangling_case(self):
        self.assert_rejected(lambda i: self.mechanic(i, "V17", "tnt_block").setdefault("cases", []).append("trace/no_such_trace"),
                             "dangling case")

    def test_dangling_planned_case(self):
        self.assert_rejected(lambda i: self.mechanic(i, "V17", "tnt_block")["cases_planned"].append("TNT-99"), "dangling planned case")

    def test_not_applicable_needs_a_reason(self):
        self.assert_rejected(lambda i: self.mechanic(i, "V28", "poi").update(impl="not_applicable"), "needs a reason")

    def test_compared_evidence_needs_a_case(self):
        self.assert_rejected(lambda i: self.mechanic(i, "V28", "poi").update(impl="partial", evidence="compared", cases=[]), "needs a case")

    def test_compared_evidence_needs_a_passing_case(self):
        def failing_observation(i):
            # This negative control must still fail after all open traces pass.
            i["cases"]["cases"].append(dict(id="test/failure", kind="black_box", status="failing",
                                            versions=i["families"]["versions"], location="test", description="test"))
            self.mechanic(i, "V21", "boats").update(cases=["test/failure"])
        self.assert_rejected(failing_observation, "needs a passing case")

    def test_mismatch_needs_a_failing_case(self):
        self.assert_rejected(lambda i: self.mechanic(i, "V14", "dust").update(evidence="mismatch"), "needs a failing case")

    def test_compared_evidence_needs_an_implementation(self):
        def mutate(i):
            m = self.mechanic(i, "V17", "other_explosions")
            m.update(impl="missing", evidence="compared", cases=["trace/vertical_slice"])
        self.assert_rejected(mutate, "compared evidence needs an implementation")

    def test_mechanic_source_removed(self):
        self.assert_rejected(lambda i: self.mechanic(i, "V08", "noise_terrain")["sources"].append(
            "src/removed.cpp"), "V08.noise_terrain: missing source")

    def test_missing_comparison_in_an_existing_file(self):
        def remove(i):
            case = next(c for c in i["cases"]["cases"] if c["id"] == "terrain/frozen_columns")
            case["checks"][0] = "a check that no longer runs"
        self.assert_rejected(remove, "terrain/frozen_columns: missing named comparison")

    def test_unknown_states(self):
        self.assert_rejected(lambda i: self.mechanic(i, "V17", "tnt_block").update(impl="done"), "implementation state")

    def test_duplicate_feature(self):
        def mutate(i):
            fam = next(f for f in i["families"]["families"] if f["id"] == "V17")
            fam["mechanics"].append(copy.deepcopy(fam["mechanics"][0]))
        self.assert_rejected(mutate, "duplicate feature")

    def test_missing_family(self):
        self.assert_rejected(lambda i: i["families"]["families"].pop(), "V01-V36")

    def test_override_of_an_unknown_resource(self):
        self.assert_rejected(lambda i: i["resources"]["overrides"]["block"].update({"no_such_block": {"impl": "partial"}}),
                             "not in any inventory")

    def test_resource_milestone_within_its_family(self):
        # V14 lists C4 and C5: the components handed to C5 carry that label, others the family's first.
        ledger, _, _ = compat_ledger.produce(copy.deepcopy(INPUTS))
        by_id = {f["id"]: f for f in ledger["features"]}
        self.assertEqual(by_id["block/minecraft:bell"]["milestone"], "C5")
        self.assertEqual(by_id["block/minecraft:lever"]["milestone"], "C4")
        self.assert_rejected(lambda i: i["resources"]["overrides"]["block"]["bell"].update(milestone="C9"),
                             "block/minecraft:bell: milestone C9 is not one of family V14")

    def test_manifest_disagreeing_with_the_bundle(self):
        self.assert_rejected(lambda i: i["manifests"]["java-1.21.4"].update(protocol=770), "differs from src/contracts/version.cpp")

    def test_pack_formats_disagreeing_with_the_bundle(self):
        self.assert_rejected(lambda i: i["manifests"]["java-1.21.8"]["pack_formats"].update(data=80), "pack formats differ")

    def test_server_jar_disagreeing_with_the_bundle(self):
        def mutate(i):
            for r in i["manifests"]["java-1.21.4"]["reference_artifacts"]:
                if r["kind"] == "server":
                    r["sha1"] = "0" * 40
        self.assert_rejected(mutate, "server jar SHA-1 differs")

    def test_unclassified_resource(self):
        def mutate(i):
            i["families"]["classification"]["entity"] = [r for r in i["families"]["classification"]["entity"] if r[1] != ".*"]
        self.assert_rejected(mutate, "no classification rule matches")


class WorkPackages(Mutations):
    """Work packages and the mechanics that name them."""

    def test_every_open_mechanic_names_a_package(self):
        ledger, _, errors = compat_ledger.produce(copy.deepcopy(INPUTS))
        self.assertEqual(errors, [])
        known = {p["id"] for p in ledger["packages"]}
        for f in ledger["features"]:
            if f["kind"] == "mechanic":
                self.assertEqual(bool(f.get("packages")), compat_ledger.is_open(f), f["id"])
                self.assertLessEqual(set(f.get("packages", [])), known)

    def test_open_mechanic_without_a_package(self):
        self.assert_rejected(lambda i: self.mechanic(i, "V17", "tnt_block").pop("packages"),
                             "V17.tnt_block: not implemented and names no package")

    def test_open_mechanic_with_an_empty_package_list(self):
        self.assert_rejected(lambda i: self.mechanic(i, "V17", "tnt_block").update(packages=[]), "names no package")

    def test_unknown_package(self):
        self.assert_rejected(lambda i: self.mechanic(i, "V17", "tnt_block")["packages"].append("ZZ9"),
                             "V17.tnt_block: unknown package ZZ9")

    def test_package_named_twice(self):
        self.assert_rejected(lambda i: self.mechanic(i, "V17", "explosions").update(packages=["EF5", "EF5"]), "without repeats")

    def test_closed_package_with_an_open_mechanic(self):
        self.assert_rejected(lambda i: self.package(i, "EF5").update(state="closed"), "package EF5: closed, but V")

    def test_closed_package_before_its_hard_prerequisites(self):
        # PL8 is a gate that no mechanic names; it still waits for PL1 to PL6.
        self.assert_rejected(lambda i: self.package(i, "PL8").update(state="closed"),
                             "package PL8: closed, but its hard prerequisite PL1 is not")
        self.assert_rejected(lambda i: [self.package(i, q).update(state="closed") for q in ("PL8", "PL1", "PL2", "PL3", "PL4", "PL5")],
                             "package PL8: closed, but its hard prerequisite PL6 is not")

    def test_closing_a_package_after_its_last_mechanic(self):
        # EF1 has no prerequisite, and EF2 waits for it only for evidence.
        def mutate(i):
            for family in i["families"]["families"]:
                for m in family["mechanics"]:
                    if "EF1" in m.get("packages", []):
                        m["packages"] = [q for q in m["packages"] if q != "EF1"] or ["EF2"]
            self.package(i, "EF1").update(state="closed")
        self.assertEqual(self.errors_for(mutate), [])

    def test_the_holding_entry_takes_no_new_mechanic(self):
        holding = compat_ledger.HOLDING
        listed = self.package(INPUTS, holding)["mechanics"]
        self.assertEqual(listed, [])
        self.assert_rejected(lambda i: self.mechanic(i, "V17", "explosions").update(packages=[holding]),
                             f"package {holding}: takes no mechanic besides those it lists, but V17.explosions names it")
        self.assert_rejected(lambda i: self.package(i, holding).pop("mechanics"),
                             f"package {holding}: needs the list of the mechanics it holds")
        self.assert_rejected(lambda i: self.package(i, holding)["mechanics"].append("V17.no_such_mechanic"),
                             f"package {holding}: lists V17.no_such_mechanic, which is not a mechanic")
        self.assert_rejected(lambda i: self.package(i, holding)["mechanics"].extend(["V17.tnt_block"] * 2),
                             f"package {holding}: mechanics must be a list of mechanic ids without repeats")
        # A holding list can outlive a reassignment.
        self.assertEqual(self.errors_for(lambda i: self.package(i, holding)["mechanics"].append("V17.tnt_block")), [])

    def test_malformed_packages(self):
        self.assert_rejected(lambda i: i["packages"]["packages"].append("EF1"), "packages.json: packages must be a list of objects")
        self.assert_rejected(lambda i: i["packages"].update(packages={}), "packages.json: packages must be a list of objects")
        self.assert_rejected(lambda i: self.package(i, "EF2")["hard"].append(["EF1"]),
                             "package EF2: hard prerequisite ['EF1'] is not a package")
        self.assert_rejected(lambda i: self.package(i, "EF2")["evidence"].append(7),
                             "package EF2: evidence prerequisite 7 is not a package")
        self.assert_rejected(lambda i: self.mechanic(i, "V17", "explosions").update(packages=[["EF5"]]),
                             "V17.explosions: packages must be a list of package ids without repeats")
        self.assert_rejected(lambda i: self.mechanic(i, "V17", "explosions").update(packages="EF5"),
                             "V17.explosions: packages must be a list of package ids without repeats")

    def test_implemented_mechanic_naming_a_package(self):
        self.assert_rejected(lambda i: self.mechanic(i, "V01", "version_manifests").update(packages=["CI4"]),
                             "V01.version_manifests: names a package but is not open")

    def test_a_mechanic_is_open_per_version(self):
        ledger, _, _ = compat_ledger.produce(copy.deepcopy(INPUTS))
        anvil = next(f for f in ledger["features"] if f["id"] == "V34.anvil_1_21_4")
        self.assertTrue(compat_ledger.is_open(anvil, "java-1.21.4"))
        self.assertFalse(compat_ledger.is_open(anvil, "java-1.21.8"))
        self.assertTrue(compat_ledger.is_open(anvil))

    def test_package_defined_twice(self):
        self.assert_rejected(lambda i: i["packages"]["packages"].append(copy.deepcopy(self.package(i, "EF1"))),
                             "package EF1: defined twice")

    def test_bad_package_fields(self):
        self.assert_rejected(lambda i: self.package(i, "EF1").update(id="ef1"), "package ef1: bad id")
        self.assert_rejected(lambda i: self.package(i, "EF1").update(size="XXL"), "package EF1: size XXL")
        self.assert_rejected(lambda i: self.package(i, "EF1").update(state="done"), "package EF1: state done")
        self.assert_rejected(lambda i: self.package(i, "EF1").update(title=""), "package EF1: needs a title")
        self.assert_rejected(lambda i: self.package(i, "EF1").pop("hard"), "package EF1: needs a list of hard prerequisites")
        self.assert_rejected(lambda i: self.package(i, "EF1").update(owner="nobody"), "package EF1: unknown key owner")

    def test_unknown_prerequisite(self):
        self.assert_rejected(lambda i: self.package(i, "EF2")["evidence"].append("ZZ9"),
                             "package EF2: evidence prerequisite ZZ9 is not a package")
        self.assert_rejected(lambda i: self.package(i, "EF2")["hard"].append("EF2"),
                             "package EF2: hard prerequisite EF2 is the package itself")

    def test_hard_prerequisite_cycle(self):
        # EF9 needs EF2 already; EF2 needing MB1, which needs EF9, closes a cycle.
        self.assert_rejected(lambda i: self.package(i, "EF2")["hard"].append("MB1"), "hard prerequisites form a cycle")

    def test_unknown_keys(self):
        self.assert_rejected(lambda i: self.mechanic(i, "V17", "tnt_block").update(package="EF5"), "V17.tnt_block: unknown key package")
        self.assert_rejected(lambda i: i["resources"]["overrides"]["block"]["tnt"].update(packages=["EF5"]),
                             "block/minecraft:tnt: unknown key packages")
        self.assert_rejected(lambda i: i["cases"]["cases"][0].update(script="x.js"), "unknown key script")

    def test_package_table(self):
        inputs = copy.deepcopy(INPUTS)
        ledger, manifests, _ = compat_ledger.produce(inputs)
        text = compat_ledger.packages_summary(ledger, manifests)
        for p in ledger["packages"]:
            self.assertIn(f"| {p['id']} {p['title']} |", text)
        named = [f for f in ledger["features"] if "CI3" in f.get("packages", [])]
        counts = " | ".join(str(sum(1 for f in named if compat_ledger.is_open(f, b))) for b in ledger["versions"])
        row = next(line for line in text.splitlines() if line.startswith("| CI3 "))
        self.assertTrue(row.endswith(f"| {counts} |"), row)
        self.assertIn("| `V34.anvil_1_21_4` Anvil import and export of DataVersion 4189 | C11 | partial | not_applicable |", text)
        # A mechanic moved to another package moves in the table.
        self.mechanic(inputs, "V34", "anvil_1_21_4").update(packages=["CI4"])
        ledger, manifests, errors = compat_ledger.produce(inputs)
        self.assertEqual(errors, [])
        moved = compat_ledger.packages_summary(ledger, manifests)
        section = moved[moved.index("### CI3 "):moved.index("### CI4 ")]
        self.assertNotIn("V34.anvil_1_21_4", section)

    def test_generation_is_repeatable(self):
        first = compat_ledger.produce(copy.deepcopy(INPUTS))
        second = compat_ledger.produce(copy.deepcopy(INPUTS))
        self.assertEqual(compat_ledger.ledger_text(first[0]), compat_ledger.ledger_text(second[0]))
        self.assertEqual(compat_ledger.packages_summary(first[0], first[1]), compat_ledger.packages_summary(second[0], second[1]))


class ReferencedPackets(unittest.TestCase):
    def test_lookups_are_found_in_subdirectories(self):
        with tempfile.TemporaryDirectory(prefix="compat-ledger-tests-") as tmp:
            os.makedirs(os.path.join(tmp, "net", "play"))
            with open(os.path.join(tmp, "top.cpp"), "w", encoding="utf-8") as f:
                f.write('auto a = cb(State::play, "keep_alive");\n')
            with open(os.path.join(tmp, "net", "play", "deep.cpp"), "w", encoding="utf-8") as f:
                f.write('auto b = sb(State::play, "chat");\nauto c = clientbound(State::login, "hello");\n')
            with open(os.path.join(tmp, "net", "notes.txt"), "w", encoding="utf-8") as f:
                f.write('cb(State::play, "ignored")\n')
            self.assertEqual(compat_ledger.referenced_packets(tmp),
                             {"play/clientbound/keep_alive", "play/serverbound/chat", "login/clientbound/hello"})

    def test_the_server_sources_reference_packets(self):
        self.assertIn("play/clientbound/keep_alive", compat_ledger.referenced_packets())

    def test_names_compared_after_their_lookup_are_found(self):
        with tempfile.TemporaryDirectory(prefix="compat-ledger-tests-") as tmp:
            with open(os.path.join(tmp, "login.cpp"), "w", encoding="utf-8") as f:
                f.write('const auto packet = wire.ids().name(State::login, protocol::Bound::serverbound, view->id);\n'
                        'if (*packet == "key") return;\n'
                        'const auto known = wire_.ids().name(State::configuration, protocol::Bound::serverbound, id);\n'
                        'if (name == "pong") return;\n')
            self.assertEqual(compat_ledger.referenced_packets(tmp),
                             {"login/serverbound/key", "configuration/serverbound/pong"})
        found = compat_ledger.referenced_packets()
        for name in ("play/serverbound/ping_request", "play/serverbound/lock_difficulty", "play/clientbound/debug_sample",
                     "play/clientbound/tag_query", "play/clientbound/add_experience_orb", "configuration/serverbound/keep_alive",
                     "login/serverbound/custom_query_answer"):
            self.assertIn(name, found)


class LedgerSources(unittest.TestCase):
    """The per-entry source files: what read_inputs() refuses and how it orders entries.
    The sources are copied once; a test's changes to the copy are undone after it."""

    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.mkdtemp(prefix="compat-ledger-tests-")
        cls.addClassCleanup(shutil.rmtree, cls.tmp)
        cls.compat = os.path.join(cls.tmp, "compatibility")
        os.mkdir(cls.compat)
        for name in sorted(os.listdir(compat_ledger.COMPAT)):
            source = os.path.join(compat_ledger.COMPAT, name)
            if name in ("inventory", "versions"):
                os.symlink(source, os.path.join(cls.compat, name))
            elif os.path.isdir(source):
                shutil.copytree(source, os.path.join(cls.compat, name))
            elif name != "ledger.json":
                shutil.copy(source, cls.compat)

    def setUp(self):
        self.before = {}   # path of a changed file -> its text before the test, None where it did not exist
        self.made = []     # directories the test created
        self.addCleanup(self.restore)

    def restore(self):
        for path, text in self.before.items():
            if text is None:
                if os.path.exists(path):
                    os.remove(path)
            else:
                with open(path, "w", encoding="utf-8") as f:
                    f.write(text)
        for path in reversed(self.made):
            os.rmdir(path)

    def touch(self, rel):
        """Notes a file's state before the test changes it; returns its path."""
        path = os.path.join(self.compat, rel)
        if path not in self.before:
            self.before[path] = compat_ledger.read_text(path) if os.path.exists(path) else None
        return path

    def write(self, rel, data):
        path = self.touch(rel)
        missing = []
        directory = os.path.dirname(path)
        while not os.path.isdir(directory):
            missing.append(directory)
            directory = os.path.dirname(directory)
        for directory in reversed(missing):
            os.mkdir(directory)
            self.made.append(directory)
        with open(path, "w", encoding="utf-8") as f:
            f.write(data if isinstance(data, str) else compat_ledger.canonical(data))

    def remove(self, rel):
        os.remove(self.touch(rel))

    def read(self, rel):
        with open(os.path.join(self.compat, rel), encoding="utf-8") as f:
            return json.load(f)

    def errors(self):
        try:
            inputs = compat_ledger.read_inputs(self.compat)
        except compat_ledger.Failure as e:
            return [str(e)]
        return compat_ledger.produce(inputs)[2]

    def assert_rejected(self, fragment):
        errors = self.errors()
        self.assertTrue(any(fragment in e for e in errors), f"expected an error containing {fragment!r}, got {errors[:5]}")

    def test_copied_sources_are_valid(self):
        self.assertEqual(self.errors(), [])

    def test_sources_join_into_the_documents(self):
        inputs = compat_ledger.read_inputs(self.compat)
        families = inputs["families"]["families"]
        self.assertEqual([f["id"] for f in families], [f"V{i:02d}" for i in range(1, 37)])
        self.assertEqual(families[13]["mechanics"][0]["id"], self.read("families/V14/_family.json")["mechanics"][0])
        self.assertEqual(inputs["resources"]["overrides"]["packet"]["play/serverbound/container_click"],
                         self.read("resources/packet/play/serverbound/container_click.json"))
        self.assertIn("client/windows", [c["id"] for c in inputs["cases"]["cases"]])
        self.assertEqual(sorted(inputs["families"]["classification"]), sorted(compat_ledger.NAMED_KINDS))

    def test_an_unlisted_mechanic_follows_the_listed_ones_by_id(self):
        listed = self.read("families/V17/_family.json")["mechanics"]
        mechanic = {"name": "A new mechanic", "milestone": "C3", "packages": ["EF2"], "impl": "missing", "evidence": "none"}
        self.write("families/V17/zz_new.json", mechanic)
        self.write("families/V17/aa_new.json", mechanic)
        inputs = compat_ledger.read_inputs(self.compat)
        ids = [m["id"] for m in next(f for f in inputs["families"]["families"] if f["id"] == "V17")["mechanics"]]
        self.assertEqual(ids, listed + ["aa_new", "zz_new"])
        ledger, _, errors = compat_ledger.produce(inputs)
        self.assertEqual(errors, [])
        self.assertIn("V17.zz_new", [f["id"] for f in ledger["features"]])

    def test_new_entries_need_no_other_file(self):
        self.write("cases/client/zz_new.json", {"kind": "planned", "versions": ["java-1.21.8"], "location": "none yet",
                                                "status": "planned", "description": "A new case"})
        self.write("resources/block/dirt.json", {"impl": "partial", "evidence": "none", "deviations": ["a gap"]})
        ledger, _, errors = compat_ledger.produce(compat_ledger.read_inputs(self.compat))
        self.assertEqual(errors, [])
        self.assertIn("client/zz_new", [c["id"] for c in ledger["cases"]])
        dirt = next(f for f in ledger["features"] if f["id"] == "block/minecraft:dirt")
        self.assertEqual(dirt["versions"]["java-1.21.8"]["impl"], "partial")

    def test_listed_mechanic_without_a_file(self):
        self.remove("families/V17/tnt_block.json")
        self.assert_rejected("mechanic tnt_block is listed but has no file")

    def test_mechanic_listed_twice(self):
        head = self.read("families/V17/_family.json")
        head["mechanics"].append(head["mechanics"][0])
        self.write("families/V17/_family.json", head)
        self.assert_rejected("is listed twice")

    def test_key_given_twice(self):
        # What a merge of two branches adding the same key on different lines leaves behind.
        self.write("families/V17/tnt_block.json", '{\n  "name": "a",\n  "milestone": "C3",\n  "impl": "missing",\n  "impl": "partial"\n}\n')
        self.assert_rejected("families/V17/tnt_block.json: key impl is given twice")

    def test_file_that_is_not_json(self):
        self.write("cases/client/windows.json", "<<<<<<< ours\n{}\n")
        self.assert_rejected("compatibility/cases/client/windows.json:")

    def test_entry_lacking_a_key(self):
        data = self.read("families/V17/tnt_block.json")
        del data["milestone"]
        self.write("families/V17/tnt_block.json", data)
        self.assert_rejected("compatibility/families/V17/tnt_block.json: lacks milestone")

    def test_case_lacking_a_key(self):
        data = self.read("cases/client/windows.json")
        del data["status"]
        self.write("cases/client/windows.json", data)
        self.assert_rejected("compatibility/cases/client/windows.json: lacks status")

    def test_file_not_in_canonical_form(self):
        data = self.read("cases/client/windows.json")
        self.write("cases/client/windows.json", json.dumps(data))
        self.assert_rejected("cases/client/windows.json: not in canonical form")

    def test_unexpected_file(self):
        self.write("resources/block/stone.json.orig", "{}\n")
        self.assert_rejected("resources/block/stone.json.orig: unexpected file")

    def test_badly_named_entry(self):
        self.write("families/V17/Bad-Name.json", {"name": "a", "milestone": "C3", "impl": "missing"})
        self.assert_rejected("families/V17/Bad-Name.json: unexpected file")

    def test_mechanic_in_a_subdirectory(self):
        self.write("families/V17/sub/thing.json", {"name": "a", "milestone": "C3", "impl": "missing"})
        self.assert_rejected("mechanics are files of the family's directory")

    def test_unknown_resource_kind(self):
        self.write("resources/gadget/_kind.json", {"defaults": {"impl": "missing"}, "classification": []})
        self.assert_rejected("its directories must be the kinds")

    def test_file_that_is_not_an_object(self):
        self.write("cases/client/windows.json", "[]\n")
        self.assert_rejected("compatibility/cases/client/windows.json: not an object")

    def test_only_the_known_underscore_files_are_skipped(self):
        # A mechanic, an override or a note under an underscore name would otherwise be ignored unread.
        mechanic = {"name": "A new mechanic", "milestone": "C3", "packages": ["EF2"], "impl": "missing", "evidence": "none"}
        for rel, data in (("families/V17/_new_mechanic.json", mechanic),
                          ("resources/block/_note.json", "not json"),
                          ("cases/_notes.json", "not json"),
                          ("cases/client/_index.json", {"schema": "x"}),
                          ("families/_stray.json", "x"),
                          ("resources/_stray.json", "x"),
                          ("resources/notes.txt", "x")):
            with self.subTest(rel):
                self.write(rel, data)
                self.assert_rejected(f"compatibility/{rel}: unexpected file")
                self.remove(rel)

    def test_unexpected_file_beside_the_directories(self):
        # The single files the directories replaced must not come back unread.
        self.write("cases.json", {"schema": "x", "cases": []})
        self.assert_rejected("compatibility/cases.json: unexpected file")

    def test_directory_without_its_own_file(self):
        self.remove("resources/block/_kind.json")
        self.assert_rejected("compatibility/resources/block/_kind.json:")

    def test_changes_are_undone(self):
        self.write("families/V17/sub/thing.json", "x")
        self.remove("families/V17/tnt_block.json")
        self.write("cases/client/windows.json", "x")
        self.restore()
        self.before.clear()
        self.made.clear()
        self.assertFalse(os.path.exists(os.path.join(self.compat, "families/V17/sub")))
        for rel in ("families/V17/tnt_block.json", "cases/client/windows.json"):
            self.assertEqual(compat_ledger.read_text(os.path.join(self.compat, rel)),
                             compat_ledger.read_text(os.path.join(compat_ledger.COMPAT, rel)))
        self.assertEqual(self.errors(), [])

    def test_case_file_defining_a_trace(self):
        self.write("cases/trace/vertical_slice.json", {"kind": "official_trace", "versions": ["java-1.21.8"], "location": "x",
                                                       "status": "passing", "description": "x"})
        self.assert_rejected("defined twice")


if __name__ == "__main__":
    unittest.main(verbosity=1)
