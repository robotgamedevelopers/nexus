#!/usr/bin/env bash
# The pinned OpenSSL of outbound calls (app/cmake/openssl_pinned.cmake), built once per machine into its nexus-ci cache
# and kept there: macOS and Linux runners. Prints the install's directory on its last line, for NEXUS_OPENSSL_ROOT.
#
#   bash .github/openssl-pinned.sh [CACHE_DIR]
#
# CACHE_DIR defaults to $NEXUS_CACHES (fleet-build's machine cache), else ~/Library/Caches/nexus-ci (macOS) or
# ~/.cache/nexus-ci. The install goes to CACHE_DIR/openssl-<version>-<Configure target>-<its stamp's hash>, so
# branches with different pins never replace each other's. MACOSX_DEPLOYMENT_TARGET is the oldest macOS (13.0, the root
# CMakeLists.txt's for v2, when unset); JOBS the build's width (every core when unset). The version, the archive's
# URL and SHA-256, and the Configure options are read from app/cmake/openssl_pinned.cmake, never written twice. A
# finished install holds nexus-openssl.stamp (archive, SHA-256, target, options, oldest macOS), which the configure checks; with it present
# this does nothing. Two jobs on one machine take turns (a lock file, taken over when it is 10 minutes old: its job was cut off); a half-made install is never used, since
# the stamp is written last and the install is moved into place whole.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
pin="$root/app/cmake/openssl_pinned.cmake"
val() { sed -n "s/^set($1 \(.*\))\$/\1/p" "$pin" | head -n 1; }
version=$(val NEXUS_OPENSSL_PIN_VERSION)
url=$(val NEXUS_OPENSSL_PIN_URL)
sha=$(val NEXUS_OPENSSL_PIN_SHA256)
options=$(val NEXUS_OPENSSL_PIN_OPTIONS)
[ -n "$version" ] && [ -n "$url" ] && [ ${#sha} -eq 64 ] && [ -n "$options" ] ||
  { echo "openssl-pinned: cannot read the pin from $pin" >&2; exit 2; }

case "$(uname -s)/$(uname -m)" in
  Darwin/arm64) target=darwin64-arm64-cc ;;
  Darwin/x86_64) target=darwin64-x86_64-cc ;;
  Linux/x86_64) target=linux-x86_64 ;;
  Linux/aarch64 | Linux/arm64) target=linux-aarch64 ;;
  *) echo "openssl-pinned: no Configure target for $(uname -s)/$(uname -m)" >&2; exit 2 ;;
esac

if [ -n "${1:-}" ]; then
  cache=$1
elif [ -n "${NEXUS_CACHES:-}" ]; then
  cache=$NEXUS_CACHES
elif [ "$(uname -s)" = Darwin ]; then
  cache="$HOME/Library/Caches/nexus-ci"
else
  cache="$HOME/.cache/nexus-ci"
fi
stamp="openssl-$version.tar.gz $sha $target $options"
macos=${MACOSX_DEPLOYMENT_TARGET:-13.0}
if [ "$(uname -s)" = Darwin ]; then stamp="$stamp macos=$macos"; fi
dest="$cache/openssl-$version-$target-$(printf %s "$stamp" | cksum | cut -d' ' -f1)"
made() { [ -f "$dest/nexus-openssl.stamp" ] && [ "$(head -n 1 "$dest/nexus-openssl.stamp")" = "$stamp" ]; }
if made; then
  echo "$dest"
  exit 0
fi

mkdir -p "$cache"
[ -w "$cache" ] || { echo "openssl-pinned: $cache is not writable by $(id -un)" >&2; exit 1; }
# A lock file made with O_EXCL (bash's noclobber), as fleet-build's Rust lock.
lock="$dest.lock"
mine="$(hostname) $$ ${RANDOM}${RANDOM}"
waited=0
until (set -o noclobber; echo "$mine" >"$lock") 2>/dev/null; do
  if made; then echo "$dest"; exit 0; fi
  # An old lock's job was cut off. Two jobs may each take it over and both build: the install is moved into place whole,
  # and a finished one is kept (below), so that costs time only.
  if [ -n "$(find "$lock" -maxdepth 0 -mmin +10 2>/dev/null)" ]; then rm -f "$lock" || true; fi
  waited=$((waited + 1))
  [ "$waited" -le 900 ] || { echo "openssl-pinned: no turn at $lock after 15 minutes" >&2; exit 1; }
  sleep 1
done
work=""
# The lock is removed only while it is still this job's.
trap 'if [ "$(cat "$lock" 2>/dev/null)" = "$mine" ]; then rm -f "$lock"; fi; if [ -n "$work" ]; then rm -rf "$work"; fi' EXIT
if made; then
  echo "$dest"
  exit 0
fi
work=$(mktemp -d "$cache/openssl-build.XXXXXX")

curl -fsSL --retry 3 -o "$work/openssl.tar.gz" "$url"
if command -v sha256sum >/dev/null 2>&1; then have=$(sha256sum "$work/openssl.tar.gz" | cut -d' ' -f1)
else have=$(shasum -a 256 "$work/openssl.tar.gz" | cut -d' ' -f1); fi
[ "$have" = "$sha" ] || { echo "openssl-pinned: $url has SHA-256 $have, not $sha" >&2; exit 1; }
tar -xzf "$work/openssl.tar.gz" -C "$work"
jobs=${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || sysctl -n hw.ncpu)}
extra=()
if [ "$(uname -s)" = Darwin ]; then extra=("-mmacosx-version-min=$macos"); fi
# shellcheck disable=SC2086 # the options are words
(
  cd "$work/openssl-$version" &&
  perl ./Configure "$target" ${extra[@]+"${extra[@]}"} $options --prefix="$work/install" --libdir=lib >"$work/configure.log" 2>&1 &&
  make -j"$jobs" build_libs >"$work/build.log" 2>&1 &&
  make install_dev >"$work/install.log" 2>&1
) || { tail -n 40 "$work"/*.log >&2; exit 1; }
echo "$stamp" >"$work/install/nexus-openssl.stamp"
# Another job may have finished the same install meanwhile (it took over this one's lock): a finished one is kept, since
# a build may be compiling against it.
if ! made; then
  rm -rf "$dest"
  mv "$work/install" "$dest"
fi
echo "openssl-pinned: built $dest" >&2
echo "$dest"
