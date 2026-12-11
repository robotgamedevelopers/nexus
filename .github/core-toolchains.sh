#!/usr/bin/env bash
# The cross toolchains core-everywhere builds nexus core with where the fleet has no runner of its own (core.yml),
# kept in the machine's nexus-ci cache, each checked against the digest its publisher gives before it is unpacked:
#   arm64      Arm's GNU toolchain 14.3.rel1 for aarch64-none-linux-gnu (gcc, and glibc and libstdc++ for clang's
#              arm64 build too); sha256 from the .sha256asc Arm publishes beside it
#   freebsd    FreeBSD 14.5-RELEASE's base system for amd64, its usr/include, usr/lib and lib only (the sysroot for
#              clang's FreeBSD build); sha256 from the release's MANIFEST
# The Android NDK is .github/android-ndk.sh's. One runner of a machine fetches at a time (a lock directory); a copy
# left half unpacked is fetched again. Prints the directory.
#
# A per-commit job does not fetch FreeBSD's base (about two minutes from its mirror, measured on amd-1): with
# --have-only it fails by name when it is not there yet, and cache-warm.yml (-f only=core), which has no time limit,
# fetches it. Arm's toolchain comes in about 15 seconds, so core-build.sh fetches it on a miss (a runner that
# cache-warm's list does not name, such as a rented one, still builds), saying so.
#
# Usage: core-toolchains.sh CACHES arm64|freebsd [--have-only]
set -euo pipefail

caches=${1:?usage: core-toolchains.sh CACHES arm64|freebsd [--have-only]}
which=${2:?usage: core-toolchains.sh CACHES arm64|freebsd [--have-only]}
mode=${3:-}
case "$which" in
  arm64)
    name=arm-gnu-toolchain-14.3.rel1-x86_64-aarch64-none-linux-gnu
    url="https://developer.arm.com/-/media/Files/downloads/gnu/14.3.rel1/binrel/$name.tar.xz"
    sha256=ddeaff1ea60d4135acba271b0143d9f5add02b68ab9e9be39672d1965c12e82f
    home="$caches/$name"
    result="$home/$name"
    members=()
    ;;
  freebsd)
    name=freebsd-14.5-release-amd64-base
    url="https://download.freebsd.org/releases/amd64/14.5-RELEASE/base.txz"
    sha256=d16b68fe0e9e136ce67ab1084042c848bbffecd1eb295f206bd1c6785deb45a4
    home="$caches/$name"
    result="$home/sysroot"
    members=(./usr/include ./usr/lib ./lib)
    ;;
  *)
    echo "::error::core-toolchains.sh: no toolchain '$which' (arm64 or freebsd)" >&2
    exit 1
    ;;
esac
complete="$home/.nexus-ci-complete"

if [ -f "$complete" ]; then
  echo "$result"
  exit 0
fi
if [ "$mode" = --have-only ]; then
  echo "::error::$(hostname -s) has no $name in $caches yet: cache-warm.yml fetches it (gh workflow run cache-warm.yml --ref <branch> -f only=core)" >&2
  exit 1
fi

mkdir -p "$caches"
lock="$caches/core-toolchain-$which.lockfile"
until ( set -o noclobber; echo "$$" > "$lock" ) 2>/dev/null; do
  # A lock older than 30 minutes was left by a job that was cut off.
  if [ -n "$(find "$lock" -maxdepth 0 -mmin +30 2>/dev/null)" ]; then rm -f "$lock"; continue; fi
  sleep 1
done
trap 'rm -f "$lock"' EXIT
if [ ! -f "$complete" ]; then
  rm -rf "$home"
  mkdir -p "$home"
  archive="$home/download"
  curl -sSfL --retry 3 -o "$archive" "$url"
  got=$(sha256sum "$archive" | cut -d' ' -f1)
  if [ "$got" != "$sha256" ]; then
    echo "::error::$url has sha256 $got, not the published $sha256: refused" >&2
    rm -rf "$home"
    exit 1
  fi
  if [ "$which" = freebsd ]; then
    mkdir -p "$result"
    tar --warning=no-unknown-keyword -xJf "$archive" -C "$result" "${members[@]}"
  else
    tar -xJf "$archive" -C "$home"
  fi
  rm -f "$archive"
  test -d "$result" || { echo "::error::$name unpacked, but $result is not there" >&2; exit 1; }
  touch "$complete"
fi
rm -f "$lock"
trap - EXIT
echo "$result"
