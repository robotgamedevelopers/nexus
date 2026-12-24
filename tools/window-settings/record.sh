#!/usr/bin/env bash
# Records what v1.0.80's window takes and refuses, setting by setting, from v1.0.80 itself: gen_cases.py makes the cases
# from its shipped config and its validator's own source, answers.cpp asks its window. On Linux with clang and the
# packages of v1.0.80's window (tools/window-reference/record.sh).
#
#   record.sh <checkout of v1.0.80> <build directory> <out: tests/fixtures/v1-parity/window-settings>
set -euo pipefail
source=$(cd "${1:?usage: record.sh <v1.0.80> <build> <out>}" && pwd)
mkdir -p "${2:?}" "${3:?}"
build=$(cd "$2" && pwd)
out=$(cd "$3" && pwd)
here=$(cd "$(dirname "$0")" && pwd)
tag=6f6b54693ddc3c9c67b915225ff9129fefcf192d   # v1.0.80
[ "$(git -C "$source" rev-parse HEAD)" = "$tag" ] || { echo "record.sh: $source is not v1.0.80 ($tag)" >&2; exit 1; }

cmake -S "$source" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DNEXUS_WINDOW=ON \
    "-DCMAKE_PROJECT_nexus_INCLUDE=$here/project.cmake" > "$build/configure.log" || { tail -30 "$build/configure.log" >&2; exit 1; }
cmake --build "$build" --target window_settings_answers

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
python3 -I "$here/gen_cases.py" "$source" > "$work/cases.tsv"
shards=${SHARDS:-8}
pids=()
for ((i = 0; i < shards; ++i)); do
    mkdir -p "$work/$i"
    (cd "$work/$i" && exec "$build/window_settings_answers" "$work/cases.tsv" "$work/answers.$i" "$i" "$shards") & pids+=($!)
done
for pid in "${pids[@]}"; do wait "$pid"; done
sort -n "$work"/answers.* | cut -f2- > "$work/answers.tsv"
[ "$(wc -l < "$work/cases.tsv")" = "$(wc -l < "$work/answers.tsv")" ]
# Without the words that are the same in each, and a Starlark failure's own (v1's file names and lines are in it).
sed -i -e 's/^the window refuses it: //' -e 's/\. Nothing changed; the last good setting stays$//' -e 's/^Traceback .*/the rules failed/' "$work/answers.tsv"
paste "$work/cases.tsv" "$work/answers.tsv" > "$out/answers.tsv"
