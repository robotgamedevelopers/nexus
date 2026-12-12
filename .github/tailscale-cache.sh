#!/usr/bin/env bash
# tailscale-cache.sh <root> <key>: the tailscale jobs' Go caches for one set of pins (tailscale.yml, "Caches for these
# pins"). Makes <root>/<key>/go/{mod,build}, marks <root>/<key> as used now (its own time is its last use), and removes
# the other key directories unused for more than 7 days. Prints the key directory.
#
# The machine's runners share <root>, so two jobs can prune at once. Before this script, both listed the same stale
# directory, one removed it, and the other's chmod failed on it ("No such file or directory", 2026-12-03 on mini-m5-1).
# Pruning now holds a lock, as fleet-build does for rustup. Under the lock a listed directory is still
# there, and any error is a real one. A lock older than 10 minutes was left by a job that was cut off, and is taken over.
#
# tailscale-cache.sh --selftest: plants stale key directories (read-only, as Go's module cache is), runs eight prunes at
# once, again and again, and fails unless every prune succeeds and only the fresh directory is left.
set -euo pipefail

prepare() {
    local root=${1%/} key=$2
    [ -n "$root" ] || root=/
    case "$key" in
        ""|.|..|*/*|*[!A-Za-z0-9._-]*)
            echo "::error::tailscale-cache.sh: invalid cache key '$key'" >&2
            exit 2
            ;;
    esac
    local dir="$root/$key"
    mkdir -p "$root"
    local lock="$root/prune.lock"
    [ ! -L "$lock" ] || { echo "::error::tailscale-cache.sh: $lock is a symlink" >&2; exit 1; }
    exec 9>>"$lock"
    python3 -I -c 'import fcntl; fcntl.flock(9, fcntl.LOCK_EX)'
    mkdir -p "$dir/go/mod" "$dir/go/build"
    touch "$dir"
    # Go's module cache is read-only, hence the chmod before the removal: one directory at a time, chmod then rm, since
    # find's `-exec chmod {} + -exec rm {} +` runs its two batches in no set order (macOS's find ran rm first).
    local old list
    list=$(mktemp)
    trap 'rm -f "${list:-}"' RETURN
    find "$root" -mindepth 1 -maxdepth 1 -type d ! -name "$key" -mtime +7 -print0 > "$list"
    while IFS= read -r -d '' old; do
        echo "$old" >&2
        chmod -R u+w "$old"
        rm -rf "$old"
    done < "$list"
    rm -f "$list"
    list=""
    exec 9>&-
    echo "$dir"
}

selftest() {
    # Not local: the EXIT trap reads it after the function returns.
    scratch=$(mktemp -d)
    trap 'chmod -R u+w "$scratch" 2>/dev/null || true; rm -rf "$scratch"' EXIT
    local root="$scratch/root" round
    for round in 1 2 3 4 5; do
        local stale
        for stale in a b c d e f; do
            mkdir -p "$root/stale-$stale/go/mod/pkg"
            echo x > "$root/stale-$stale/go/mod/pkg/file"
            chmod -R a-w "$root/stale-$stale/go/mod"
            touch -d '10 days ago' "$root/stale-$stale" 2>/dev/null || touch -t "$(date -v-10d +%Y%m%d%H%M 2>/dev/null)" "$root/stale-$stale"
        done
        local pids=() i
        for i in 1 2 3 4 5 6 7 8; do
            bash "$0" "$root" fresh > "$scratch/out-$i" 2> "$scratch/err-$i" &
            pids+=($!)
        done
        local failed=0
        for i in "${!pids[@]}"; do
            if ! wait "${pids[$i]}"; then
                echo "selftest: round $round, prune $((i + 1)) failed: $(cat "$scratch/err-$((i + 1))")" >&2
                failed=1
            fi
        done
        [ "$failed" = 0 ] || exit 1
        local left
        left=$(cd "$root" && ls -A | grep -vx 'prune\.lock' | sort | tr '\n' ' ')
        if [ "$left" != "fresh " ]; then
            echo "selftest: round $round left '$left' in the root, not 'fresh' alone" >&2
            exit 1
        fi
        for i in 1 2 3 4 5 6 7 8; do
            if [ "$(cat "$scratch/out-$i")" != "$root/fresh" ]; then
                echo "selftest: round $round, prune $i printed '$(cat "$scratch/out-$i")', not $root/fresh" >&2
                exit 1
            fi
        done
    done
    echo "tailscale-cache: eight prunes at once, five rounds: every one succeeded and left the fresh directory alone"
}

if [ "${1:-}" = --selftest ]; then
    selftest
elif [ $# -eq 2 ]; then
    prepare "$1" "$2"
else
    echo "usage: tailscale-cache.sh <root> <key> | --selftest" >&2
    exit 2
fi
