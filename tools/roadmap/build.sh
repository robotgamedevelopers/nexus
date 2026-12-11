#!/bin/sh
# Build nova-roadmap. usage: build.sh tool|test OUT
set -eu
mode=${1:?tool or test}
out=${2:?output path}
cd "$(dirname "$0")"
cxx=${CXX:-c++}
flags="-std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror"
srcs="sexp.cpp roadmap.cpp cli.cpp"
case "$mode" in
  tool) "$cxx" $flags -o "$out" $srcs main.cpp ;;
  test) "$cxx" $flags -o "$out" $srcs roadmap_test.cpp -lz ;;
  *) echo "usage: build.sh tool|test OUT" >&2; exit 2 ;;
esac
