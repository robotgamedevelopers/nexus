#!/usr/bin/env bash
# A v2 per-commit job's build directory and caches on a fleet macOS or Linux runner (core.yml and the app-*, game-*
# workflows). Each job used to build in a fresh $RUNNER_TEMP directory, deleted first, so every commit compiled its
# layer from nothing (core's generated tables alone are 47.6k lines) and the 2-minute limit cut it off (the v2 review,
# build-ci-provenance H1). Now:
#
#   the build directory  $RUNNER_WORKSPACE/v2-build/NAME, kept between jobs: beside the checkout, never inside it, and
#                        this runner's own ($RUNNER_WORKSPACE is per runner). A build compiles what changed since the
#                        last job on this runner. A runner runs one job at a time and git writes every file it changes
#                        at checkout, so a changed source is always newer than the objects built before it.
#   ccache               the machine's nexus-ci cache (the one fleet-build uses), through CMAKE_<LANG>_COMPILER_LAUNCHER,
#                        so a runner whose directory is new compiles little
#   JOBS, TEST_JOBS      nexus's share of the machine (.github/job-cores.sh nexus and nexus-tests: NEXUS_JOB_CORES from
#                        the runner's environment, capped at the core count; unset, every core)
#
# Usage, in a bash step (two lines, so that a failure here fails the step: eval of a failed $(...) would not):
#   v2env=$(bash .github/v2-build-env.sh NAME)
#   eval "$v2env"
# It prints the exports for this step and writes the same to $GITHUB_ENV for the steps after it. V2_BUILD names the
# directory. Nothing is installed here: a missing cmake or ccache fails at once by name (nova-fleet runner-packages).
set -euo pipefail
name=${1:?usage: v2env=\$(bash .github/v2-build-env.sh NAME); eval \"\$v2env\"}
case "$name" in
  *[!A-Za-z0-9._-]*) echo "::error::v2-build-env.sh: '$name' is not a plain directory name" >&2; exit 1 ;;
esac
if [ "${RUNNER_ENVIRONMENT:-}" != self-hosted ]; then
  echo "::error::v2-build-env.sh runs only on the fleet's own runners, not on '${RUNNER_ENVIRONMENT:-}' ones" >&2
  exit 1
fi
if [ "$(uname -s)" = Darwin ]; then
  caches="$HOME/Library/Caches/nexus-ci"
else
  caches="$HOME/.cache/nexus-ci"
fi
here=$(dirname "$0")
cores=$(sh "$here/job-cores.sh" nexus)
tests=$(sh "$here/job-cores.sh" nexus-tests)
missing=()
for tool in cmake ccache; do command -v "$tool" >/dev/null 2>&1 || missing+=("$tool"); done
if [ ${#missing[@]} -gt 0 ]; then
  echo "::error::$(hostname -s) lacks ${missing[*]} on the runner's PATH: the fleet installs them (nova-fleet runner-packages)" >&2
  exit 1
fi
build="$RUNNER_WORKSPACE/v2-build/$name"
case "$build" in "$GITHUB_WORKSPACE"/*) echo "::error::the build directory $build is inside the checkout" >&2; exit 1 ;; esac
mkdir -p "$build" "$caches/ccache"
# The runner this directory belongs to, written once: a directory that names another runner is not this one's.
if [ -f "$build/.nexus-ci-runner" ] && [ "$(cat "$build/.nexus-ci-runner")" != "$RUNNER_NAME" ]; then
  echo "::error::$build belongs to runner $(cat "$build/.nexus-ci-runner"), not $RUNNER_NAME" >&2
  exit 1
fi
echo "$RUNNER_NAME" > "$build/.nexus-ci-runner"
# One build directory per job name, kept: the other names' directories unused for NEXUS_BUILD_KEEP_DAYS (2) go.
bash "$here/build-prune.sh" "$RUNNER_WORKSPACE/v2-build" "$name"
# A cache configured from another checkout path is not this one's: start that directory again.
if [ -f "$build/CMakeCache.txt" ]; then
  home=$(sed -n 's/^CMAKE_HOME_DIRECTORY:INTERNAL=//p' "$build/CMakeCache.txt")
  case "$home" in
    "$GITHUB_WORKSPACE" | "$GITHUB_WORKSPACE"/*) ;;
    *)
      echo "v2-build-env.sh: $build was configured from $home, not this checkout; starting it again" >&2
      find "$build" -mindepth 1 -maxdepth 1 ! -name .nexus-ci-runner -exec rm -rf {} +
      ;;
  esac
fi
# A macOS Xcode update removes the prior versioned MacOSX*.sdk path; drop stale CMake caches (root or nested subdirs) so configure re-detects the live SDK.
if [ "$(uname -s)" = Darwin ]; then
  for cache in "$build/CMakeCache.txt" "$build"/*/CMakeCache.txt "$build"/*/*/CMakeCache.txt; do
    [ -f "$cache" ] || continue
    cached_sysroot=$(sed -n 's/^CMAKE_OSX_SYSROOT:[^=]*=//p' "$cache" | head -n 1)
    case "$cached_sysroot" in
      /*)
        if [ ! -d "$cached_sysroot" ]; then
          echo "v2-build-env.sh: cached CMAKE_OSX_SYSROOT '$cached_sysroot' in $cache no longer exists; clearing CMakeCache.txt and CMakeFiles" >&2
          rm -rf "$cache" "$(dirname "$cache")/CMakeFiles"
        fi
        ;;
    esac
  done
fi
vars=(
  "V2_BUILD=$build"
  "CCACHE_DIR=$caches/ccache"
  "CCACHE_BASEDIR=$RUNNER_WORKSPACE"
  "CCACHE_MAXSIZE=20G"
  "CMAKE_C_COMPILER_LAUNCHER=ccache"
  "CMAKE_CXX_COMPILER_LAUNCHER=ccache"
  "CMAKE_OBJCXX_COMPILER_LAUNCHER=ccache"
  "JOBS=$cores"
  "TEST_JOBS=$tests"
)
for v in "${vars[@]}"; do
  printf 'export %q\n' "$v"
  if [ -n "${GITHUB_ENV:-}" ]; then echo "$v" >> "$GITHUB_ENV"; fi
done
echo "v2-build-env.sh: $(hostname -s) ($RUNNER_NAME), $cores compile jobs, $tests test jobs; build directory $build ($(du -sh "$build" | cut -f1))" >&2
