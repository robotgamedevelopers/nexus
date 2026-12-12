#!/usr/bin/env bash
# The S3/S9 reload bench, strict, on a quiet machine: the 100 ms bar (docs/design/nexus-2.md, "The 100 ms bar";
# nexus-2-layers.md A13) as one window of 101 reloads per leg, pinned to one core, median under 100 ms and p95 under
# 200 ms, with no best-of-windows leniency (the per-pull-request game_views_reload_bench has that, views_bench.cpp says
# why). The budget is the product's and is never raised.
#
# It measures only a quiet machine: a reading taken while the runner's host is loaded measures the host, not the code
# (2026-12-11: unchanged code read 34 to 143 ms median on intel at load 77 on 16 cores, about 50 ms on quieter hosts).
# So `gate` waits for the 1-minute load per online core to be at or under GAME_VIEWS_QUIET_MAX_LOAD (default 0.5: half
# the cores idle on average, so the pinned core is rarely shared), checking every GAME_VIEWS_QUIET_POLL_S seconds (30)
# up to GAME_VIEWS_QUIET_CHECKS times (20, so 10 minutes). It never fails: it writes quiet=true or quiet=false to
# $GITHUB_OUTPUT, and on false says "not measured" with the load it saw, so the run step is skipped, not red. A busy
# machine is not a verdict on the code either way. The bounded wait is not a time limit on a test: it decides whether
# to measure at all, and it keeps the runner from being held while the fleet stays busy.
#
#   bash .github/game-views-quiet-bench.sh gate
#   bash .github/game-views-quiet-bench.sh run <build-dir> <repo-root>
set -euo pipefail

load_per_core() {
  local load cpus
  if [ -r /proc/loadavg ]; then
    load=$(cut -d' ' -f1 /proc/loadavg)
    cpus=$(getconf _NPROCESSORS_ONLN)
  else
    load=$(sysctl -n vm.loadavg | awk '{print $2}')
    cpus=$(sysctl -n hw.ncpu)
  fi
  awk -v l="$load" -v c="$cpus" 'BEGIN { printf "%.3f %s %s\n", l / c, l, c }'
}

case "${1:-}" in
  gate)
    max=${GAME_VIEWS_QUIET_MAX_LOAD:-0.5}
    poll=${GAME_VIEWS_QUIET_POLL_S:-30}
    checks=${GAME_VIEWS_QUIET_CHECKS:-20}
    out=${GITHUB_OUTPUT:-/dev/null}
    echo "host: $(hostname) up $(uptime)"
    for ((i = 1; i <= checks; i++)); do
      read -r per load cpus < <(load_per_core)
      echo "check $i/$checks: load $load on $cpus cores, $per per core (quiet at <= $max)"
      if awk -v p="$per" -v m="$max" 'BEGIN { exit !(p <= m) }'; then
        echo "quiet=true" >> "$out"
        exit 0
      fi
      if [ "$i" -lt "$checks" ]; then sleep "$poll"; fi
    done
    echo "quiet=false" >> "$out"
    echo "::warning title=game-views quiet bench not measured::$(hostname) stayed above $max load per core ($per at the last of $checks checks, $poll s apart): the strict bench did not run; this is not a verdict on the code"
    ;;
  run)
    build=${2:?build directory}
    root=${3:?repo root}
    bench="$build/tests/nexus_game_views_bench"
    [ -x "$bench" ] || { echo "::error::no $bench: build the nexus_game_views_bench target first"; exit 1; }
    read -r per load cpus < <(load_per_core)
    echo "host: $(hostname) up $(uptime); load per core at the start: $per"
    work=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/views-quiet.XXXXXX")
    trap 'rm -rf "$work"' EXIT
    # The bench pins itself to the core it starts on (sched_setaffinity); taskset is not needed on top.
    (cd "$work" && "$bench" --root "$root" --iters 101 --windows 1)
    ;;
  *)
    sed -n '2,17p' "$0" >&2
    exit 2
    ;;
esac
