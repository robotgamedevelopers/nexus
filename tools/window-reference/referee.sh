#!/usr/bin/env bash
# Runs the referee (app/tests/window_referee.cpp) over every scene, several at once, and prints its table in the order of
# scenes.txt, then the count: this is where the window stands beside v1.0.80's (README.md says how to read it).
#
#   referee.sh <app_window_referee> <repository> <v1's pictures, with states/> <out> [<scene> ...]
set -uo pipefail
referee=$1 repo=$2 v1=$3 out=$4
shift 4
mkdir -p "$out/said" "$out/cache"
export FONTCONFIG_FILE="$(cd "$repo" && pwd)/tests/fixtures/window-reference/fonts.conf" XDG_CACHE_HOME="$(cd "$out" && pwd)/cache" TZ=UTC
names=("$@")
[ $# -gt 0 ] || mapfile -t names < <(sed -n 's/^\([a-z0-9-]*\) *|.*/\1/p' "$repo/tools/window-reference/scenes.txt")
printf '%s\n' "${names[@]}" | xargs -P "$(nproc)" -I {} sh -c '"$0" "$1" "$2/states" "$2" "$3" "$4" > "$3/said/$4" 2>&1; echo "exit=$?" >> "$3/said/$4"' \
    "$referee" "$repo" "$v1" "$out" {}
table=$(for name in "${names[@]}"; do sed -e '/^exit=0$/d' -e '/pictures are v1/d' -e '/^$/d' "$out/said/$name"; done)
printf '%s\n' "$table"
echo "$(grep -c '	the same$' <<<"$table") of $(grep -c '^[a-z0-9-]*	[12]x	' <<<"$table") pictures are v1.0.80's to the last pixel;" \
    "$(grep -c '^FAIL' <<<"$table") lines say FAIL: a difference not-yet.txt does not name, or a place it names that is v1.0.80's by now"
! grep -q '^FAIL\|^exit=' <<<"$table"
