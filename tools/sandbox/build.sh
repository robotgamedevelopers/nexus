#!/bin/sh
# Build nova-sandbox. usage: build.sh tool|test|functional OUT
set -eu
mode=${1:?tool, test, or functional}
out=${2:?output path}
cd "$(dirname "$0")"
cxx=${CXX:-c++}
flags="-std=c++17 -O2 -Wall -Wextra -Wpedantic -Wswitch-enum -Werror -pthread ${CXXFLAGS:-}"
srcs="outer.cpp spec.cpp rules.cpp bpf.cpp profile.cpp closefds.cpp wall.cpp supervise.cpp probe.cpp cli.cpp"
case "$mode" in
  tool) "$cxx" $flags -o "$out" $srcs main.cpp ;;
  test) "$cxx" $flags -o "$out" $srcs sandbox_test.cpp ;;
  functional) "$cxx" $flags -o "$out" $srcs functional_test.cpp ;;
  *) echo "usage: build.sh tool|test|functional OUT" >&2; exit 2 ;;
esac
