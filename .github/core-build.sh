#!/usr/bin/env bash
# One core-everywhere build of nexus core (core.yml): core alone (core/CMakeLists.txt), in the runner's kept build
# directory (.github/v2-build-env.sh), for one target, with its compiler. Every build runs core's two build checks (build_unit_core_inputs and
# build_unit_core_size, targets of ALL); a native one also builds the tests. The build must make core's library and
# its probe, or the job fails: a job that compiles nothing is not a pass.
#
# Usage: core-build.sh TARGET BUILD_DIR, TARGET one of
#   linux-gcc linux-clang            native, x86-64 (tests built)
#   linux-arm64-gcc linux-arm64-clang   cross, Arm's toolchain (.github/core-toolchains.sh arm64)
#   freebsd                          cross, clang and lld over FreeBSD 14.5's base (.github/core-toolchains.sh freebsd)
#   android                          cross, the NDK's clang, arm64-v8a, API 24 (.github/android-ndk.sh)
#   macos                            native, arm64 and x86-64 in one, macOS 11 and later (tests built)
#   ios                              cross, arm64, iOS 16 and later, compile only
# Windows (MSVC and clang-cl) is core.yml's own, in pwsh. NEXUS_CACHES is the machine's nexus-ci cache.
set -euo pipefail

target=${1:?usage: core-build.sh TARGET BUILD_DIR}
dir=${2:?usage: core-build.sh TARGET BUILD_DIR}
caches=${NEXUS_CACHES:-$HOME/.cache/nexus-ci}
toolchains="$PWD/core/cmake/toolchains"
args=(-DCMAKE_BUILD_TYPE=Release)
case "$target" in
  linux-gcc) args+=(-G Ninja -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++) ;;
  linux-clang) args+=(-G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++) ;;
  linux-arm64-gcc | linux-arm64-clang)
    if ! arm=$(bash .github/core-toolchains.sh "$caches" arm64 --have-only 2>/dev/null); then
      echo "::notice::core-build.sh $target: Arm's toolchain is not in $caches on $(hostname -s) yet; fetching it (about 15 s)"
      arm=$(bash .github/core-toolchains.sh "$caches" arm64)
    fi
    args+=(-G Ninja "-DCMAKE_TOOLCHAIN_FILE=$toolchains/linux-aarch64-${target##*-}.cmake" "-DCORE_ARM_TOOLCHAIN=$arm")
    ;;
  freebsd)
    sysroot=$(bash .github/core-toolchains.sh "$caches" freebsd --have-only)
    args+=(-G Ninja "-DCMAKE_TOOLCHAIN_FILE=$toolchains/freebsd-x86_64.cmake" "-DCMAKE_SYSROOT=$sysroot")
    ;;
  android)
    ndk=$(bash .github/android-ndk.sh "$caches" --have-only)
    args+=(-G Ninja "-DCMAKE_TOOLCHAIN_FILE=$ndk/build/cmake/android.toolchain.cmake" -DANDROID_ABI=arm64-v8a
           -DANDROID_PLATFORM=android-24)
    ;;
  macos) args+=("-DCMAKE_OSX_ARCHITECTURES=arm64;x86_64" -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0) ;;
  ios) args+=(-DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=16.0) ;;
  *)
    echo "::error::core-build.sh: no target '$target'" >&2
    exit 1
    ;;
esac

start=$(date +%s)
cmake -S core -B "$dir" "${args[@]}"
cmake --build "$dir" --parallel "${JOBS:-$(sh .github/job-cores.sh)}"
for made in libnexus_core_platform.a libnexus_core_boot.a libnexus_core_record.a libnexus_core_bearssl.a libnexus_core_monocypher.a libnexus_core_pqclean.a libnexus_core_crypto.a libnexus_core_link.a libnexus_core_held.a libnexus_core_schema.a libnexus_core_interface.a libnexus_core_supervisor.a libnexus_core_window.a libnexus_core_rescue_font.a libnexus_core_rescue.a core nexus-core nexus_core_probe; do
  if [ -z "$(find "$dir" -maxdepth 3 -name "$made" -print -quit)" ]; then
    echo "::error::core-build.sh $target: the build made no $made" >&2
    exit 1
  fi
done
if [ "$target" = "macos" ]; then
  for bundle_part in "Nexus.app/Contents/Info.plist" "Nexus.app/Contents/MacOS/Nexus" "Nexus.app/Contents/Resources/nexus.icns" "application.dylib"; do
    if [ ! -e "$dir/$bundle_part" ]; then
      echo "::error::core-build.sh macos: missing $bundle_part" >&2
      exit 1
    fi
  done
  /usr/bin/codesign --verify --deep --strict "$dir/Nexus.app"
elif [ "$target" != "ios" ]; then
  if [ -z "$(find "$dir" -maxdepth 3 -name "application.so" -print -quit)" ]; then
    echo "::error::core-build.sh $target: the build made no application.so" >&2
    exit 1
  fi
fi
echo "core-build.sh $target: built in $(( $(date +%s) - start )) s"
