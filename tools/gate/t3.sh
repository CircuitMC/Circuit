#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-only
# tools/gate/t3.sh --tree DIR --work DIR [--rev REV] [--jobs N] [--test-jobs N] [--side-by-side N]
# Run complete T2, then all protocol, client and replay checks on its debug export.
set -euo pipefail
gate=$(cd "$(dirname "$0")" && pwd)
work=
options=("$@")
while (($#)); do
    case $1 in
        --work) work=${2:?missing work directory} ;;
        --tree | --rev | --jobs | --test-jobs | --side-by-side) : ;;
        *) echo "t3.sh: unsupported option $1" >&2; exit 2 ;;
    esac
    shift 2
done
: "${work:?--work required}"
bash "$gate/t2.sh" "${options[@]}"
results=$(mktemp -d "$work/t3.XXXXXXXX")
echo "T3 reports in $results"
exec python3 -B "$gate/clients.py" --tree "$work/debug/tree" --out "$results/clients" \
    --jobs "${CIRCUIT_CLIENT_JOBS:-1}" --port "${CIRCUIT_PORT_BASE:-25600}" --all
