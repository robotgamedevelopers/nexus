#!/usr/bin/env bash
# One app-everywhere build of nexus application A1 (app.yml): app/ alone (app/CMakeLists.txt), in the runner's kept
# build directory (.github/v2-build-env.sh), for one target, with its compiler. Every build runs build_unit_app_inputs
# (a target of ALL); native ones also build the tests.
#
# Usage: app-build.sh TARGET BUILD_DIR, TARGET one of
#   linux-gcc linux-clang
#   freebsd
#   macos
set -euo pipefail

target=${1:?usage: app-build.sh TARGET BUILD_DIR}
dir=${2:?usage: app-build.sh TARGET BUILD_DIR}
caches=${NEXUS_CACHES:-$HOME/.cache/nexus-ci}
toolchains="$PWD/core/cmake/toolchains"
args=(-DCMAKE_BUILD_TYPE=Release)
ext=so
case "$target" in
  linux-gcc) args+=(-G Ninja -DCMAKE_CXX_COMPILER=g++) ;;
  linux-clang) args+=(-G Ninja -DCMAKE_CXX_COMPILER=clang++) ;;
  freebsd)
    sysroot=$(bash .github/core-toolchains.sh "$caches" freebsd --have-only)
    args+=(-G Ninja "-DCMAKE_TOOLCHAIN_FILE=$toolchains/freebsd-x86_64.cmake" "-DCMAKE_SYSROOT=$sysroot")
    ;;
  macos)
    args+=("-DCMAKE_OSX_ARCHITECTURES=arm64;x86_64" -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0)
    ext=dylib
    ;;
  *)
    echo "::error::app-build.sh: no target '$target'" >&2
    exit 1
    ;;
esac

start=$(date +%s)
cmake -S app -B "$dir" "${args[@]}"
# Persistent Ninja objects can predate a branch switch even when source
# timestamps look unchanged. Revalidate them through ccache on Linux.
build_args=(--parallel "${JOBS:-$(sh .github/job-cores.sh)}")
case "$target" in
  linux-*) build_args+=(--clean-first) ;;
esac
cmake --build "$dir" "${build_args[@]}"
for made in libnexus_app_runtime.a libnexus_app_async_jobs.a libnexus_app_walled_runner.a libnexus_app_broker.a "libnexus_application.$ext" nexus_app_host nexus_broker_host; do
  if [ -z "$(find "$dir" -maxdepth 3 -name "$made" -print -quit)" ]; then
    echo "::error::app-build.sh $target: the build made no $made" >&2
    exit 1
  fi
done
echo "app-build.sh $target: built in $(( $(date +%s) - start )) s"
