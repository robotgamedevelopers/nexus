#!/usr/bin/env bash
# The pinned OpenSSL of outbound calls (app/cmake/openssl_pinned.cmake), built once per machine into its nexus-ci cache
# and kept there: macOS and Linux runners. Prints the install's directory on its last line, for NEXUS_OPENSSL_ROOT.
#
#   bash .github/openssl-pinned.sh [CACHE_DIR]
#
# CACHE_DIR defaults to $NEXUS_CACHES (fleet-build's machine cache), else ~/Library/Caches/nexus-ci (macOS) or
# ~/.cache/nexus-ci. The install goes to CACHE_DIR/openssl-<version>-<Configure target>. The version, the archive's
# URL and SHA-256, and the Configure options are read from app/cmake/openssl_pinned.cmake, never written twice. A
# finished install holds nexus-openssl.stamp (archive, SHA-256, target, options), which the configure checks; with it present
# this does nothing. Two jobs on one machine take turns (a lock directory); a half-made install is never used, since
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
dest="$cache/openssl-$version-$target"
stamp="openssl-$version.tar.gz $sha $target $options"
if [ -f "$dest/nexus-openssl.stamp" ] && [ "$(head -n 1 "$dest/nexus-openssl.stamp")" = "$stamp" ]; then
  echo "$dest"
  exit 0
fi

mkdir -p "$cache"
lock="$dest.lock"
for _ in $(seq 1 1800); do mkdir "$lock" 2>/dev/null && break; sleep 1; done
[ -d "$lock" ] || { echo "openssl-pinned: $lock held for 30 minutes" >&2; exit 1; }
work=$(mktemp -d "$cache/openssl-build.XXXXXX")
trap 'rm -rf "$work"; rmdir "$lock" 2>/dev/null || true' EXIT
if [ -f "$dest/nexus-openssl.stamp" ] && [ "$(head -n 1 "$dest/nexus-openssl.stamp")" = "$stamp" ]; then
  echo "$dest"
  exit 0
fi

curl -fsSL --retry 3 -o "$work/openssl.tar.gz" "$url"
if command -v sha256sum >/dev/null 2>&1; then have=$(sha256sum "$work/openssl.tar.gz" | cut -d' ' -f1)
else have=$(shasum -a 256 "$work/openssl.tar.gz" | cut -d' ' -f1); fi
[ "$have" = "$sha" ] || { echo "openssl-pinned: $url has SHA-256 $have, not $sha" >&2; exit 1; }
tar -xzf "$work/openssl.tar.gz" -C "$work"
jobs=$(getconf _NPROCESSORS_ONLN 2>/dev/null || sysctl -n hw.ncpu)
extra=()
if [ "$(uname -s)" = Darwin ] && [ -n "${MACOSX_DEPLOYMENT_TARGET:-}" ]; then
  extra=("-mmacosx-version-min=$MACOSX_DEPLOYMENT_TARGET")
fi
(
  cd "$work/openssl-$version"
  # shellcheck disable=SC2086 # the options are words
  perl ./Configure "$target" ${extra[@]+"${extra[@]}"} $options --prefix="$work/install" --libdir=lib >"$work/configure.log" 2>&1
  make -j"$jobs" build_libs >"$work/build.log" 2>&1
  make install_dev >"$work/install.log" 2>&1
) || { tail -n 40 "$work"/*.log >&2; exit 1; }
echo "$stamp" >"$work/install/nexus-openssl.stamp"
rm -rf "$dest"
mv "$work/install" "$dest"
echo "openssl-pinned: built $dest" >&2
echo "$dest"
