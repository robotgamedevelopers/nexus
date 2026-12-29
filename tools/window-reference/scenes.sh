#!/usr/bin/env bash
# Draws every scene of scenes.txt with v1.0.80, at scales 1 and 2, in the build directory record.sh configured (it builds
# the two programs it needs there), and says in RECORD.txt what they were drawn with.
#
#   scenes.sh <build directory> <out: tests/fixtures/window-scenes> [<name> ...]
#
# With names it draws those alone; a state other scenes begin from too must then be as it was. It fails, and leaves
# RECORD.txt out, when a scene could not be drawn or looks like another that scenes.txt does not name beside it (#=).
set -euo pipefail
build=$(cd "${1:?usage: scenes.sh <build> <out> [name ...]}" && pwd)
mkdir -p "${2:?}"
out=$(cd "$2" && pwd)
shift 2
here=$(cd "$(dirname "$0")" && pwd)
fonts="$here/../../tests/fixtures/window-reference/fonts.conf"
[ -f "$fonts" ] || { echo "scenes.sh: $fonts is not there" >&2; exit 1; }
source=$(sed -n 's/^CMAKE_HOME_DIRECTORY:INTERNAL=//p' "$build/CMakeCache.txt")
tag=6f6b54693ddc3c9c67b915225ff9129fefcf192d   # v1.0.80
[ "$(git -C "$source" rev-parse HEAD)" = "$tag" ] || { echo "scenes.sh: $source is not v1.0.80 ($tag)" >&2; exit 1; }

cmake --build "$build" --target window_reference_shot window_reference_scene_states > "$build/scenes-build.log" 2>&1 \
    || { tail -30 "$build/scenes-build.log" >&2; exit 1; }
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/states" "$work/home" "$out/states"
"$build/window_reference_scene_states" "$work/states"
rm -f "$out/RECORD.txt"
for kept in "$out"/*/; do
    kept=$(basename "$kept")
    [ "$kept" = states ] || grep -qE "^$kept *\|" "$here/scenes.txt" \
        || { echo "scenes.sh: scenes.txt has no scene $kept: take its directory away" >&2; exit 1; }
done

bad=0 states=()
while IFS= read -r line; do
    case $line in ''|\#*) continue ;; esac
    IFS=$'\x1f' read -r -a parts <<<"${line// | /$'\x1f'}"
    for i in 0 1; do parts[$i]=$(sed 's/^ *//; s/ *$//' <<<"${parts[$i]}"); done
    name=${parts[0]} state=${parts[1]}
    states+=("$state")
    if [ $# -gt 0 ] && [[ " $* " != *" $name "* ]]; then
        if ! cmp -s "$work/states/$state.state" "$out/states/$state.state"; then
            echo "scenes.sh: $name begins from the state $state, which has changed: draw it too" >&2
            bad=1
        fi
        continue
    fi
    mkdir -p "$out/$name"
    for scale in 1 2; do
        rm -f "$out/$name/${scale}x.png"
        env -i PATH="$PATH" HOME="$work/home" XDG_CACHE_HOME="$work/cache" FONTCONFIG_FILE="$fonts" NEXUS_SILENT=1 \
            TZ=UTC "$build/window_reference_shot" "$work/states/$state.state" "$out/$name/${scale}x.png" "$scale" \
            ${parts[@]+"${parts[@]:2}"} > "$work/said" 2>&1 || { echo "scenes.sh: $name at ${scale}x:"; cat "$work/said"; bad=1; }
    done
done < "$here/scenes.txt"
[ $bad = 0 ] || exit 1

rm -f "$out/states"/*
for state in $(printf '%s\n' "${states[@]}" | sort -u); do cp "$work/states/$state".{state,json} "$out/states/"; done
while read -r _ alike; do
    grep -qxF "#= $alike" "$here/scenes.txt" || { echo "scenes.sh: these look alike, so one of them shows nothing: $alike" >&2; bad=1; }
done < <(cd "$out" && sha256sum */1x.png | sed 's|/1x.png$||' | awk '{s[$1] = s[$1] " " $2; n[$1]++} END {for (h in s) if (n[h] > 1) print h s[h]}')
[ $bad = 0 ] || exit 1
{
    echo "Recorded by tools/window-reference/scenes.sh, by v1.0.80's own window ($tag). Never edited by hand."
    echo "v1.0.80's Prax: $(grep -o 'prax/tar.gz/[0-9a-f]\{40\}' "$source/CMakeLists.txt" | head -1 | sed 's|.*/||')"
    echo "Fonts (sha256):"
    sha256sum /usr/share/fonts/truetype/dejavu/DejaVuSans.ttf /usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf \
        /usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf
    echo "Pictures and states (sha256):"
    (cd "$out" && find . -type f ! -name RECORD.txt | sed 's|^\./||' | LC_ALL=C sort | xargs sha256sum)
} > "$out/RECORD.txt"
