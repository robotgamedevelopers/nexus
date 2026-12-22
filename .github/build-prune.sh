#!/usr/bin/env bash
# build-prune.sh <root> <name>: a runner's kept build directories, capped by use. Marks <root>/<name> (and
# <root>/cargo-target-<name>, fleet-build's cargo target beside it) as used now, then removes every other directory of
# <root> unused for more than NEXUS_BUILD_KEEP_DAYS days (the runner's environment; 1 to 3650, anything else is 2).
# Called at the start of every job that keeps a build directory: fleet-build ($RUNNER_WORKSPACE/v1-build) and
# .github/v2-build-env.sh ($RUNNER_WORKSPACE/v2-build).
#
# Why: one build directory per job name per runner, kept forever. Job names come and go with the workflows (game-*,
# models, v2-models, the 12-11 v2-build tree), so a runner kept every name it ever ran: amd-1/2/3's nexus runners held
# 40-66 GB each on 2026-12-22 (v2-models 13-24 GB, v2-unified-linux-* 7 GB each), names last run days before among
# them, on disks at 76-84% used. A name still in use is run within the days, and keeps its directory.
#
# When a directory was last used. main's fleet-build shares $RUNNER_WORKSPACE/v1-build and never runs this script,
# and a build does not change its directory's own time, so the directory's time alone is not its use. Every
# fleet-build job, main's included, writes <name>/.nexus-ci-runner and <name>/.nexus-ci-times at its start: a build
# directory's last use is the newest of its own time and those two files'. A cargo-target-<name> is used whenever
# <name> is (cargo does not change the target directory's own time either): while <name> is there, it goes only with
# <name>; alone, by its own time.
#
# <root> is this runner's own ($RUNNER_WORKSPACE is per runner, and a runner runs one job at a time), so no other job
# prunes it meanwhile. Symbolic links are never followed or removed (find -type d without -L). A pruned directory is
# first renamed to <root>/.pruned.<name>.<pid> (instant, same file system), then removed in the background, so the job
# does not wait for tens of GB to be deleted (its legs have 2 minutes): one remover per root at a time (its pid in
# <root>/.pruned.pid), at nice 19 and, on Linux, idle I/O, beside the builds; detached from the job (RUNNER_TRACKING_ID
# cleared, so the runner's end-of-job process cleanup leaves it). It removes every .pruned.* there until none is left,
# so one cut off, or one a running remover started before, is removed by the next job's.
# Everything it prints goes to stderr (v2-build-env.sh's stdout is eval'd).
#
# build-prune.sh --selftest: planted directories, pruned in the foreground (only the self-test can ask for that):
# stale, legacy, read-only, cut-off and spaced names go; the current, fresh, main-style (old directory, fresh marker
# files) and old cargo targets of fresh builds stay; a symbolic link and what it points to stay; a huge or malformed
# NEXUS_BUILD_KEEP_DAYS falls back to 2; a longer keep keeps them; a tree that will not go is skipped and the trees after
# it removed; a pid file naming a live process that is not a remover is ignored, one naming a remover respected; a name
# that is not plain is refused.
set -euo pipefail
FOREGROUND=0

keep_days() {
  local d=${NEXUS_BUILD_KEEP_DAYS:-}
  # 1 to 3650 only: a huge value overflowed $((days * 1440)) to a negative number, and find -mmin +-N matched everything.
  if [[ "$d" =~ ^[1-9][0-9]{0,3}$ ]] && [ "$d" -le 3650 ]; then echo "$d"; else echo 2; fi
}

# fresh <dir> <minutes>: true when the build directory was used within the minutes (the header says what counts).
fresh() {
  [ -n "$(find "$1" "$1/.nexus-ci-runner" "$1/.nexus-ci-times" -maxdepth 0 -mmin "-$2" 2>/dev/null)" ]
}

remove_all() {  # removes every <root>/.pruned.* until none is left; a read-only file inside needs chmod first
  local root=$1 d gone
  while :; do
    gone=0
    for d in "$root"/.pruned.*; do
      [ -d "$d" ] && [ ! -L "$d" ] || continue
      rm -rf "$d" 2>/dev/null || { chmod -R u+w "$d" 2>/dev/null || true; rm -rf "$d" 2>/dev/null || true; }
      # A tree that will not go (an immutable file, another login's files) is skipped, never a stop for the rest.
      [ -e "$d" ] || gone=1
    done
    # Another pass only when this one removed something (a job may have renamed more meanwhile).
    [ "$gone" = 1 ] || return 0
  done
}

# is_remover <pid>: a live process that is a remover of this script (a stale pid file can name a reused pid).
is_remover() {
  kill -0 "$1" 2>/dev/null && grep -q 'build-prune.sh --remove' <<< "$(ps -o command= -p "$1" 2>/dev/null)"
}

remover() {  # the background remover: one per root
  local root=$1 pidf="$1/.pruned.pid" pid
  if [ -f "$pidf" ] && read -r pid < "$pidf" 2>/dev/null && [[ "$pid" =~ ^[0-9]+$ ]] && is_remover "$pid"; then
    return 0
  fi
  echo "$$" > "$pidf"
  remove_all "$root"
  rm -f "$pidf"
}

prune() {
  local root=$1 name=$2 days mins old base build pruned=()
  case "$name" in "" | *[!A-Za-z0-9._-]* | .*) echo "::error::build-prune.sh: '$name' is not a plain directory name" >&2; exit 1 ;; esac
  [ -d "$root" ] || return 0
  days=$(keep_days)
  mins=$((days * 1440))
  touch "$root/$name"
  [ ! -d "$root/cargo-target-$name" ] || touch "$root/cargo-target-$name"
  while IFS= read -r -d '' old; do
    base=${old##*/}
    case "$base" in .pruned.*) continue ;; esac
    case "$base" in
      cargo-target-*)
        build="$root/${base#cargo-target-}"
        if [ -d "$build" ] && [ ! -L "$build" ]; then
          # Goes with its build directory, when that goes; never by its own time.
          fresh "$build" "$mins" && continue
        else
          [ -z "$(find "$old" -maxdepth 0 -mmin "-$mins" 2>/dev/null)" ] || continue
        fi
        ;;
      *) fresh "$old" "$mins" && continue ;;
    esac
    echo "build-prune: $base unused for over $days days: removing it" >&2
    if mv -f "$old" "$root/.pruned.$base.$$"; then pruned+=("$base"); fi
  done < <(find "$root" -mindepth 1 -maxdepth 1 -type d ! -name "$name" ! -name "cargo-target-$name" -print0)
  local trash=0
  for old in "$root"/.pruned.*; do [ -d "$old" ] && [ ! -L "$old" ] && trash=1; done
  if [ "$trash" = 1 ]; then
    if [ "$FOREGROUND" = 1 ]; then
      remove_all "$root"
    else
      local pre=(nice -n 19)
      command -v ionice >/dev/null 2>&1 && pre+=(ionice -c3 -t)
      ( trap '' HUP; RUNNER_TRACKING_ID='' nohup "${pre[@]}" bash "$0" --remove "$root" </dev/null >/dev/null 2>&1 & )
    fi
  fi
  [ ${#pruned[@]} -eq 0 ] || echo "build-prune: removed ${#pruned[@]} from $root: ${pruned[*]}" >&2
}

selftest() {
  scratch=$(mktemp -d)
  trap 'chmod -R u+w "$scratch" 2>/dev/null || true; rm -rf "$scratch"' EXIT
  local root="$scratch/v1-build" d left want bad=0
  old() { touch -h -d '5 days ago' "$1" 2>/dev/null || touch -h -t "$(date -v-5d +%Y%m%d%H%M)" "$1"; }
  # run <keep days> <name>: one prune in the foreground, in a subshell (prune exits on a refusal)
  run() { ( FOREGROUND=1; export NEXUS_BUILD_KEEP_DAYS=$1; prune "$root" "$2" ) 2>> "$scratch/err"; }
  listing() { (cd "$root" && find . -mindepth 1 -maxdepth 1 -print | sed 's|^\./||' | LC_ALL=C sort | tr '\n' '|'); }
  plant() {
    rm -rf "$root"; mkdir -p "$root" "$scratch/outside"
    echo keep > "$scratch/outside/file"
    for d in current cargo-target-current fresh cargo-target-fresh stale cargo-target-stale legacy readonly \
      "old name" mainstyle cargo-target-mainstyle cargo-target-orphan; do
      mkdir -p "$root/$d/sub"; echo x > "$root/$d/sub/file"
    done
    mkdir -p "$root/.pruned.cutoff.1/sub"; echo x > "$root/.pruned.cutoff.1/sub/file"
    chmod -R a-w "$root/readonly/sub"
    # main's fleet-build: an old directory whose marker files a job wrote just now; its cargo target old.
    echo runner > "$root/mainstyle/.nexus-ci-runner"; : > "$root/mainstyle/.nexus-ci-times"
    ln -s "$scratch/outside" "$root/link"
    # This job's own are old too (a name not run for days that runs again): never pruned.
    for d in current cargo-target-current stale cargo-target-stale legacy readonly "old name" mainstyle \
      cargo-target-mainstyle cargo-target-orphan cargo-target-fresh; do old "$root/$d"; done
    old "$root/link"
  }
  want="cargo-target-current|cargo-target-fresh|cargo-target-mainstyle|current|fresh|link|mainstyle|"
  check() {  # check <what> <want>
    left=$(listing)
    if [ "$left" != "$2" ]; then
      echo "build-prune selftest: $1 left '$left', want '$2'" >&2; cat "$scratch/err" >&2; bad=1
    fi
  }
  plant; run 2 current; check "a 2-day keep" "$want"
  [ "$(cat "$scratch/outside/file" 2>/dev/null)" = keep ] || { echo "build-prune selftest: the link's target was touched" >&2; bad=1; }
  [ -z "$(find "$root/current" -maxdepth 0 -mmin +60)" ] || { echo "build-prune selftest: current not marked used now" >&2; bad=1; }
  # A huge, negative, zero or malformed keep falls back to 2 (99999999999999999 * 1440 overflowed and matched all).
  for d in 99999999999999999 3651 0 -5 abc 07 ""; do plant; run "$d" current; check "NEXUS_BUILD_KEEP_DAYS='$d'" "$want"; done
  # A longer keep keeps them: nothing here is over 9 days unused.
  plant; run 9 current
  check "NEXUS_BUILD_KEEP_DAYS=9" "cargo-target-current|cargo-target-fresh|cargo-target-mainstyle|cargo-target-orphan|cargo-target-stale|current|fresh|legacy|link|mainstyle|old name|readonly|stale|"
  # One tree that will not go (rm stubbed to fail on it) never stops the removal of the trees after it.
  chmod -R u+w "$root"; rm -rf "$root"; mkdir -p "$root/.pruned.a-stuck/x" "$root/.pruned.b-ok/x"
  ( rm() { case "$*" in *a-stuck*) return 1 ;; *) command rm "$@" ;; esac; }; remove_all "$root" ) 2>> "$scratch/err"
  left=$(listing); [ "$left" = ".pruned.a-stuck|" ] || { echo "build-prune selftest: with a stuck tree first, left '$left'" >&2; bad=1; }
  command rm -rf "$root/.pruned.a-stuck"
  # A pid file naming a live process that is not a remover (a reused pid) does not stop removal; one naming a live
  # remover does.
  mkdir -p "$root/.pruned.c/x"; sleep 60 & local other=$!
  echo "$other" > "$root/.pruned.pid"
  ( remover "$root" ) 2>> "$scratch/err"
  left=$(listing); [ "$left" = "" ] || { echo "build-prune selftest: a pid file naming a non-remover left '$left'" >&2; bad=1; }
  kill "$other" 2>/dev/null || true; wait "$other" 2>/dev/null || true
  mkdir -p "$root/.pruned.d/x"; bash -c 'exec -a "bash build-prune.sh --remove x" sleep 60' & other=$!
  sleep 0.3; echo "$other" > "$root/.pruned.pid"
  ( remover "$root" ) 2>> "$scratch/err"
  left=$(listing); [ "$left" = ".pruned.d|.pruned.pid|" ] || { echo "build-prune selftest: a live remover's pid file left '$left', want the tree kept for it" >&2; bad=1; }
  kill "$other" 2>/dev/null || true; wait "$other" 2>/dev/null || true
  # The planted refusal: a name that is not a plain directory name is refused.
  if run 2 ../escape; then echo "build-prune selftest: the name ../escape was accepted" >&2; bad=1; fi
  [ "$bad" = 0 ] || exit 1
  echo "build-prune: stale, legacy, read-only, spaced, orphan-target and cut-off directories pruned; current, fresh, main-style and fresh builds' old targets kept; a link and its target kept; huge or malformed keeps fall back to 2; a longer keep kept them; a stuck tree skipped, not a stop; a reused pid ignored, a live remover respected; ../escape refused"
}

case "${1:-}" in
  --selftest) selftest ;;
  --remove) [ $# -eq 2 ] || exit 2; remover "$2" ;;
  *)
    [ $# -eq 2 ] || { echo "usage: build-prune.sh <root> <name> | --selftest" >&2; exit 2; }
    prune "$1" "$2"
    ;;
esac
