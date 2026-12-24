#!/usr/bin/env bash
# Draws every scene of scenes.txt with v1.0.80, at scales 1 and 2, in the build directory record.sh configured (it builds
# the two programs it needs there). With no name it draws them all, and says in RECORD.txt what they were drawn with.
#
#   scenes.sh <build directory> <out: tests/fixtures/window-scenes> [<name> ...]
set -uo pipefail
build=$(cd "${1:?usage: scenes.sh <build> <out> [name ...]}" && pwd)
mkdir -p "${2:?}"
out=$(cd "$2" && pwd)
shift 2
here=$(cd "$(dirname "$0")" && pwd)
states="$out/states"
mkdir -p "$states"
cmake --build "$build" --target window_reference_shot window_reference_scene_states > "$build/scenes-build.log" 2>&1 \
    || { tail -30 "$build/scenes-build.log" >&2; exit 1; }
"$build/window_reference_scene_states" "$states" || exit 1
work=$(mktemp -d)
bad=0
while IFS= read -r line; do
    case $line in ''|\#*) continue ;; esac
    IFS=$'\x1f' read -r -a parts <<<"${line// | /$'\x1f'}"
    for i in 0 1; do parts[$i]=$(sed 's/^ *//; s/ *$//' <<<"${parts[$i]}"); done
    name=${parts[0]}
    if [ $# -gt 0 ] && [[ " $* " != *" $name "* ]]; then continue; fi
    mkdir -p "$out/$name" "$work/home"
    for scale in 1 2; do
        env -i PATH="$PATH" HOME="$work/home" XDG_CACHE_HOME="$work/cache" FONTCONFIG_FILE="$here/fonts.conf" NEXUS_SILENT=1 \
            TZ=UTC "$build/window_reference_shot" "$states/${parts[1]}.state" "$out/$name/${scale}x.png" "$scale" \
            ${parts[@]+"${parts[@]:2}"} > "$work/said" 2>&1 || { echo "scenes.sh: $name at ${scale}x:"; cat "$work/said"; bad=1; }
    done
done < "$here/scenes.txt"
rm -rf "$work"
if [ $# -eq 0 ]; then
    {
        echo "Recorded by tools/window-reference/scenes.sh, by v1.0.80's own window. Never edited by hand."
        echo "Fonts (sha256):"
        sha256sum /usr/share/fonts/truetype/dejavu/DejaVuSans.ttf /usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf \
            /usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf
        echo "Pictures (sha256):"
        (cd "$out" && find . -name '*.png' | sed 's|^\./||' | LC_ALL=C sort | xargs sha256sum)
    } > "$out/RECORD.txt"
fi
exit $bad
