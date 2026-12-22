#!/bin/sh
# The Prax window tracer's builds on the bench Mac (THROWAWAY). Run from the working folder that holds src/ (the tree)
# and the build directories: sh src/tracer/prax_window/run/build.sh v1|v2
# Each build holds one slot of the pool the CI jobs use (nova-reserve), so it queues with them, and runs niced.
set -eu
here=$(pwd)
reserve="/Users/glenn/.local/bin/nova-reserve run --wait 90m --why rowan-window-tracer-gpu --dir /var/lib/nova-ci-builds --"
case "${1:-}" in
v1)
    # The v1-legacy tree, where Prax and v1's window libraries are, with the tracer dylib. Ad hoc signing: no keychain.
    $reserve nice cmake -S "$here/src" -B "$here/build-v1" -G Ninja -DCMAKE_BUILD_TYPE=Release -DNEXUS_V1_LEGACY=ON \
        -DNEXUS_MAC_SIGN_IDENTITY=- -DNEXUS_E2E_TAILNET= -DNEXUS_PRAX_WINDOW_TRACER=ON ${NEXUS_TRACER_CMAKE:-}
    $reserve nice cmake --build "$here/build-v1" --target nexus_prax_window_tracer
    ls -l "$here/build-v1/tracer/prax_window/prax_window_tracer.dylib"
    ;;
v2)
    # v2 as docs/v2-desktop-acceptance.md builds it: the launcher (with --window-dylib) and application.dylib.
    $reserve nice cmake -S "$here/src" -B "$here/build-v2" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_OSX_SYSROOT="$(xcrun --sdk macosx --show-sdk-path)" -DNEXUS_MAC_SIGN_IDENTITY=-
    $reserve nice cmake --build "$here/build-v2" --target application nexus_unified_client_app
    ls -l "$here/build-v2/Nexus.app/Contents/MacOS/"
    ;;
*)
    echo "usage: build.sh v1|v2" >&2
    exit 2
    ;;
esac
