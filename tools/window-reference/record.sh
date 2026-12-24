#!/usr/bin/env bash
# Records the reference pictures of v1.0.80's window (README.md): made-up states, each drawn by v1.0.80 itself, headless,
# on Prax's CPU renderer, at 1000x780 and at scales 1 and 2. On Linux with clang and the packages of v1.0.80's window
# (its docs/setup.md: Wayland, libdecor, xkbcommon, Vulkan, fontconfig) and fonts-dejavu-core; no display is opened.
#
#   record.sh <checkout of v1.0.80> <build directory> <out: tests/fixtures/window-reference>
#
# The checkout is a throwaway one: one line of its src/main.cpp is changed, the scale a --windowed screenshot is drawn at
# (a constant 2 there), so that it can be asked for. Nothing else of v1.0.80 is.
set -euo pipefail
source=$(cd "${1:?usage: record.sh <v1.0.80> <build> <out>}" && pwd)
rm -rf "${3:?}"          # all of it is made here
mkdir -p "${2:?}" "$3"
build=$(cd "$2" && pwd)
out=$(cd "$3" && pwd)
here=$(cd "$(dirname "$0")" && pwd)
tag=6f6b54693ddc3c9c67b915225ff9129fefcf192d   # v1.0.80

[ "$(git -C "$source" rev-parse HEAD)" = "$tag" ] || { echo "record.sh: $source is not v1.0.80 ($tag)" >&2; exit 1; }
git -C "$source" checkout -q -- src/main.cpp
line='float w = 1000, h = 780, ratio = 2;'
[ "$(grep -cF "$line" "$source/src/main.cpp")" = 1 ] || { echo "record.sh: src/main.cpp has no such line: $line" >&2; exit 1; }
sed -i "s/$line/float w = 1000, h = 780, ratio = float(std::atof(std::getenv(\"NEXUS_REFERENCE_SCALE\")));/" "$source/src/main.cpp"
trap 'git -C "$source" checkout -q -- src/main.cpp' EXIT

cmake -S "$source" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DNEXUS_WINDOW=ON \
    "-DCMAKE_PROJECT_nexus_INCLUDE=$here/project.cmake" > "$build/configure.log" || { tail -30 "$build/configure.log" >&2; exit 1; }
cmake --build "$build" --target nexus window_reference_states

work=$(mktemp -d)
"$build/window_reference_states" "$work"
cp "$here/fonts.conf" "$out/fonts.conf"
export FONTCONFIG_FILE="$out/fonts.conf"
for state in "$work"/*.state; do
    name=$(basename "$state" .state)
    mkdir -p "$out/$name"
    cp "$state" "$out/$name/v1.state"
    cp "$work/$name.json" "$out/$name/facts.json"
    flags=()
    case $name in
        empty) ;;   # it has no tab to select
        session-menu) flags=(--tab 1 --session-menu) ;;
        other-tab) flags=(--tab 2) ;;
        hidden) flags=(--tab 1 --hide-mode) ;;
        help-sheet) flags=(--tab 1 --help-sheet) ;;
        *) flags=(--tab 1) ;;
    esac
    for scale in 1 2; do
        mkdir -p "$work/home"
        env -i PATH="$PATH" HOME="$work/home" XDG_CACHE_HOME="$work/cache" FONTCONFIG_FILE="$FONTCONFIG_FILE" \
            NEXUS_REFERENCE_SCALE=$scale NEXUS_SILENT=1 TZ=UTC \
            "$build/nexus" --windowed "${flags[@]}" --state "$state" --size 1000x780 --screenshot "$out/$name/${scale}x.png"
        rm -rf "$work/home"
    done
done
rm -rf "$work"
{
    echo "Recorded by tools/window-reference/record.sh from v1.0.80 ($tag). Never edited by hand."
prax=$(grep -rhoE 'prax/(tar\.gz|archive)/[0-9a-f]{40}' "$source/CMakeLists.txt" "$source/cmake" | grep -oE '[0-9a-f]{40}' | sort -u)
    [ "$(wc -w <<<"$prax")" = 1 ] || { echo "record.sh: v1.0.80 names no one Prax commit: '$prax'" >&2; exit 1; }
    echo "Prax: $prax"
    echo "Drawn on: $(uname -m), $(clang++ --version | head -1)"
    echo "Fonts and files (sha256):"
    sha256sum /usr/share/fonts/truetype/dejavu/DejaVuSans.ttf /usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf \
        /usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf
    (cd "$out" && find . -type f ! -name RECORD.txt | sed 's|^\./||' | LC_ALL=C sort | xargs sha256sum)
} > "$out/RECORD.txt"
