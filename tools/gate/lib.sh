# Shared functions of tools/check.sh and tools/gate/*.sh. Source this file; do not run it.
#
# A gate is a list of steps. Every step ends as PASS, FAIL or NOT-RUN, and a gate passes only
# when every step it planned is PASS. A step that could not start is NOT-RUN, never a pass.
#
# Environment read here:
#   CIRCUIT_VANILLA_JAR_1_21_8    official server jars for the cases that need them
#   CIRCUIT_VANILLA_JAR_1_21_4
#   CIRCUIT_BIOME_REPORTS_1_21_8  reports directories of the official data generators
#   CIRCUIT_BIOME_REPORTS_1_21_4
#   CIRCUIT_GATE_COMPILER_CRASHES builds continued after an internal compiler error (default 5)
#   CIRCUIT_GATE_BUILD_TIMEOUT    seconds for configure plus build (default 3600)
#   CIRCUIT_GATE_TEST_TIMEOUT     seconds per test program (default 7200)
#   CIRCUIT_GATE_SHARDS           "program=n ..." runs a program as n shards (CIRCUIT_TEST_SHARD=i/n)
#                                 using the common test runner's sorted case names.
#                                 Unset: GATE_DEFAULT_SHARDS. Empty: no shards

# Every test program of the build: every xmake target whose name ends in `_tests`.
# gate_program_list fails a gate whose tree has a test target missing here, or a name here
# that is not a target of the tree, so a program cannot drop out of the gates unnoticed.
# Longest first, so the side-by-side run is bounded by the longest program.
GATE_PROGRAMS=(evidence_tests simulation_tests storage_tests rules_tests anvil_tests content_tests protocol_tests
               progress_tests data_tests contract_tests net_tests restart_tests soak_tests)

# The programs that take minutes, split so that no shard bounds the side-by-side run.
GATE_DEFAULT_SHARDS="evidence_tests=4 simulation_tests=4 storage_tests=3 content_tests=12"

GATE_CASE_CHECK=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/cases.py

GATE_JAR_VARIABLES=(CIRCUIT_VANILLA_JAR_1_21_8 CIRCUIT_VANILLA_JAR_1_21_4)
GATE_REPORT_VARIABLES=(CIRCUIT_BIOME_REPORTS_1_21_8 CIRCUIT_BIOME_REPORTS_1_21_4)

# What a sanitizer prints when it has something to report.
GATE_SANITIZER_PATTERN='ERROR: AddressSanitizer|ERROR: LeakSanitizer|LeakSanitizer: detected|WARNING: ThreadSanitizer|ThreadSanitizer: |ERROR: UndefinedBehaviorSanitizer|runtime error: |DEADLYSIGNAL'

gate_steps=()

gate_now() { date +%s; }

# gate_record <PASS|FAIL|NOT-RUN> <step> <seconds> <detail>
gate_record() {
    gate_steps+=("$1|$2|$3|$4")
    printf '%-8s %-34s %6s s  %s\n' "$1" "$2" "$3" "$4"
}

# gate_summary <title>: one line per step; returns non-zero unless every step passed.
gate_summary() {
    local line status name seconds detail failed=0 passed=0
    echo
    echo "== $1"
    for line in "${gate_steps[@]}"; do
        IFS='|' read -r status name seconds detail <<<"$line"
        printf '%-8s %-34s %6s s  %s\n' "$status" "$name" "$seconds" "$detail"
        if [[ $status == PASS ]]; then passed=$((passed + 1)); else failed=$((failed + 1)); fi
    done
    if ((${#gate_steps[@]} == 0)); then
        echo "RESULT: FAIL (no step ran)"
        return 1
    fi
    if ((failed)); then
        echo "RESULT: FAIL ($failed of ${#gate_steps[@]} steps did not pass)"
        return 1
    fi
    echo "RESULT: PASS ($passed steps)"
}

# gate_require_jars <prefix>: the jar variables must name readable files, the report variables
# the output directories of the data generators.
gate_require_jars() {
    local variable value missing=() rc=0
    for variable in "${GATE_REPORT_VARIABLES[@]}"; do
        value=${!variable:-}
        if [[ -z $value ]]; then
            missing+=("$variable is not set")
        elif [[ ! -s $value/blocks.json || ! -d $value/biome_parameters ]]; then
            missing+=("$variable names no reports directory")
        fi
    done
    if ((${#missing[@]})); then
        gate_missing "${1}reports" "${missing[@]}"
        rc=1
    else
        gate_record PASS "${1}reports" 0 "the official reports of both versions are readable"
    fi
    missing=()
    for variable in "${GATE_JAR_VARIABLES[@]}"; do
        value=${!variable:-}
        if [[ -z $value ]]; then
            missing+=("$variable is not set")
        elif [[ ! -r $value || ! -s $value ]]; then
            missing+=("$variable names no readable file")
        fi
    done
    if ((${#missing[@]})); then
        gate_missing "${1}jars" "${missing[@]}"
        return 1
    fi
    gate_record PASS "${1}jars" 0 "both official jars are readable"
    return "$rc"
}

# gate_missing <step> <reason>...
gate_missing() {
    local step=$1 joined
    shift
    joined=$(printf '%s; ' "$@")
    gate_record FAIL "$step" 0 "${joined%; }"
}

# An xmake compiler cache hit can leave a source-only .o.d with a
# depfiles_format but no depfiles. Such an object can outlive a change
# to a class layout in a header. Rebuild the mode if any record is
# incomplete. Keep the other modes and the input tree intact.
gate_header_dependencies() {
    local tree=$1 mode=$2 missing
    [[ ! -d $tree/build ]] && return 0
    [[ -d $tree/build/.deps ]] || return 1
    missing=$(find "$tree/build/.deps" -type f -path "*/$mode/*" -name '*.o.d' \
        -exec grep -L -E '^[[:space:]]*depfiles[[:space:]]*=[[:space:]]*"[^":]+:[[:space:]]+[^"[:space:]]' {} +) || return 1
    [[ -z $missing ]]
}

# gate_build <prefix> <tree> <mode> <jobs> <log directory> <clean: 0|1> <zero warnings: 0|1> [force rebuild: 0|1]
# Configures and builds every target. A clean build removes the build directory and turns the
# compiler cache off, so every translation unit is compiled and can warn. An incremental build
# shows only the warnings of what it compiled.
gate_build() {
    local prefix=$1 tree=$2 mode=$3 jobs=$4 logs=$5 clean=$6 zero_warnings=$7 rebuild=${8:-0}
    local log=$logs/build-$mode.log start rc compiled warnings crashes=0 note=
    local configure=(-m "$mode" -y --policies=build.ccache:n) build=(-y -j "$jobs" --all)
    if ((clean || rebuild)) || ! gate_header_dependencies "$tree" "$mode"; then
        build+=(-r)
        if ((!clean && !rebuild)); then echo "== $mode: rebuilding after incomplete header dependencies"; fi
    fi
    start=$(gate_now)
    (
        cd "$tree" || exit 1
        if ((clean)); then rm -rf build .xmake; fi
        timeout "${CIRCUIT_GATE_BUILD_TIMEOUT:-3600}" xmake f "${configure[@]}" &&
            timeout "${CIRCUIT_GATE_BUILD_TIMEOUT:-3600}" xmake build "${build[@]}"
    ) >"$log" 2>&1
    rc=$?
    # The compiler itself can crash at random on a loaded host. That says nothing about the
    # tree, so the build continues from where it stopped, a limited number of times; the log
    # keeps every attempt and the step says how often it happened. Any other failure is final.
    while ((rc != 0 && crashes < ${CIRCUIT_GATE_COMPILER_CRASHES:-5})) && [[ $(grep -c 'internal compiler error' "$log") -gt $crashes ]]; do
        crashes=$((crashes + 1))
        echo "== attempt $((crashes + 1)) after an internal compiler error" >>"$log"
        (cd "$tree" && timeout "${CIRCUIT_GATE_BUILD_TIMEOUT:-3600}" xmake build -y -j "$jobs" --all) >>"$log" 2>&1
        rc=$?
    done
    compiled=$(grep -c "compiling\.$mode" "$log")
    warnings=$(grep -c 'warning:' "$log")
    if ((crashes)); then note=", continued after $crashes compiler crashes"; fi
    if ((rc != 0)); then
        gate_record FAIL "${prefix}build" $(($(gate_now) - start)) "exit $rc$note, see $log"
        if ((zero_warnings)); then
            gate_record NOT-RUN "${prefix}warnings" 0 "the build failed"
        fi
        return 1
    fi
    gate_record PASS "${prefix}build" $(($(gate_now) - start)) "$compiled files compiled, $warnings warnings$note, $log"
    if ((zero_warnings)); then
        if ((warnings != 0)); then
            gate_record FAIL "${prefix}warnings" 0 "$warnings warnings in $log"
            return 1
        fi
        if ((clean && compiled == 0)); then
            gate_record FAIL "${prefix}warnings" 0 "a clean build compiled nothing, see $log"
            return 1
        fi
        gate_record PASS "${prefix}warnings" 0 "0 warnings in $compiled compiled files"
    fi
}

# gate_binary_directory <tree> <mode>: the directory of the built programs.
gate_binary_directory() {
    local candidate found=()
    for candidate in "$1"/build/*/*/"$2"; do
        [[ -d $candidate ]] && found+=("$candidate")
    done
    ((${#found[@]} == 1)) || return 1
    printf '%s\n' "${found[0]}"
}

# gate_shards_of <program>: the shard count asked for in CIRCUIT_GATE_SHARDS, or in
# GATE_DEFAULT_SHARDS when that variable is unset; 1 for a program neither names.
gate_shards_of() {
    local entry
    for entry in ${CIRCUIT_GATE_SHARDS-$GATE_DEFAULT_SHARDS}; do
        if [[ ${entry%%=*} == "$1" && ${entry#*=} =~ ^[1-9][0-9]*$ ]]; then
            printf '%s\n' "${entry#*=}"
            return
        fi
    done
    echo 1
}

# Runs one program with its log and writes "<exit status> <seconds>" next to the log.
# gate_launch <tree> <mode> <binary directory> <program> <log> <require jars: 0|1> <list, shard or empty>
gate_launch() {
    local tree=$1 mode=$2 bin=$3 program=$4 log=$5 jars=$6 shard=$7
    local command=() arguments=() start rc child
    local environment=(-u CIRCUIT_TEST_FILTER -u CIRCUIT_TEST_SHARD -u CIRCUIT_TEST_LIST -u CIRCUIT_TEST_TIMES
                       -u CIRCUIT_LOSSES_OUT -u CIRCUIT_BEHAVIOR CIRCUIT_SAVED_TICKS=1)
    case $program in
        evidence_tests) arguments=("$tree/tests/fixtures") ;;
    esac
    case $mode in
        tsan)
            # ThreadSanitizer cannot map its shadow with high mmap randomization.
            environment+=("TSAN_OPTIONS=${TSAN_OPTIONS:-halt_on_error=1}")
            command=(setarch "$(uname -m)" -R)
            ;;
        asan) environment+=("ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=1}") ;;
        ubsan) environment+=("UBSAN_OPTIONS=${UBSAN_OPTIONS:-print_stacktrace=1}") ;;
    esac
    if ((jars)); then environment+=(CIRCUIT_REQUIRE_JARS=1); fi
    if [[ $shard == list ]]; then
        environment+=(CIRCUIT_TEST_LIST=1)
    else
        environment+=(CIRCUIT_TEST_TIMES=1)
        if [[ -n $shard ]]; then environment+=("CIRCUIT_TEST_SHARD=$shard"); fi
    fi
    start=$(gate_now)
    cd "$tree" || return 1
    env "${environment[@]}" timeout "${CIRCUIT_GATE_TEST_TIMEOUT:-7200}" \
        "${command[@]}" "$bin/$program" "${arguments[@]}" >"$log" 2>&1 &
    child=$!
    trap 'kill "$child" 2>/dev/null' TERM INT
    wait "$child"
    rc=$?
    echo "$rc $(($(gate_now) - start))" >"$log.rc"
}

# Discovery and execution must both finish without a sanitizer report.
# gate_judge <step> <log> <program> <unfiltered list> <list, shard or empty>
gate_judge() {
    local step=$1 log=$2 program=$3 inventory=$4 shard=$5 rc seconds result
    if [[ ! -s $log.rc ]]; then
        gate_record NOT-RUN "$step" 0 "did not finish, see $log"
        return 1
    fi
    if ! read -r rc seconds <"$log.rc" || [[ ! $rc =~ ^[0-9]+$ || ! $seconds =~ ^[0-9]+$ ]]; then
        gate_record FAIL "$step" 0 "invalid exit status, see $log.rc"
        return 1
    fi
    if ((rc == 124)); then
        gate_record FAIL "$step" "$seconds" "timed out, see $log"
        return 1
    fi
    if ((rc != 0)); then
        if grep -qE 'SUMMARY: [A-Za-z]+Sanitizer: SEGV [^ ]*libsanitizer/' "$log"; then
            # The fault is inside the sanitizer's runtime, not in the program. Still a failure:
            # the program did not finish its tests.
            gate_record FAIL "$step" "$seconds" "exit $rc: the sanitizer runtime crashed in its own code, see $log"
        elif grep -qE "$GATE_SANITIZER_PATTERN" "$log"; then
            gate_record FAIL "$step" "$seconds" "exit $rc with a sanitizer report, see $log"
        else
            gate_record FAIL "$step" "$seconds" "exit $rc, see $log"
        fi
        return 1
    fi
    if grep -qE "$GATE_SANITIZER_PATTERN" "$log"; then
        gate_record FAIL "$step" "$seconds" "exit 0 with a sanitizer report, see $log"
        return 1
    fi
    if grep -q 'SKIPPED' "$log"; then
        gate_record FAIL "$step" "$seconds" "a case was skipped: $(grep -m1 'SKIPPED' "$log" | cut -c1-60)"
        return 1
    fi
    if grep -qE '[1-9][0-9]* skipped for a missing jar' "$log"; then
        gate_record FAIL "$step" "$seconds" "cases left out the checks that need an official jar, see $log"
        return 1
    fi
    if ! result=$(python3 "$GATE_CASE_CHECK" "$program" "$inventory" "$log" "$shard" 2>&1); then
        gate_record FAIL "$step" "$seconds" "${result##*$'\n'}, see $log"
        return 1
    fi
    gate_record PASS "$step" "$seconds" "$result"
}

# gate_program_list <prefix> <tree> [mode]: check the active *_tests targets against
# GATE_PROGRAMS. Only standalone checks of unconfigured projects omit the mode.
gate_program_list() {
    local prefix=$1 tree=$2 mode=${3:-} targets=() missing=() extra=() target program found detail output
    local -A listed=()
    if [[ ! -r $tree/xmake.lua ]]; then
        gate_record NOT-RUN "${prefix}program-list" 0 "no xmake.lua in $tree"
        return 1
    fi
    # Ask xmake for the targets active in this build mode. Mark the names so
    # that xmake diagnostics on stdout cannot become entries in the list.
    if ! output=$(cd "$tree" && xmake lua -P . -F xmake.lua -c '
        import("core.project.config")
        import("core.project.project")
        if config.load() then print("gate-mode:%s", config.mode() or "") end
        for name in pairs(project.targets()) do
            if name:endswith("_tests") then print("gate-target:%s", name) end
        end'); then
        printf '%s\n' "$output" >&2
        gate_record FAIL "${prefix}program-list" 0 "cannot list test targets in $tree"
        return 1
    fi
    if [[ -n $mode ]] && ! grep -Fxq "gate-mode:$mode" <<<"$output"; then
        gate_record FAIL "${prefix}program-list" 0 "expected a configured $mode build in $tree"
        return 1
    fi
    mapfile -t targets < <(sed -n 's/^gate-target://p' <<<"$output" | LC_ALL=C sort)
    if ((${#targets[@]} == 0)); then
        gate_record FAIL "${prefix}program-list" 0 "no test target in $tree/xmake.lua"
        return 1
    fi
    for program in "${GATE_PROGRAMS[@]}"; do
        if [[ -n ${listed[$program]:-} ]]; then
            gate_record FAIL "${prefix}program-list" 0 "duplicate in GATE_PROGRAMS: $program"
            return 1
        fi
        listed[$program]=1
        found=0
        for target in "${targets[@]}"; do [[ $program == "$target" ]] && found=1; done
        ((found)) || extra+=("$program")
    done
    for target in "${targets[@]}"; do
        [[ -n ${listed[$target]:-} ]] || missing+=("$target")
    done
    if ((${#missing[@]} || ${#extra[@]})); then
        detail=
        ((${#missing[@]})) && detail+="not in GATE_PROGRAMS: ${missing[*]}; "
        ((${#extra[@]})) && detail+="not a target of the tree: ${extra[*]}; "
        gate_record FAIL "${prefix}program-list" 0 "${detail%; } (tools/gate/lib.sh)"
        return 1
    fi
    gate_record PASS "${prefix}program-list" 0 "${#targets[@]} test programs, all in the gate"
}

# gate_run_programs <prefix> <tree> <mode> <test jobs> <log directory> <require jars: 0|1> [program...]
# Runs the programs side by side, at most <test jobs> at a time, and records one step each.
gate_run_programs() {
    local prefix=$1 tree=$2 mode=$3 jobs=$4 logs=$5 jars=$6
    shift 6
    local programs=("$@") program bin shards shard index running=0 start wall sum=0 failed=0
    local queue=() item step log rc seconds inventory run_logs=()
    if ((${#programs[@]} == 0)); then
        programs=("${GATE_PROGRAMS[@]}")
        gate_program_list "$prefix" "$tree" "$mode" || return 1
    fi
    if ! bin=$(gate_binary_directory "$tree" "$mode"); then
        for program in "${programs[@]}"; do
            gate_record NOT-RUN "${prefix}$program" 0 "no single build directory for mode $mode in $tree"
        done
        return 1
    fi
    for program in "${programs[@]}"; do
        if [[ ! -x $bin/$program ]]; then
            queue+=("$program||missing")
            continue
        fi
        inventory=$logs/$mode-$program.cases
        # A failed launch must never inherit a successful status from an older run.
        if ! rm -f -- "$inventory.rc" "$logs/$mode-$program.log.rc" "$logs/$mode-$program-shard-"*.log.rc; then
            gate_record FAIL "${prefix}$program/list" 0 "cannot clear previous results in $logs"
            failed=1
            continue
        fi
        (gate_launch "$tree" "$mode" "$bin" "$program" "$inventory" "$jars" list)
        if ! gate_judge "${prefix}$program/list" "$inventory" "$program" "$inventory" list; then
            failed=1
            continue
        fi
        shards=$(gate_shards_of "$program")
        if ((shards > 1)); then
            # Shard indices start at 0: CIRCUIT_TEST_SHARD=i/n with 0 <= i < n.
            for ((index = 0; index < shards; index++)); do
                queue+=("$program|$index/$shards|")
            done
        else
            queue+=("$program||")
        fi
    done
    start=$(gate_now)
    trap 'kill $(jobs -p) 2>/dev/null' TERM INT
    for item in "${queue[@]}"; do
        IFS='|' read -r program shard rc <<<"$item"
        [[ $rc == missing ]] && continue
        while ((running >= jobs)); do
            wait -n
            running=$((running - 1))
        done
        log=$logs/$mode-$program${shard:+-shard-${shard%%/*}}.log
        (gate_launch "$tree" "$mode" "$bin" "$program" "$log" "$jars" "$shard") &
        running=$((running + 1))
    done
    wait
    trap - TERM INT
    wall=$(($(gate_now) - start))
    for item in "${queue[@]}"; do
        IFS='|' read -r program shard rc <<<"$item"
        step=${prefix}$program${shard:+[$shard]}
        if [[ $rc == missing ]]; then
            gate_record NOT-RUN "$step" 0 "$bin/$program was not built"
            failed=1
            continue
        fi
        log=$logs/$mode-$program${shard:+-shard-${shard%%/*}}.log
        run_logs+=("$program=$log")
        gate_judge "$step" "$log" "$program" "$logs/$mode-$program.cases" "$shard" || failed=1
        if [[ -s $log.rc ]]; then
            read -r rc seconds <"$log.rc"
            sum=$((sum + seconds))
        fi
    done
    echo "${prefix}programs: $wall s side by side with $jobs at a time; $sum s one after another"
    # Only full gates run the entire engine matrix. Never glob logs from
    # previous shard layouts or treat a failed test process as evidence.
    if (($# == 0)); then
        if ((failed)); then
            gate_record NOT-RUN "${prefix}engine-matrix" 0 "a test process did not pass"
        else
            gate_command "${prefix}engine-matrix" "$logs/engine-matrix.log" python3 "$tree/tools/gate/engine_runs.py" \
                "$tree/tools/gate/engine_inputs.txt" strict "${run_logs[@]}" || failed=1
        fi
    fi
    return $failed
}

# gate_command <step> <log> <command...>: one step from a command's exit status.
gate_command() { gate_command_in . "$@"; }

# gate_command_in <directory> <step> <log> <command...>: the same, run in a directory.
gate_command_in() {
    local directory=$1 step=$2 log=$3 start rc
    shift 3
    start=$(gate_now)
    (cd "$directory" && "$@") >"$log" 2>&1
    rc=$?
    if ((rc != 0)); then
        gate_record FAIL "$step" $(($(gate_now) - start)) "exit $rc, see $log"
        return 1
    fi
    gate_record PASS "$step" $(($(gate_now) - start)) "$(tail -1 "$log" | cut -c1-70)"
}

# gate_tree_checks <prefix> <tree> <log directory>: the checks of a tree besides its programs:
# the compatibility ledger, the ledger tool's tests and the gate library's own tests.
gate_tree_checks() {
    local prefix=$1 tree=$2 logs=$3
    gate_command_in "$tree" "${prefix}ledger" "$logs/ledger.log" python3 tools/compat_ledger.py check
    gate_command_in "$tree" "${prefix}ledger-tools" "$logs/ledger-tools.log" python3 tests/tools/compat_ledger_tests.py
    gate_command_in "$tree" "${prefix}block-state-tools" "$logs/block-state-tools.log" python3 tests/tools/block_state_report_tests.py
    gate_command_in "$tree" "${prefix}gate-tools" "$logs/gate-tools.log" bash tests/tools/gate_program_list_tests.sh
    gate_command_in "$tree" "${prefix}matrix-tools" "$logs/matrix-tools.log" python3 tests/tools/engine_matrix_tests.py
    gate_command_in "$tree" "${prefix}probe-tools" "$logs/probe-tools.log" python3 tests/tools/probe_tests.py
    gate_command_in "$tree" "${prefix}bench-tools" "$logs/bench-tools.log" python3 tests/tools/bench_table_tests.py
    gate_command_in "$tree" "${prefix}case-coverage" "$logs/case-coverage.log" bash tests/tools/gate_case_coverage_tests.sh
    gate_command_in "$tree" "${prefix}gate-environment" "$logs/gate-environment.log" bash tests/tools/gate_environment_tests.sh
}
