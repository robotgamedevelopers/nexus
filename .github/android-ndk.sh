#!/usr/bin/env bash
# The Android NDK the Android build uses (cmake/android.cmake, ci.yml's android job, cache-warm.yml), kept in the
# machine's nexus-ci cache: NDK r30 (30.0.16248370), Google's Linux zip, checked by the SHA-1 Google publishes beside it
# on https://developer.android.com/ndk/downloads before it is unpacked. One runner of a machine fetches it at a time (a
# lock directory); a copy left half unpacked is fetched again. Prints the NDK's directory.
#
# A per-commit job never fetches (its 2 minutes are not for a 738 MB download): with --have-only it fails by name when
# the NDK is not there yet, and cache-warm.yml, which has no time limit, fetches it.
#
# Usage: android-ndk.sh CACHES [--have-only]
set -euo pipefail

caches=${1:?usage: android-ndk.sh CACHES [--have-only]}
mode=${2:-}
release=r30
sha1=5107f898313790e449e87eee2183d9a20602dee9
url="https://dl.google.com/android/repository/android-ndk-$release-linux.zip"
home="$caches/android-ndk-$release"
complete="$home/.nexus-ci-complete"

if [ -f "$complete" ]; then
    echo "$home/android-ndk-$release"
    exit 0
fi
if [ "$mode" = --have-only ]; then
    echo "::error::$(hostname -s) has no Android NDK $release in $caches yet: cache-warm.yml fetches it (gh workflow run cache-warm.yml --ref main)" >&2
    exit 1
fi

mkdir -p "$caches"
lock="$caches/android-ndk.lockfile"
until ( set -o noclobber; echo "$$" > "$lock" ) 2>/dev/null; do
    # A lock older than 30 minutes was left by a job that was cut off.
    if [ -n "$(find "$lock" -maxdepth 0 -mmin +30 2>/dev/null)" ]; then rm -f "$lock"; continue; fi
    sleep 1
done
trap 'rm -f "$lock"' EXIT
if [ ! -f "$complete" ]; then
    rm -rf "$home"
    mkdir -p "$home"
    zip="$home/android-ndk-$release-linux.zip"
    curl -sSfL --retry 3 -o "$zip" "$url"
    got=$(sha1sum "$zip" | cut -d' ' -f1)
    if [ "$got" != "$sha1" ]; then
        echo "::error::the NDK zip from $url has SHA-1 $got, not the published $sha1: refused" >&2
        rm -rf "$home"
        exit 1
    fi
    unzip -q "$zip" -d "$home"
    rm -f "$zip"
    touch "$complete"
fi
rm -f "$lock"
trap - EXIT
echo "$home/android-ndk-$release"
