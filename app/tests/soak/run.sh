#!/usr/bin/env bash
# Run only in a disposable bench workspace. Each invocation owns a new synthetic store.
set -euo pipefail
mode=${1:-}
case "$mode:$#" in
    smoke:2) limit=35s ;;
    simulated:2) limit=30m ;;
    paced:3) limit=37h ;;
    *) echo "usage: bash run.sh smoke CURRENT | simulated CURRENT | paced CURRENT PREVIOUS" >&2; exit 2 ;;
esac
current=$(realpath -e "$2")
previous=$(realpath -e "${3:-$2}")
if [[ $mode == paced ]] && cmp -s "$current" "$previous"; then
    echo "paced requires a distinct previous build" >&2
    exit 2
fi
dir=$(mktemp -d ./bus-soak.XXXXXXXX)
echo "workspace=$dir mode=$mode"
cd "$dir"
if [[ $mode != paced ]]; then
    trap 'rm -rf -- store checkpoint rejection.log && cd .. && rmdir "$dir"' EXIT
else
    sha256sum "$current" "$previous"
fi
timeout -k 5s "$limit" "$current" "$mode" first
timeout -k 5s "$limit" "$current" "$mode" resume
timeout -k 5s 10s "$previous" "$mode" verify
if [[ $mode == smoke ]]; then
    echo "changed" >> checkpoint
    rc=0
    timeout -k 5s 5s "$current" smoke verify 2> rejection.log || rc=$?
    [[ $rc == 1 ]] && grep -Fxq "soak failed: bus state changed across reopen" rejection.log || exit 1
    echo "same-build reopen matched (simulated time, no rollback tested)"
elif [[ $mode == simulated ]]; then
    echo "same-build reopen matched (simulated time, no rollback tested), review store growth separately"
else
    echo "previous-build read-only reopen matched, review store growth separately"
fi
