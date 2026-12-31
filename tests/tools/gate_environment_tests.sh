#!/usr/bin/env bash
# The gate names missing official inputs and continues a build after compiler
# crashes only as often as it may.
set -uo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
# shellcheck source=tools/gate/lib.sh
source "$root/tools/gate/lib.sh"

work=$(mktemp -d) || exit 1
trap 'rm -rf "$work"' EXIT
failures=0
expect() {
    local label=$1 want=$2 got=$3
    if [[ $got == "$want" ]]; then
        echo "ok   $label"
    else
        echo "FAIL $label: expected '$want', got '$got'"
        failures=$((failures + 1))
    fi
}

echo jar >"$work/server.jar"
mkdir -p "$work/reports/biome_parameters" && echo '{}' >"$work/reports/blocks.json" || exit 1
export CIRCUIT_VANILLA_JAR_1_21_8=$work/server.jar CIRCUIT_VANILLA_JAR_1_21_4=$work/server.jar
export CIRCUIT_BIOME_REPORTS_1_21_8=$work/reports CIRCUIT_BIOME_REPORTS_1_21_4=$work/reports

inputs() {
    gate_steps=()
    gate_require_jars "" >/dev/null
    echo "$? ${gate_steps[*]}"
}
expect "all inputs" "0 PASS|reports|0|the official reports of both versions are readable PASS|jars|0|both official jars are readable" "$(inputs)"
expect "no reports" "1 FAIL|reports|0|CIRCUIT_BIOME_REPORTS_1_21_4 is not set PASS|jars|0|both official jars are readable" \
    "$(CIRCUIT_BIOME_REPORTS_1_21_4='' inputs)"
expect "reports elsewhere" "1 FAIL|reports|0|CIRCUIT_BIOME_REPORTS_1_21_8 names no reports directory PASS|jars|0|both official jars are readable" \
    "$(CIRCUIT_BIOME_REPORTS_1_21_8=$work inputs)"
expect "no jar" "1 PASS|reports|0|the official reports of both versions are readable FAIL|jars|0|CIRCUIT_VANILLA_JAR_1_21_8 is not set" \
    "$(CIRCUIT_VANILLA_JAR_1_21_8='' inputs)"

# Never start a worker for an empty selection or two writers of the same tree.
for selection in ' ' $'\t\n' 'debug debug' 'asan unknown'; do
    bash "$root/tools/gate/t2.sh" --tree "$work/absent" --work "$work/copies" --trees "$selection" >"$work/out" 2>&1
    expect "reject invalid trees before looking up the checkout" "2 0" "$? $(grep -c 'not a directory' "$work/out")"
done

# A build that crashes a given number of times before it succeeds.
cat >"$work/xmake" <<'EOF2'
#!/usr/bin/env bash
if [[ $1 == f ]]; then exit 0; fi
echo "$*" >>calls
left=$(cat left)
if ((left == 0)); then exit 0; fi
echo $((left - 1)) >left
echo "$message"
exit 1
EOF2
chmod +x "$work/xmake" || exit 1
build() {
    echo "$1" >"$work/left"
    gate_steps=()
    message=$2 PATH=$work:$PATH gate_build "" "$work" debug 1 "$work" 0 0 >/dev/null
    echo "$? $(cat "$work/left")"
}
unset CIRCUIT_GATE_COMPILER_CRASHES
expect "five crashes" "0 0" "$(build 5 'internal compiler error')"
expect "six crashes" "1 0" "$(build 6 'internal compiler error')"
expect "a lower limit" "1 1" "$(CIRCUIT_GATE_COMPILER_CRASHES=1 build 3 'internal compiler error')"
expect "an ordinary error" "1 0" "$(build 1 'error: expected a semicolon')"

# Exercise --rebuild through check.sh on a tree with no cached objects.
mkdir -p "$work/tools/gate" || exit 1
cp "$root/tools/check.sh" "$work/tools/" || exit 1
cp "$root/tools/gate/lib.sh" "$work/tools/gate/" || exit 1
echo 'gate_run_programs() { :; }' >>"$work/tools/gate/lib.sh"
: >"$work/calls"
echo 0 >"$work/left"
PATH=$work:$PATH bash "$work/tools/check.sh" --lane --rebuild >"$work/out"
expect "rebuild exit" 0 "$?"
expect "one build" 1 "$(wc -l <"$work/calls")"
expect "forced compilation" 1 "$(grep -c -w -- -r "$work/calls")"

# A passing lane and an executable server do not cover a requested scenario.
cp "$root/tools/gate/t1.sh" "$work/tools/gate/" || exit 1
echo 'exit 0' >"$work/tools/check.sh"
mkdir -p "$work/build/mock/mock/debug" || exit 1
cp "$work/xmake" "$work/build/mock/mock/debug/circuit-server" || exit 1
echo blocked >"$work/t1"
CIRCUIT_WORK=$work CIRCUIT_PORT_BASE=25600 CIRCUIT_SCENARIO_MANIFEST=manifest \
    CIRCUIT_PROBE_DIR=probes CIRCUIT_REFERENCE_DIR=refs bash "$work/tools/gate/t1.sh" probe >"$work/out" 2>&1
expect "failed scenario preparation" 1 "$?"
expect "scenario accounted for" yes "$(grep -q '^NOT-RUN  *scenarios ' "$work/out" && echo yes)"

if ((failures)); then
    echo "gate_environment_tests: $failures failed"
    exit 1
fi
echo "gate_environment_tests: OK"
