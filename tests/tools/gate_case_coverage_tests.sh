#!/usr/bin/env bash
# Exercise the gate with a small test program and an independent record of
# which case bodies ran, even when discovery and execution agree by mistake.
set -uo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
# shellcheck source=tools/gate/lib.sh
source "$root/tools/gate/lib.sh"
unset CIRCUIT_TEST_FILTER CIRCUIT_TEST_SHARD CIRCUIT_TEST_LIST CIRCUIT_TEST_TIMES

work=$(mktemp -d) || exit 1
trap 'rm -rf "$work"' EXIT
bin=$work/build/mock/mock/debug
mkdir -p "$bin" || exit 1
printf '%s\n' beta 'message passed' zebra >"$work/expected"
cat >"$bin/probe_tests" <<'EOF'
#!/usr/bin/env bash
set -eu
if [[ -n ${CIRCUIT_LOSSES_OUT:-} ]]; then exit 3; fi
if [[ ${CIRCUIT_SAVED_TICKS:-1} != 1 || -n ${CIRCUIT_BEHAVIOR:-} ]]; then exit 4; fi
# Like Suite::finish(), filter and shard before listing or executing.
# "message passed" also catches a gate accepting a name as a completion line.
names=()
for name in beta 'message passed' zebra; do
    if [[ $name == *"${CIRCUIT_TEST_FILTER:-}"* ]]; then names+=("$name"); fi
done
shard=${CIRCUIT_TEST_SHARD:-0/1}
cases=()
for ((i=${shard%/*}; i<${#names[@]}; i+=${shard#*/})); do
    cases+=("${names[i]}")
done
if [[ ${CIRCUIT_TEST_LIST:-} == 1 ]]; then
    case $fault in
        empty-list) exit 0 ;;
        partial-list) unset 'cases[2]' ;;
        duplicate-list) cases+=(zebra) ;;
    esac
    for name in "${cases[@]}"; do echo "$name"; done
    if [[ $fault == failed-list ]]; then exit 2; fi
    exit 0
fi

case $fault in
    missing) unset 'cases[2]' ;;
    missing-shard) if [[ $shard == 1/2 ]]; then cases=(); fi ;;
    # Replace zebra in shard zero with the case from shard one.
    same-count) if [[ $shard == 0/2 ]]; then cases[1]='message passed'; fi ;;
    extra) cases+=('unregistered case') ;;
    repeated) cases+=(zebra) ;;
esac
for name in "${cases[@]}"; do
    echo "$name" >>ran
    if [[ $fault == missing-time && $name == beta ]]; then continue; fi
    if [[ -n ${CIRCUIT_TEST_TIMES:-} ]]; then echo "  [0.0 s] $name"; fi
done
passed=${#cases[@]}
if [[ $fault == wrong-total ]]; then passed=$((passed + 1)); fi
summary="probe_tests: $passed passed, 0 failed, 0 skipped for a missing jar"
echo "$summary"
if [[ $fault == duplicate-summary ]]; then echo "$summary"; fi
if [[ $fault == failed-run ]]; then exit 2; fi
EOF
chmod +x "$bin/probe_tests" || exit 1

failures=0
expect() {
    local want=$1 label=$2 logs=$work/$2 CIRCUIT_GATE_SHARDS=probe_tests=$3 rc summary
    local -x fault=$label
    mkdir "$logs" || exit 1
    if [[ $fault == stale-status ]]; then mkdir "$logs/debug-probe_tests.log.rc" || exit 1; fi
    : >"$work/ran"
    gate_steps=()
    gate_run_programs "debug/" "$work" debug 2 "$logs" 1 probe_tests >"$logs/out" 2>&1
    rc=$?
    gate_summary "$label" >>"$logs/out"
    summary=$?
    if [[ $want == pass && $rc == 0 && $summary == 0 ]] &&
        LC_ALL=C sort "$work/ran" | cmp -s - "$work/expected"; then
        echo "ok   $label"
    elif [[ $want == fail && $rc != 0 && $summary != 0 ]]; then
        echo "ok   $label"
    else
        echo "FAIL $label (expected $want, exit $rc, summary $summary)"
        cat "$logs/out" "$work/ran"
        failures=$((failures + 1))
    fi
}

expect pass whole 1
CIRCUIT_SAVED_TICKS=0 CIRCUIT_BEHAVIOR=none expect pass inherited-diagnostics 1
CIRCUIT_LOSSES_OUT=$work expect pass inherited-loss-output 1
CIRCUIT_TEST_FILTER=me expect pass inherited-filter 1
CIRCUIT_TEST_SHARD=1/2 expect pass inherited-shard 1
CIRCUIT_TEST_LIST=1 expect pass inherited-list 1
CIRCUIT_TEST_FILTER=me CIRCUIT_TEST_SHARD=2/3 CIRCUIT_TEST_LIST=1 expect pass sharded 2
expect pass empty-shard 4
expect fail missing 1
expect fail missing-shard 2
expect fail same-count 2
expect fail extra 1
expect fail repeated 1
expect fail empty-list 1
expect fail partial-list 1
expect fail duplicate-list 1
expect fail failed-list 1
expect fail missing-time 1
expect fail wrong-total 1
expect fail duplicate-summary 1
expect fail failed-run 1
expect fail stale-status 1

if ((failures)); then
    echo "gate_case_coverage_tests: $failures failed"
    exit 1
fi
echo "gate_case_coverage_tests: OK"
