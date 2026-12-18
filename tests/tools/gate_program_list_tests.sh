#!/usr/bin/env bash
# Tests of gate_program_list (tools/gate/lib.sh): the gates must fail when a test program of the
# build is missing from GATE_PROGRAMS, or when GATE_PROGRAMS names a program the build lacks.
set -uo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
# shellcheck source=tools/gate/lib.sh
source "$root/tools/gate/lib.sh"

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
failures=0

# A compiler cache hit may record only the source and depfiles_format.
# One stale object among valid ones is enough to invalidate this mode.
dependency_tree="$work/dependency check"
mkdir -p "$dependency_tree/build/.deps/test/linux/x86_64/"{debug,ubsan}
dependencies="$dependency_tree/build/.deps/test/linux/x86_64"
printf '%s\n' '    depfiles = "a.o: a.cpp model.hpp\' '",' >"$dependencies/ubsan/a.cpp.o.d"
printf '%s\n' '    depfiles_format = "gcc",' '    depfiles = "",' >"$dependencies/debug/a.cpp.o.d"
if ! gate_header_dependencies "$dependency_tree" ubsan || gate_header_dependencies "$dependency_tree" debug; then
    echo 'FAIL header dependencies must be checked separately for each build mode'
    failures=$((failures + 1))
fi
printf '%s\n' '    files = { "b.cpp" },' '    depfiles_format = "gcc",' >"$dependencies/ubsan/b.cpp.o.d"
if gate_header_dependencies "$dependency_tree" ubsan; then
    echo 'FAIL a second object without header dependencies requires a rebuild'
    failures=$((failures + 1))
fi
printf '%s\n' '    depfiles = "b.o: b.cpp model.hpp",' >>"$dependencies/ubsan/b.cpp.o.d"
if ! gate_header_dependencies "$dependency_tree" ubsan; then
    echo 'FAIL repaired dependency records permit incremental builds'
    failures=$((failures + 1))
fi

expect() {
    local want=$1 label=$2 tree=$3 detail=${4:-} mode=${5:-} rc
    gate_steps=()
    gate_program_list "" "$tree" "$mode" >"$work/out" 2>&1
    rc=$?
    if [[ $want == pass && $rc -ne 0 ]] || [[ $want == fail && $rc -eq 0 ]] ||
        [[ ${#gate_steps[@]} -ne 1 || ${gate_steps[0]} != *"|program-list|0|"*"$detail"* ]]; then
        echo "FAIL $label: expected $want '$detail', got exit $rc: $(cat "$work/out")"
        failures=$((failures + 1))
    else
        echo "ok   $label"
    fi
}

# The repository as it is.
expect pass "the tree's test targets are the gate's programs" "$root"

# A program dropped from the gate list.
saved=("${GATE_PROGRAMS[@]}")
GATE_PROGRAMS=("${saved[@]:1}")
expect fail "a program dropped from GATE_PROGRAMS" "$root" "not in GATE_PROGRAMS: ${saved[0]}"

# Small independent projects keep the failure cases free of package dependencies.
GATE_PROGRAMS=(base_tests)
expect fail "a tree without xmake.lua" "$work" "no xmake.lua"
printf 'target("helper")\ntarget_end()\n' >"$work/xmake.lua"
expect fail "no test targets" "$work" "no test target in"
printf 'target("base_tests")\ntarget_end()\n' >"$work/xmake.lua"
expect fail "a missing build configuration" "$work" "expected a configured debug build" debug
GATE_PROGRAMS+=(removed_tests)
expect fail "a listed program that is no longer built" "$work" "not a target of the tree: removed_tests"
GATE_PROGRAMS=(base_tests base_tests)
expect fail "the same program twice" "$work" "duplicate in GATE_PROGRAMS: base_tests"

GATE_PROGRAMS=(base_tests)
printf 'target("newly_added_tests")\ntarget_end()\n' >>"$work/xmake.lua"
expect fail "a new target" "$work" "not in GATE_PROGRAMS: newly_added_tests"
GATE_PROGRAMS+=(newly_added_tests)
printf "target ( 'new-name_tests' )\ntarget_end()\n" >>"$work/xmake.lua"
expect fail "alternate quoting and spacing" "$work" "not in GATE_PROGRAMS: new-name_tests"
GATE_PROGRAMS+=(new-name_tests)
cat >>"$work/xmake.lua" <<'EOF'
for _, prefix in ipairs({"generated"}) do
    target(prefix .. "_tests")
    target_end()
end
EOF
expect fail "a generated target" "$work" "not in GATE_PROGRAMS: generated_tests"
GATE_PROGRAMS+=(generated_tests)
cat >>"$work/xmake.lua" <<'EOF'
if is_mode("release") then
    target("release_tests")
    target_end()
end
EOF
expect pass "only active targets are required" "$work"
(cd "$work" && xmake f -m release -y) || exit 1
expect fail "the wrong build mode" "$work" "expected a configured debug build" debug
expect fail "a target enabled by the build mode" "$work" "not in GATE_PROGRAMS: release_tests" release
GATE_PROGRAMS+=(release_tests)
expect pass "the configured targets are registered" "$work" "5 test programs" release
echo 'target(' >>"$work/xmake.lua"
expect fail "xmake cannot load the project" "$work" "cannot list test targets"

if ((failures)); then
    echo "gate_program_list_tests: $failures failed"
    exit 1
fi
python3 -B "$root/tests/tools/client_gate_tests.py" || exit 1
echo "gate_program_list_tests: OK"
