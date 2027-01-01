# Reading and maintaining the compatibility ledger

The [ledger](../docs/VANILLA_LEDGER.md) reports support for Java Edition 1.21.4 and 1.21.8. The [completion guide](../docs/VANILLA_COMPLETION.md) describes the target and the observations still needed. The report reads the current checkout. It does not run a server or certify that the test suite passed on a particular machine.

## Reproduce the report

Run these commands from the repository root. They use the Python standard library and the checked-in data.

```bash
python3 -B tools/compat_ledger.py check
python3 -B tools/vanilla_coverage.py --summary
python3 -B tools/vanilla_coverage.py
python3 -B tests/tools/compat_ledger_tests.py
```

The short report emits one JSON object per release. The full JSON Lines report has a row for each profile, feature, interaction and case. Select rows by `bundle`, `profile` and `id`. The default profile row includes `totals` and `observations`. An experiment has its own case links. An unverified feature there stays `unknown`. The owner, package, source and test directories identify who maintains an area. Individual `sources` name the implementation and test files reviewed for a mechanic.

In [ledger.json](ledger.json), look up a feature by ID, for instance `V26.navigation`, `entity/minecraft:cow` or `packet/play/serverbound/container_click`. Follow the cases for one release. The case gives a location, scope, status and evidence basis. In the JSON Lines report each case ID has a `case/` prefix and lists its linked features. Trace rows include the exact release path and file digest.

### Counting features

- `totals` separates `mechanic`, `resources`, each kind of resource and `all`. `applicable` equals `implemented` plus `partial` plus `data_only` plus `missing`. `with_code` is the sum of the first two. `not_applicable` has a reason and stays outside the denominator. Inventories of unknown size are separate.
- `compared` counts features with a passing recording comparison and no linked failure. `external` counts features with an earlier outside comparison and no current recording comparison. `known_difference` counts features with a failing case, even if another case passes. Their feature rows say `mismatch`. These three columns are mutually exclusive. They can overlap any implementation category.
- A local round trip is `local`. An official observation awaiting comparison is `reference_only`. Documentation alone is `documented`. A feature with no qualifying case can still have local implementation tests. The report leaves its evidence at `none`.
- `observations` counts individual answers, marked exchanges, exceptions and narrowly scoped checks. Several features can link to one case. A feature can also have thousands of recorded answers. Never add the two units together.

### How the report finds evidence

[compat_sources.py](../tools/compat_sources.py) reads the simulation enum and descriptors, client registries, component schemas and selected gameplay tables. It checks release-specific names such as thrown potions. Dispatch and typed item uses establish partial support. The report also links items and blocks to recorded placements, positive fuel times, brewing ingredients, equipment modifiers and deterministic harvests. Block traces contribute only states set or changed in a default-profile trace.

[compat_recordings.py](../tools/compat_recordings.py) follows the navigation answer columns, village exception lists, command replays, recorded command roots, suggestion requests, creative-slot decisions, block drops and open trace outcomes. It checks game rule names against the non-experimental version table. The command replay counts `-` and `%-` as marked differences, `~` as unexamined and `*`, `@` and `^` as masked. It counts the separate stored-score exception once. See [Needs a recording](../docs/VANILLA_COMPLETION.md#needs-a-recording) for that exchange, the three drops with unknown starting random states and the two traces with variable chunk load times. The operator echo file uses different notation.

A recording can be a trace, a fixture or an expected answer embedded in a named black-box test. Client scripts and worlds cited only as external evidence stay in the historical column. A local regression mentioned alongside an external script does not make the script reproducible. Passing cases describe only the fields checked. A failing case records a disagreement that the tests can guard successfully. Sampled runs, jar-dependent checks and experiments have different prerequisites. See [Development](../docs/DEVELOPMENT.md).

## Update a claim

| Input | Role |
| --- | --- |
| [versions](versions/) and [inventory](inventory/) | Version manifests, artifact hashes, public table revisions, enumerated names and counts. Earlier public tables are marked approximate. |
| [families](families/) | One mechanic per file. The family index gives display order. Source paths document reviewed scope. |
| [resources](resources/) | Defaults and family classification by kind, with per-name exceptions. |
| [cases](cases/) | Observations outside the generated trace and recording groups. A `checks` list can identify the exact C++ tests holding expected answers. |
| [differences.json](differences.json) | Reviewed counts and identity digests for each release, including comparisons deliberately limited or skipped. |
| [packages.json](packages.json) | Work still assigned to each area, with prerequisites and package status. |

1. Change the smallest applicable source entry. Preserve the release and profile. A mechanic is open if it is partial, data only or missing in either release. Each open mechanic names at least one package. A closed package can have no open dependents among its mechanics and must have closed its hard prerequisites.
2. Run `python3 -B tools/compat_ledger.py check --sources-only`. This checks inputs even on a branch that leaves the generated files to integration. Use `format` for canonical JSON with two-space indentation.
3. If the known differences change, run `python3 -B tools/compat_ledger.py review`. Inspect the affected recordings and test exclusions, including the exact identities. Review the corresponding test results before changing the affected entries in `differences.json`. A replacement can leave the count unchanged. Generation never rewrites this review.
4. At integration run `python3 -B tools/compat_ledger.py generate` and then `check`. Commit the generated [ledger](ledger.json), [summary](../docs/VANILLA_LEDGER.md) and [package table](PACKAGES.md) together with the inputs that changed them.

`inventory --mcdata <dir>` rebuilds the public inventories from the pinned minecraft-data tables and Circuit's packet and registry tables. The 1.21.4 manifest supplements the older command table with `rotate`. The separate `vanilla_coverage.py --official` mode requires the configured server artifacts and runs the official data generators. It compares inventories and lists pack contributors. Behavior and merged values still need observations for the selected profile.
