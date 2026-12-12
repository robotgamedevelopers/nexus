#!/usr/bin/env bash
# Builds what a selection of tests runs, and nothing else: the CI jobs that run a selection other than a tier (each
# model shard) build from it, so a shard can never miss a program its tests start (cmake/tiers.cmake writes
# test-targets.txt, every test with the targets it runs, at the end of the configure).
#
#   bash .github/build-tests.sh <build-dir> <ctest selection...>   e.g. -L '^model$' -R '^tlc_link_' -E '^tlc_link_tabs$'
#   bash .github/build-tests.sh --list <build-dir> <ctest selection...>   prints the targets, one a line, builds nothing
#   bash .github/build-tests.sh --pack <tar> <build-dir> <ctest selection...>   puts the files those targets made (paths
#                                         relative to the build directory, from target-files.txt) in <tar> (zstd when it
#                                         ends .tar.zst), builds nothing
#
# Builds with $JOBS parallel jobs (all cores when unset). Fails when the selection names no test, when a selected test
# has no line in test-targets.txt (a configure from before it, or a test registered outside the wrapper), or when the
# build fails; a selection whose tests run no program of this build builds nothing and says so. Runs under macOS's
# bash 3.2 too.
set -euo pipefail
mode=build
tar=""
case "${1-}" in
  --list) mode=list; shift ;;
  --pack) mode=pack; tar=$2; shift 2 ;;
esac
dir=$1
shift
table="$dir/test-targets.txt"
if [ ! -f "$table" ]; then
  echo "::error::no $table: configure $dir first (cmake/tiers.cmake writes it)"
  exit 1
fi
selected=$(ctest --test-dir "$dir" -N "$@" | sed -n 's/^ *Test *#[0-9]*: //p')
if [ -z "$selected" ]; then
  echo "::error::the selection ($*) names no test in $dir"
  exit 1
fi
count=$(printf '%s\n' "$selected" | wc -l | tr -d ' ')
# Each selected test's targets; a test with no line in the table is printed as "MISSING <test>".
found=$(printf '%s\n' "$selected" | awk 'NR == FNR { line[$1] = $0; next }
  !($1 in line) { print "MISSING " $1; next }
  { n = split(line[$1], f, " "); for (i = 2; i <= n; i++) print f[i] }' "$table" -)
missing=$(printf '%s\n' "$found" | sed -n 's/^MISSING //p')
if [ -n "$missing" ]; then
  echo "::error::no line in $table for: $(echo $missing): cmake/tiers.cmake did not see them"
  exit 1
fi
targets=$(printf '%s\n' "$found" | sed '/^$/d' | sort -u | tr '\n' ' ')
if [ "$mode" = list ]; then
  # shellcheck disable=SC2086 # one word per target
  printf '%s\n' $targets
  exit 0
fi
if [ "$mode" = pack ]; then
  files="$dir/target-files.txt"
  if [ ! -f "$files" ]; then echo "::error::no $files: configure $dir first (cmake/tiers.cmake writes it)"; exit 1; fi
  abs=$(cd "$dir" && pwd -P)
  paths=$(printf '%s\n' $targets | awk 'NR == FNR { file[$1] = substr($0, length($1) + 2); next }
    $1 == "" { next }
    !($1 in file) { print "MISSING " $1; next }
    file[$1] == "-" { print "NOFILE " $1; next }
    { print file[$1] }' "$files" -)
  bad=$(printf '%s\n' "$paths" | sed -n 's/^\(MISSING\|NOFILE\) //p')
  if [ -n "$bad" ]; then
    echo "::error::these targets make no one file to hand on, or are missing from $files: $(echo $bad)"
    exit 1
  fi
  rel=()
  while IFS= read -r path; do
    [ -n "$path" ] || continue
    if [ ! -f "$path" ]; then echo "::error::$path was not built"; exit 1; fi
    real=$(cd "$(dirname "$path")" && pwd -P)/$(basename "$path")
    case "$real" in "$abs"/*) ;; *) echo "::error::$path is outside $dir"; exit 1 ;; esac
    rel+=("${real#"$abs"/}")
  done <<< "$paths"
  if [ "${#rel[@]}" -eq 0 ]; then
    stage=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/pack.XXXXXX")
    trap 'rm -rf "${stage:-}"' EXIT
    case "$tar" in
      *.tar.zst) tar -C "$stage" -cf - . | zstd -q -T0 -12 --long=28 -f -o "$tar" ;;
      *) tar -C "$stage" -cf "$tar" . ;;
    esac
    rm -rf "$stage"
    stage=""
    echo "packed 0 programs into $tar ($(du -h "$tar" | cut -f1))"
    exit 0
  fi
  case "$tar" in
    *.tar.zst)
      # What an artifact carries: a copy of each program with its symbol table stripped (an ELF program; the tests never
      # read symbols), packed with zstd, so it is small to send and quick to fetch. The programs share most of their code
      # (the same libraries linked into each), so a long window (--long=28) finds it again across them: 33 MB at level
      # 12 where level 6 without it made 71 MB (the model programs, 2026-12-01; 2 s on two threads), and the model jobs'
      # download of it, 11 to 17 s on average and up to 64 s with every slice fetching at once, carries half as much. A
      # reader decompresses with the same --long=28.
      stage=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/pack.XXXXXX")
      trap 'rm -rf "${stage:-}"' EXIT
      for path in "${rel[@]}"; do
        mkdir -p "$stage/$(dirname "$path")"
        cp -p "$abs/$path" "$stage/$path"
        if [ "$(head -c 4 "$stage/$path" | od -An -c | tr -d ' ')" = '177ELF' ]; then strip --strip-all "$stage/$path"; fi
      done
      tar -C "$stage" -cf - "${rel[@]}" | zstd -q -T0 -12 --long=28 -f -o "$tar"
      rm -rf "$stage"
      stage="" ;;
    *) tar -C "$abs" -cf "$tar" "${rel[@]}" ;;
  esac
  echo "packed ${#rel[@]} programs into $tar ($(du -h "$tar" | cut -f1))"
  exit 0
fi
if [ -z "${targets// /}" ]; then
  echo "$count tests selected; they run no program of this build, so nothing is built"
  exit 0
fi
echo "$count tests selected; building what they run: $targets"
# shellcheck disable=SC2086 # one word per target
cmake --build "$dir" --parallel "${JOBS:-$(getconf _NPROCESSORS_ONLN)}" --target $targets
