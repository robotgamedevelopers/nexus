#!/usr/bin/env bash
# The ordinary setup functional test provides its own server, short socket path and new login home.
# Keep only its two offscreen renders. The state files stay in a disposable directory.
set -euo pipefail
build=${1:?expected the window build directory}
out=${2:?expected a new output directory}
case $(uname -s) in
    Darwin) window="$build/Nexus.app/Contents/MacOS/Nexus" ;;
    Linux)  window="$build/nexus" ;;
    *) echo 'Mock first run needs a macOS or Linux window build' >&2; exit 2 ;;
esac
mkdir "$out"
tmp=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/mock-first-run.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
mkdir "$tmp/home"
export HOME="$tmp/home" NEXUS_SILENT=1
"$build/tests/server/setup_functional" mock_shots "$window" "$tmp"
for phase in first reply; do
    # With no saved order or --tab, AIStrip selects the primary chat even when the server lists dashboards.
    "$window" --windowed --state "$tmp/$phase.state" --size 1280x800 --screenshot "$out/$phase.png"
    signature=$(od -An -tx1 -N8 "$out/$phase.png" | tr -d '[:space:]')
    if [[ "$signature" != 89504e470d0a1a0a ]]; then
        echo "Missing PNG signature for $phase" >&2
        exit 1
    fi
done
if cmp -s "$out/first.png" "$out/reply.png"; then
    echo "The first reply did not change the rendered window" >&2
    exit 1
fi
