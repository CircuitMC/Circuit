#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-only
# tools/gate/t3.sh --tree DIR --work DIR [--rev REV] [--jobs N] [--test-jobs N] [--side-by-side N]
# Run complete T2, then all protocol, client and replay checks on a release build of the same export.
set -euo pipefail
gate=$(cd "$(dirname "$0")" && pwd)
work=
jobs=${CIRCUIT_JOBS:-6}
options=("$@")
while (($#)); do
    case $1 in
        --work) work=${2:?missing work directory} ;;
        --jobs) jobs=${2:?missing job count} ;;
        --tree | --rev | --test-jobs | --side-by-side) : ;;
        *) echo "t3.sh: unsupported option $1" >&2; exit 2 ;;
    esac
    shift 2
done
: "${work:?--work required}"
work=$(realpath -m "$work")
export XMAKE_GLOBALDIR="${XMAKE_GLOBALDIR:-$work/.xmake-global}"
bash "$gate/t2.sh" "${options[@]}"
results=$(mktemp -d "$work/t3.XXXXXXXX")
echo "T3 reports in $results"
# Fixed client deadlines are measured against a production build. Reuse
# T2's exact commit export, even if the branch has advanced in the meantime.
mkdir "$results/release"
cp -a "$work/source/." "$results/release/"
(
    cd "$results/release"
    xmake f -m release -y
    xmake build -y -j "$jobs" circuit-server
) >"$results/build.log" 2>&1 || { tail -20 "$results/build.log" >&2; exit 1; }
exec python3 -B "$results/release/tools/gate/clients.py" --tree "$results/release" --mode release --out "$results/clients" \
    --jobs "${CIRCUIT_CLIENT_JOBS:-1}" --port "${CIRCUIT_PORT_BASE:-25600}" --all
