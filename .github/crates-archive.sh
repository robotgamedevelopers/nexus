#!/usr/bin/env bash
# Puts the vendored crates archive (vendor/crates/crates.tar.xz, Git LFS) in place of its pointer in this checkout, for
# the crates-offline workflow. The checkout has the pointer (.lfsconfig); the object comes from the machine's cache
# (one file per SHA-256, shared by its runners) or, once per machine and archive, from the repository's Git LFS store
# over its batch API, and is checked against the pointer's SHA-256 and size before use. Needs python3, not git-lfs.
# This is the job's only network use; the build after it has none.
#
#   bash .github/crates-archive.sh <cache directory>
set -euo pipefail
cache=${1:?usage: crates-archive.sh <cache directory>}
archive=vendor/crates/crates.tar.xz
repo=${GITHUB_REPOSITORY:?GITHUB_REPOSITORY is not set}

if ! head -c 40 "$archive" | grep -q '^version https://git-lfs'; then
  echo "crates-archive: $archive is already the archive, not a pointer"
  exit 0
fi
oid=$(sed -n 's/^oid sha256:\([0-9a-f]\{64\}\)$/\1/p' "$archive")
size=$(sed -n 's/^size \([0-9][0-9]*\)$/\1/p' "$archive")
if [ -z "$oid" ] || [ -z "$size" ]; then
  echo "::error::$archive is a Git LFS pointer without an oid and a size"
  exit 1
fi
mkdir -p "$cache"
held="$cache/$oid.tar.xz"
if [ ! -f "$held" ]; then
  part=$(mktemp "$cache/.$oid.XXXXXX")
  trap 'rm -f "$part"' EXIT
  python3 -I - "$repo" "$oid" "$size" "$part" <<'PY'
import json, sys, urllib.request
repo, oid, size, part = sys.argv[1], sys.argv[2], int(sys.argv[3]), sys.argv[4]
body = json.dumps({"operation": "download", "transfers": ["basic"],
                   "objects": [{"oid": oid, "size": size}]}).encode()
kind = "application/vnd.git-lfs+json"
req = urllib.request.Request("https://github.com/%s.git/info/lfs/objects/batch" % repo, data=body, method="POST",
                             headers={"Accept": kind, "Content-Type": kind})
with urllib.request.urlopen(req, timeout=30) as reply:
    obj = json.load(reply)["objects"][0]
if "error" in obj:
    sys.exit("crates-archive: Git LFS says %s" % obj["error"])
download = obj["actions"]["download"]
get = urllib.request.Request(download["href"], headers=download.get("header", {}))
with urllib.request.urlopen(get, timeout=90) as reply, open(part, "wb") as out:
    while True:
        chunk = reply.read(1 << 20)
        if not chunk:
            break
        out.write(chunk)
PY
  got=$(sha256sum "$part" | cut -d' ' -f1)
  got_size=$(stat -c %s "$part")
  if [ "$got" != "$oid" ] || [ "$got_size" != "$size" ]; then
    echo "::error::the Git LFS object has SHA-256 $got and $got_size bytes; the pointer names $oid and $size"
    exit 1
  fi
  mv -f "$part" "$held"
  trap - EXIT
  echo "crates-archive: fetched $oid ($size bytes) into $cache"
else
  echo "crates-archive: $oid from $cache"
fi
got=$(sha256sum "$held" | cut -d' ' -f1)
if [ "$got" != "$oid" ]; then
  echo "::error::$held has SHA-256 $got, not $oid"
  exit 1
fi
cp "$held" "$archive"
