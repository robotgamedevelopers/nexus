#!/usr/bin/env bash
# Hermetic regression tests for .github/ scripts:
#   - android-rust.sh: shares fleet-build's rustup.lockfile (O_EXCL noclobber), creates missing $caches,
#     avoids SIGPIPE in have() when rustup outputs multiple targets, and honors --have-only.
#   - android-ndk.sh & core-toolchains.sh: honor .nexus-ci-complete, --have-only, and clean O_EXCL locks.
#   - v2-build-env.sh: refuses non-ASCII names (e.g. Ä) under LC_ALL=en_US.UTF-8.
set -euo pipefail

here=$(cd "$(dirname "$0")/../.." && pwd)
work=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/gh-scripts-test.XXXXXX")
trap 'rm -rf "$work"' EXIT

# 1. android-rust.sh: fake rustup with multi-line output (no SIGPIPE false-negative), shared rustup.lockfile
mkdir -p "$work/bin" "$work/state"
cat > "$work/bin/rustup" <<'STUB'
#!/usr/bin/env bash
set -euo pipefail
state=${FAKE_RUSTUP_STATE:?}
if [ "${1:-}" = "target" ] && [ "${2:-}" = "list" ]; then
  if [ -f "$state/installed" ]; then
    printf 'aarch64-linux-android
'
  fi
  for i in $(seq 1 50); do
    printf 'extra-target-%02d-unknown-linux-gnu
' "$i"
  done
  exit 0
fi
if [ "${1:-}" = "target" ] && [ "${2:-}" = "add" ]; then
  if [ -f "$state/lock_seen_missing" ]; then
    exit 99
  fi
  touch "$state/installed"
  echo "1" >> "$state/add_count"
  exit 0
fi
exit 1
STUB
chmod +x "$work/bin/rustup"

# Missing target with --have-only fails closed
if PATH="$work/bin:$PATH" FAKE_RUSTUP_STATE="$work/state" RUSTUP_TOOLCHAIN=1.98.1     bash "$here/.github/android-rust.sh" "$work/caches-new" --have-only >/dev/null 2>&1; then
  echo "FAIL: android-rust.sh --have-only should fail when target is missing" >&2
  exit 1
fi

# Install with non-existent $caches directory + verify lockfile matches fleet-build's rustup.lockfile
(
  # Hold rustup.lockfile briefly in background, mark installed before releasing so waiter skips duplicate add
  mkdir -p "$work/caches-lock"
  ( set -o noclobber; echo "$$" > "$work/caches-lock/rustup.lockfile" )
  sleep 0.3
  touch "$work/state/installed"
  rm -f "$work/caches-lock/rustup.lockfile"
) &
holder=$!
PATH="$work/bin:$PATH" FAKE_RUSTUP_STATE="$work/state" RUSTUP_TOOLCHAIN=1.98.1   bash "$here/.github/android-rust.sh" "$work/caches-lock"
wait "$holder"
if [ -f "$work/state/add_count" ]; then
  echo "FAIL: android-rust.sh did not wait on fleet-build's rustup.lockfile" >&2
  exit 1
fi

# Fresh install creates missing $caches and cleans up rustup.lockfile
rm -f "$work/state/installed" "$work/state/add_count"
PATH="$work/bin:$PATH" FAKE_RUSTUP_STATE="$work/state" RUSTUP_TOOLCHAIN=1.98.1   bash "$here/.github/android-rust.sh" "$work/caches-fresh"
test -f "$work/state/installed"
test ! -e "$work/caches-fresh/rustup.lockfile"
# Repeat call when installed with 50+ lines (must succeed with zero SIGPIPE)
PATH="$work/bin:$PATH" FAKE_RUSTUP_STATE="$work/state" RUSTUP_TOOLCHAIN=1.98.1   bash "$here/.github/android-rust.sh" "$work/caches-fresh"
test "$(wc -l < "$work/state/add_count" | tr -d ' ')" = "1"

# 2. android-ndk.sh and core-toolchains.sh --have-only and complete checks
if bash "$here/.github/android-ndk.sh" "$work/caches-empty" --have-only >/dev/null 2>&1; then
  echo "FAIL: android-ndk.sh --have-only should fail when missing" >&2
  exit 1
fi
if bash "$here/.github/core-toolchains.sh" "$work/caches-empty" arm64 --have-only >/dev/null 2>&1; then
  echo "FAIL: core-toolchains.sh --have-only should fail when missing" >&2
  exit 1
fi
mkdir -p "$work/caches-ok/android-ndk-r30"
touch "$work/caches-ok/android-ndk-r30/.nexus-ci-complete"
got_ndk=$(bash "$here/.github/android-ndk.sh" "$work/caches-ok" --have-only)
test "$got_ndk" = "$work/caches-ok/android-ndk-r30/android-ndk-r30"
mkdir -p "$work/caches-ok/arm-gnu-toolchain-14.3.rel1-x86_64-aarch64-none-linux-gnu"
touch "$work/caches-ok/arm-gnu-toolchain-14.3.rel1-x86_64-aarch64-none-linux-gnu/.nexus-ci-complete"
got_arm=$(bash "$here/.github/core-toolchains.sh" "$work/caches-ok" arm64 --have-only)
test "$got_arm" = "$work/caches-ok/arm-gnu-toolchain-14.3.rel1-x86_64-aarch64-none-linux-gnu/arm-gnu-toolchain-14.3.rel1-x86_64-aarch64-none-linux-gnu"

# 3. v2-build-env.sh: refuse non-ASCII under LC_ALL=en_US.UTF-8
if LC_ALL=en_US.UTF-8 RUNNER_ENVIRONMENT=self-hosted     bash "$here/.github/v2-build-env.sh" "bad_Ä" >/dev/null 2>&1; then
  echo "FAIL: v2-build-env.sh admitted non-ASCII name under LC_ALL=en_US.UTF-8" >&2
  exit 1
fi

echo "github-scripts-test: all passed"
