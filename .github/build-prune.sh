#!/usr/bin/env bash
# build-prune.sh <root> <name>: a runner's kept build directories, capped by use. Marks <root>/<name> (and
# <root>/cargo-target-<name>, fleet-build's cargo target beside it) as used now (a directory's own time is its last use),
# then removes every other directory of <root> unused for more than NEXUS_BUILD_KEEP_DAYS days (the runner's
# environment; 2 when unset, empty or not a positive integer). Called at the start of every job that keeps a build
# directory: fleet-build ($RUNNER_WORKSPACE/v1-build) and .github/v2-build-env.sh ($RUNNER_WORKSPACE/v2-build).
#
# Why: one build directory per job name per runner, kept forever. Job names come and go with the workflows (game-*,
# models, v2-models, the 12-11 v2-build tree), so a runner kept every name it ever ran: amd-1/2/3's nexus runners held
# 40-66 GB each on 2026-12-22 (v2-models 13-24 GB, v2-unified-linux-* 7 GB each), names last run days before among
# them, on disks at 76-84% used. A name still in use is run within the days, and keeps its directory.
#
# <root> is this runner's own ($RUNNER_WORKSPACE is per runner, and a runner runs one job at a time), so no other job
# prunes it meanwhile. A pruned directory is first renamed to <root>/.pruned.<name>.<pid> (instant, same file system),
# then removed in the background, so the job does not wait for tens of GB to be deleted (its legs have 2 minutes). The
# background removal is detached from the job (RUNNER_TRACKING_ID cleared, so the runner's end-of-job process cleanup
# leaves it); one cut off anyway leaves a .pruned.* directory, which the next job's prune removes.
# Everything it prints goes to stderr (v2-build-env.sh's stdout is eval'd).
#
# build-prune.sh --selftest: plants fresh and stale directories (one read-only inside), prunes, and fails unless exactly
# the stale ones and leftover .pruned.* directories are gone.
set -euo pipefail

keep_days() {
  case "${NEXUS_BUILD_KEEP_DAYS:-}" in
    "" | *[!0-9]* | 0*) echo 2 ;;
    *) echo "$NEXUS_BUILD_KEEP_DAYS" ;;
  esac
}

remove() {  # remove <dir>...: a read-only file inside (a Go module cache) needs its directory made writable first
  local d
  for d in "$@"; do
    [ -e "$d" ] || continue
    rm -rf "$d" 2>/dev/null || { chmod -R u+w "$d" 2>/dev/null || true; rm -rf "$d" 2>/dev/null || true; }
  done
}

prune() {
  local root=$1 name=$2 days old base pruned=()
  case "$name" in "" | *[!A-Za-z0-9._-]* | .*) echo "::error::build-prune.sh: '$name' is not a plain directory name" >&2; exit 1 ;; esac
  [ -d "$root" ] || return 0
  days=$(keep_days)
  touch "$root/$name"
  [ ! -d "$root/cargo-target-$name" ] || touch "$root/cargo-target-$name"
  while IFS= read -r -d '' old; do
    base=${old##*/}
    case "$base" in .pruned.*) continue ;; esac
    echo "build-prune: $base unused for over $days days: removing it" >&2
    if mv -f "$old" "$root/.pruned.$base.$$"; then pruned+=("$base"); fi
  done < <(find "$root" -mindepth 1 -maxdepth 1 -type d ! -name "$name" ! -name "cargo-target-$name" \
    -mmin "+$((days * 1440))" -print0)
  # Every .pruned.* directory goes: this job's and any a cut-off removal left.
  local trash=()
  for old in "$root"/.pruned.*; do [ -d "$old" ] && trash+=("$old"); done
  [ ${#trash[@]} -gt 0 ] || return 0
  if [ "${BUILD_PRUNE_FOREGROUND:-}" = 1 ]; then
    remove "${trash[@]}"
  else
    ( trap '' HUP; RUNNER_TRACKING_ID='' nohup bash "$0" --remove "${trash[@]}" </dev/null >/dev/null 2>&1 & )
  fi
  [ ${#pruned[@]} -eq 0 ] || echo "build-prune: removed ${#pruned[@]} from $root: ${pruned[*]}" >&2
}

selftest() {
  scratch=$(mktemp -d)
  trap 'chmod -R u+w "$scratch" 2>/dev/null || true; rm -rf "$scratch"' EXIT
  local root="$scratch/v1-build" d
  old() { touch -d '5 days ago' "$1" 2>/dev/null || touch -t "$(date -v-5d +%Y%m%d%H%M)" "$1"; }
  for d in current cargo-target-current fresh cargo-target-fresh stale cargo-target-stale legacy readonly; do
    mkdir -p "$root/$d/sub"; echo x > "$root/$d/sub/file"
  done
  mkdir -p "$root/.pruned.cutoff.1/sub"; echo x > "$root/.pruned.cutoff.1/sub/file"
  chmod -R a-w "$root/readonly/sub"
  # current's own directories are old too (a name not run for days that runs again): this job's are never pruned.
  for d in current cargo-target-current stale cargo-target-stale legacy readonly; do old "$root/$d"; done
  BUILD_PRUNE_FOREGROUND=1 NEXUS_BUILD_KEEP_DAYS=2 bash "$0" "$root" current 2> "$scratch/err"
  local left
  left=$(cd "$root" && ls -A | sort | tr '\n' ' ')
  if [ "$left" != "cargo-target-current cargo-target-fresh current fresh " ]; then
    echo "build-prune selftest: left '$left', not the current and fresh directories alone" >&2; cat "$scratch/err" >&2
    exit 1
  fi
  if [ -n "$(find "$root/current" -maxdepth 0 -mmin +60)" ]; then
    echo "build-prune selftest: the current directory was not marked as used now" >&2; exit 1
  fi
  # A longer keep keeps them: nothing here is over 9 days unused.
  for d in stale legacy; do mkdir -p "$root/$d"; old "$root/$d"; done
  BUILD_PRUNE_FOREGROUND=1 NEXUS_BUILD_KEEP_DAYS=9 bash "$0" "$root" current 2>/dev/null
  left=$(cd "$root" && ls -A | sort | tr '\n' ' ')
  if [ "$left" != "cargo-target-current cargo-target-fresh current fresh legacy stale " ]; then
    echo "build-prune selftest: NEXUS_BUILD_KEEP_DAYS=9 left '$left': it pruned directories 5 days unused" >&2; exit 1
  fi
  # The planted refusal: a name that is not a plain directory name is refused.
  if bash "$0" "$root" ../escape 2>/dev/null; then
    echo "build-prune selftest: the name ../escape was accepted" >&2; exit 1
  fi
  echo "build-prune: stale, legacy, read-only and cut-off directories pruned; current and fresh kept; a longer keep kept them; ../escape refused"
}

case "${1:-}" in
  --selftest) selftest ;;
  --remove) shift; remove "$@" ;;
  *)
    [ $# -eq 2 ] || { echo "usage: build-prune.sh <root> <name> | --selftest" >&2; exit 2; }
    prune "$1" "$2"
    ;;
esac
