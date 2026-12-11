#!/usr/bin/env bash
set -euo pipefail
if [ "$#" -ne 1 ]; then
  echo "usage: $0 PATH_TO_SCHEMACHECK_RE2_PROBE" >&2
  exit 2
fi
go=$(command -v go || echo "$HOME/sdk/bin/go")
dir=$(cd "$(dirname "$0")" && pwd)
GOTOOLCHAIN=local "$go" run "$dir/re2_diff.go" "$1"
