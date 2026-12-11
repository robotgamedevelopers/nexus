#!/usr/bin/env bash
set -euo pipefail

script_dir=$(cd "$(dirname "$0")" && pwd)
build_dir=${BUILD_DIR:-"$script_dir/build"}
gen_args=()
if command -v ninja >/dev/null 2>&1; then
    gen_args+=(-G Ninja)
fi
cc_args=()
if [ -n "${CXX:-}" ]; then
    cc_args+=("-DCMAKE_CXX_COMPILER=$CXX")
fi
if [ -n "${CC:-}" ]; then
    cc_args+=("-DCMAKE_C_COMPILER=$CC")
fi

cmake -S "$script_dir" -B "$build_dir" "${gen_args[@]}" -DCMAKE_BUILD_TYPE=Release "${cc_args[@]}"
cmake --build "$build_dir" --parallel
ctest --test-dir "$build_dir" --output-on-failure
