#!/bin/sh
# Build nexus-sprint. usage: build.sh tool|test|walk OUT
set -eu
mode=${1:?tool, test or walk}
out=${2:?output path}
cd "$(dirname "$0")"
cxx=${CXX:-c++}
flags="-std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror"
srcs="json.cpp hints.cpp shape.cpp sprint.cpp"
case "$mode" in
  tool) "$cxx" $flags -o "$out" $srcs main.cpp ;;
  test) "$cxx" $flags -o "$out" $srcs sprint_test.cpp ;;
  walk) "$cxx" $flags -o "$out" $srcs sprint_walk.cpp ;;
  *) echo "usage: build.sh tool|test|walk OUT" >&2; exit 2 ;;
esac
