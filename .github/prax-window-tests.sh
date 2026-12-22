#!/usr/bin/env bash
# The Prax window layer's tests are registered in the build directory $1, each by name (roadmap row 4.3). A leg that
# builds the window with Prax runs this before its tests: a configure that left the layer out (no Clang, or the option
# off) then fails here by name instead of passing with three tests fewer.
set -euo pipefail
build=${1:?usage: prax-window-tests.sh <build directory>}
listed=$(ctest --test-dir "$build" -N -R 'prax')
missing=()
for name in app_window_prax_test app_window_prax_calls_prax app_window_prax_calls_prax_refuses \
    app_window_prax_in_application app_engine_desktop_prax_window_test; do
  if ! grep -Eq "Test +#[0-9]+: ${name}\$" <<<"$listed"; then missing+=("$name"); fi
done
if [ ${#missing[@]} -gt 0 ]; then
  echo "::error::the Prax window's tests are not registered: ${missing[*]} (is NEXUS_PRAX_WINDOW on, with clang?)"
  exit 1
fi
echo "prax-window-tests: the Prax window's five tests are registered"
