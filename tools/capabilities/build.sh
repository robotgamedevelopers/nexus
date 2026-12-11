#!/bin/sh
# Build tools/capabilities (C++17). usage: build.sh lib|test|diff OUT | check | diff-check
set -eu

mode=${1:-check}
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
repo_root=$(CDPATH= cd -- "$here/../.." && pwd)
cpp_dir="$here/cpp"
cxx=${CXX:-c++}
ar=${AR:-ar}
flags="-std=c++17 -O2 -Wall -Wextra -Wpedantic -Wswitch-enum -Werror"
if [ -n "${CXXFLAGS:-}" ]; then
  flags="$flags $CXXFLAGS"
fi

srcs="json_mini.cpp grants.cpp hints.cpp registry.cpp"

compile_lib() {
  out=$1
  tmpdir=$(mktemp -d "${TMPDIR:-/tmp}/cap-lib.XXXXXX")
  trap 'rm -rf "$tmpdir"' EXIT
  objs=""
  for s in $srcs; do
    obj="$tmpdir/${s%.cpp}.o"
    (cd "$cpp_dir" && "$cxx" $flags -I"$cpp_dir" -c "$s" -o "$obj")
    objs="$objs $obj"
  done
  rm -f "$out"
  "$ar" rcs "$out" $objs
}

compile_test() {
  out=$1
  (cd "$cpp_dir" && "$cxx" $flags -I"$cpp_dir" -DNEXUS_REPO_ROOT="\"$repo_root\"" \
    -o "$out" $srcs tests/capabilities_test.cpp)
}

compile_diff() {
  out=$1
  (cd "$cpp_dir" && "$cxx" $flags -I"$cpp_dir" -o "$out" $srcs tests/cap_diff_tool.cpp)
}

case "$mode" in
  lib)
    out=${2:?output archive path}
    compile_lib "$out"
    ;;
  test)
    out=${2:?output test binary path}
    compile_test "$out"
    ;;
  diff)
    out=${2:?output diff tool binary path}
    compile_diff "$out"
    ;;
  check)
    tmpdir=$(mktemp -d "${TMPDIR:-/tmp}/cap-check.XXXXXX")
    trap 'rm -rf "$tmpdir"' EXIT
    compile_test "$tmpdir/capabilities_test"
    "$tmpdir/capabilities_test" "$repo_root"
    ;;
  diff-check)
    tmpdir=$(mktemp -d "${TMPDIR:-/tmp}/cap-diff.XXXXXX")
    trap 'rm -rf "$tmpdir"' EXIT
    compile_diff "$tmpdir/cap_diff_tool"
    go_bin=$(command -v go || echo "$HOME/sdk/bin/go")
    (cd "$here" && GOTOOLCHAIN=local CAP_DIFF_BIN="$tmpdir/cap_diff_tool" "$go_bin" test -v -tags diff -count=1 -run '^TestGoCppDifferential$' .)
    ;;
  *)
    echo "usage: build.sh lib|test|diff OUT | check | diff-check" >&2
    exit 2
    ;;
esac
