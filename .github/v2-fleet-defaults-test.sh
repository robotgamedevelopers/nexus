#!/usr/bin/env bash
# A disposable cache, real CMake option() semantics, no languages or compilation.
set -euo pipefail
preload="$PWD/.github/v2-fleet-defaults.cmake"
root=$(mktemp -d "${RUNNER_TEMP:?}/defaults.XXXXXXXX")
trap 'rm -rf "$root"' EXIT
export RUNNER_ENVIRONMENT=self-hosted RUNNER_WORKSPACE="$root" GITHUB_WORKSPACE="$root/source"
mkdir "$GITHUB_WORKSPACE"
cat > "$GITHUB_WORKSPACE/CMakeLists.txt" <<'CMAKE'
cmake_minimum_required(VERSION 3.20)
project(defaults NONE)
foreach(layer IN ITEMS APP_STORE NEXUS_VAULT NEXUS_APP_BUS)
    option(${layer}_TESTS "Build tests" ON)
    option(${layer}_MODELS "Build models" OFF)
    if(DEFINED ENV{OLD_BENCHMARK})
        set(${layer}_TESTS OFF CACHE BOOL "" FORCE)
        set(${layer}_MODELS OFF CACHE BOOL "" FORCE)
    endif()
endforeach()
CMAKE

configure() {
    cmake -S "$GITHUB_WORKSPACE" -B "$NEXUS_BUILD" -G Ninja -C "$preload" "$@"
}
expect() {
    grep -Fxq "$1:BOOL=$2" "$NEXUS_BUILD/CMakeCache.txt" || { echo "expected $1=$2" >&2; exit 1; }
}

export NEXUS_BUILD="$root/fleet-build/v2-unified-linux-gcc"
OLD_BENCHMARK=1 configure
expect APP_STORE_TESTS OFF
configure -DNEXUS_VAULT_TESTS=OFF -DAPP_STORE_MODELS=ON
configure
expect APP_STORE_TESTS ON
expect NEXUS_APP_BUS_TESTS ON
expect NEXUS_VAULT_TESTS OFF
expect APP_STORE_MODELS ON

# A documented all-OFF selection has the same values but must survive.
configure -DAPP_STORE_TESTS=OFF -DNEXUS_APP_BUS_TESTS=OFF -DAPP_STORE_MODELS=OFF
configure
expect APP_STORE_TESTS OFF
expect NEXUS_VAULT_TESTS OFF
expect NEXUS_APP_BUS_TESTS OFF

export NEXUS_BUILD="$root/other/v2-unified-linux-gcc"
OLD_BENCHMARK=1 configure
configure
expect APP_STORE_TESTS OFF
