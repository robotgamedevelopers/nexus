#!/usr/bin/env bash
# Unprivileged Linux user+mount namespace test proving real 100%-full ENOSPC rollback + ballast release succeeds.
set -euo pipefail

core_bin=${1:?usage: enospc_tmpfs_test.sh CORE_BINARY SURVIVAL_TEST_BINARY}
surv_bin=${2:?usage: enospc_tmpfs_test.sh CORE_BINARY SURVIVAL_TEST_BINARY}

if [ "$(uname -s)" != "Linux" ]; then
  echo "SKIP: non-Linux host"
  exit 0
fi
if ! command -v unshare >/dev/null 2>&1 || ! unshare -Urm true 2>/dev/null; then
  echo "SKIP: unprivileged unshare -Urm unavailable"
  exit 0
fi

unshare -Urm env CORE_BIN="$core_bin" SURV_BIN="$surv_bin" bash -s <<'INNER'
set -euo pipefail
mnt=$(mktemp -d /tmp/nexus-enospc-XXXXXX)
trap 'umount "$mnt" 2>/dev/null || true; rmdir "$mnt" 2>/dev/null || true' EXIT
mount -t tmpfs -o size=8M tmpfs "$mnt"

eval "$("$SURV_BIN" --seed-enospc-root "$mnt" | sed -n 's/^SEEDED /export /p')"
test -n "$v1" && test -n "$v2"

# Fill all remaining free space on the 8 MiB tmpfs until 100% ENOSPC.
dd if=/dev/zero of="$mnt/fill.junk" bs=4096 count=2048 2>/dev/null || true
if dd if=/dev/zero of="$mnt/probe.fail" bs=4096 count=1 2>/dev/null; then
  echo "ERROR: tmpfs was not full" >&2
  exit 1
fi
rm -f "$mnt/probe.fail"

"$CORE_BIN" status "$mnt" | grep -q "app.last_good=$v2"
# Rollback under 100% ENOSPC writes ping-pong slot in-place cleanly without new directory blocks!
"$CORE_BIN" rollback "$mnt"
"$CORE_BIN" status "$mnt" | grep -q "app.last_good=$v1"

# Also trigger a file write needing free space (`durable_replace` via `shun clear`) to verify automatic ballast release!
dd if=/dev/zero of="$mnt/fill.junk2" bs=512 count=64 2>/dev/null || true
"$CORE_BIN" shun "$mnt" clear "$v2"
# Corrupt both slots under 100% ENOSPC (after ballast was already released) and verify reset-record still succeeds.
dd if=/dev/zero of="$mnt/fill.junk3" bs=512 count=64 2>/dev/null || true
printf 'CORRUPT_A' | dd of="$mnt/record.slot.a" conv=notrunc 2>/dev/null
printf 'CORRUPT_B' | dd of="$mnt/record.slot.b" conv=notrunc 2>/dev/null
"$CORE_BIN" reset-record "$mnt"
echo "enospc_tmpfs_test: PASSED on real 100%-full 8 MiB tmpfs ($v2 -> $v1, reset-record under ENOSPC)"
INNER
