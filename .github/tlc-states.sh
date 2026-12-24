#!/usr/bin/env bash
# Keeps TLC's states from filling a runner's disk when a run of the model checks is cut (nightly.yml, v2-models).
#
#   tlc-states.sh run <group-file> <command ...>   runs the command in a process group of its own, writes the group's id
#                                                  to <group-file>, and returns the command's exit status
#   tlc-states.sh clean <build-dir> [<group-file>] ends that group if it still runs, then removes every
#                                                  work/<check>/states directory under <build-dir>
#
# A check's tlc.cmake removes its own states when TLC ends. A cancelled job ends the step's shell alone: ctest and java
# go on writing until the runner's own cleanup, which comes after the job's last step. So clean ends them first.
set -euo pipefail
verb=${1:?run or clean}; shift
case "$verb" in
  run)
    file=${1:?a group file}; shift
    # setsid makes the shell a group leader, so its pid is the group's id; exec keeps it.
    exec setsid --wait bash -c 'echo $$ > "$1"; shift; exec "$@"' tlc-group "$file" "$@"
    ;;
  clean)
    build=${1:?a build directory}; file=${2:-}
    if [ -n "$file" ] && [ -s "$file" ]; then
      group=$(cat "$file")
      case "$group" in ''|*[!0-9]*|0|1) echo "tlc-states.sh: $file holds no group id" >&2; exit 1;; esac
      for signal in TERM KILL; do
        kill -0 -- "-$group" 2>/dev/null || break
        echo "tlc-states.sh: the checks (group $group) still run: $signal"
        kill "-$signal" -- "-$group" 2>/dev/null || true
        for _ in $(seq 1 50); do kill -0 -- "-$group" 2>/dev/null || break; sleep 0.2; done
      done
      if kill -0 -- "-$group" 2>/dev/null; then echo "::error::the checks (group $group) did not end"; exit 1; fi
      rm -f "$file"
    fi
    [ -d "$build" ] || exit 0
    find "$build" -type d -path '*/work/*/states' -prune -print -exec rm -rf {} +
    ;;
  *) echo "tlc-states.sh: run or clean, not $verb" >&2; exit 2 ;;
esac
