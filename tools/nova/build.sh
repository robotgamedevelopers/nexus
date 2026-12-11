#!/bin/sh
# Build nexus-nova. usage: build.sh tool|test OUT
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
srcs="json.cpp path_util.cpp capabilities.cpp args.cpp wall.cpp roots.cpp record.cpp nova.cpp"
case "$mode" in
  tool) "$cxx" $flags -o "$out" $srcs main.cpp ;;
  test) "$cxx" $flags -I. -o "$out" $srcs tests/nova_test.cpp ;;
  *) echo "usage: build.sh tool|test OUT" >&2; exit 2 ;;
esac
