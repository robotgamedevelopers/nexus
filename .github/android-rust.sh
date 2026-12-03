#!/usr/bin/env bash
# Rust's aarch64-linux-android standard library for the pinned toolchain in the machine's nexus-ci cache (RUSTUP_HOME,
# RUSTUP_TOOLCHAIN from .github/actions/fleet-build), which the Android build of the Starlark runtime needs
# (cmake/android.cmake). The machine's runners share the toolchain, so this takes fleet-build's own lock: two installs
# at once break each other (rustup's "detected conflict", cache-warm run 47169771782).
#
# With --have-only (a per-commit job) it installs nothing and fails by name when the target is not there yet.
#
# Usage: android-rust.sh CACHES [--have-only]
set -euo pipefail

caches=${1:?usage: android-rust.sh CACHES [--have-only]}
mode=${2:-}
target=aarch64-linux-android
have() { rustup target list --installed --toolchain "$RUSTUP_TOOLCHAIN" | grep -qx "$target"; }

if have; then
    exit 0
fi
if [ "$mode" = --have-only ]; then
    echo "::error::$(hostname -s) has no Rust $target target in $caches yet: cache-warm.yml adds it (gh workflow run cache-warm.yml --ref main)" >&2
    exit 1
fi
lock="$caches/rustup.lock"
until mkdir "$lock" 2>/dev/null; do
    # A lock older than 10 minutes was left by a job that was cut off (as fleet-build says).
    if [ -n "$(find "$lock" -maxdepth 0 -mmin +10 2>/dev/null)" ]; then rmdir "$lock" 2>/dev/null || true; continue; fi
    sleep 1
done
trap 'rmdir "$lock" 2>/dev/null || true' EXIT
if ! have; then
    rustup target add "$target" --toolchain "$RUSTUP_TOOLCHAIN"
fi
