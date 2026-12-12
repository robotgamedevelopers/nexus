#!/bin/sh
# Build nexus-sprint. usage: build.sh tool|test|walk|functional OUT
set -eu
mode=${1:?tool, test, walk or functional}
out=${2:?output path}
cd "$(dirname "$0")"
cxx=${CXX:-c++}
flags="-std=c++17 -O2 -Wall -Wextra -Wpedantic -Wswitch-enum -Werror"
srcs="json.cpp hints.cpp shape.cpp sprint.cpp"
case "$mode" in
  tool) "$cxx" $flags -o "$out" $srcs main.cpp ;;
  test) "$cxx" $flags -o "$out" $srcs sprint_test.cpp ;;
  walk) "$cxx" $flags -o "$out" $srcs sprint_walk.cpp ;;
  functional) "$cxx" $flags -o "$out" $srcs sprint_functional_test.cpp ;;
  *) echo "usage: build.sh tool|test|walk|functional OUT" >&2; exit 2 ;;
esac
