#!/usr/bin/env bash
# Run one Linux PR lane. Each layer has its own standalone fleet build directory.
set -euo pipefail
layer=${1:?expected a recovery layer}
case "$layer" in
  jobs)    option=NEXUS_APP_JOBS ;;
  store)   option=APP_STORE ;;
  sync)    option=APP_SYNC ;;
  bus)     option=NEXUS_APP_BUS ;;
  drivers) option=APP_DRIVERS ;;
  broker)  option=NEXUS_APP ;;
  *) echo "Unknown recovery layer: $layer" >&2; exit 2 ;;
esac
src=app/$layer
if [[ "$layer" == broker ]]; then src=app; fi
build=${NEXUS_BUILD:?set a layer-specific build directory}
cmake -S "$src" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
    "-D${option}_TESTS=ON" "-D${option}_MODELS=ON"

# Model tests invoke cmake -P, so discovery works before compiling the walks.
# Keep this pipeline in the main shell so discovery failures stop the job.
ctest --test-dir "$build" -L '^model$' --show-only=json-v1 |
    python3 .github/recovery-models.py "$layer" > "$build/recovery-plan.txt"
mapfile -t plan < "$build/recovery-plan.txt"
cmake --build "$build" --parallel "${JOBS:?set build parallelism}" --target "${plan[@]:1}"

# cache-warm populates this directory with exactly the PR targets. Only the
# PR lane executes the generated walks, TLC and reversed witnesses.
if [[ ${2:-} == --build-only ]]; then exit 0; fi

# Each trace follows a single path. Give independent JVMs one worker each.
NEXUS_TLC_CORES=1 bash .github/ctest.sh --test-dir "$build" -L '^model$' \
    -R "${plan[0]}" -j "${TEST_JOBS:-$JOBS}" --output-on-failure
