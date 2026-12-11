#!/bin/sh
# Build nexus-config. usage: build.sh tool|test OUT
set -eu
mode=${1:?tool or test}
out=${2:?output path}
case "$out" in
  /*) ;;
  *) out="$(pwd)/$out" ;;
esac
cd "$(dirname "$0")"
cxx=${CXX:-c++}
flags="-std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror"
srcs="json.cpp sha256.cpp capabilities.cpp schema_sql.cpp rows.cpp local.cpp inventory.cpp guard.cpp fleet_job.cpp cli.cpp"
case "$mode" in
  tool) entry=main.cpp ;;
  test) entry=tests/config_test.cpp; flags="$flags -I." ;;
  *) echo "usage: build.sh tool|test OUT" >&2; exit 2 ;;
esac

objdir=$(mktemp -d "${TMPDIR:-/tmp}/nexus-config-build.XXXXXX")
trap 'rm -rf "$objdir"' EXIT

pids=""
objs=""
i=0
for s in $srcs $entry; do
  obj="$objdir/$i.o"
  objs="$objs $obj"
  "$cxx" $flags -c "$s" -o "$obj" &
  pids="$pids $!"
  i=$((i + 1))
done
rc=0
for p in $pids; do
  wait "$p" || rc=$?
done
if [ "$rc" -ne 0 ]; then
  exit "$rc"
fi
"$cxx" $flags -o "$out" $objs
