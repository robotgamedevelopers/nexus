#!/bin/sh
# Build nova-cairn. usage: build.sh tool|test OUT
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
srcs="util.cpp store.cpp memory.cpp verify.cpp selftalk.cpp call.cpp cli.cpp"
case "$mode" in
  tool) "$cxx" $flags -o "$out" $srcs main.cpp ;;
  test) "$cxx" $flags -pthread -I. -o "$out" $srcs tests/cairn_test.cpp ;;
  *) echo "usage: build.sh tool|test OUT" >&2; exit 2 ;;
esac
