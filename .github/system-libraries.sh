#!/usr/bin/env bash
# The programs nexus ships load only the operating system's own libraries: nothing from Homebrew, MacPorts, a
# distribution's add-on packages or the build machine. A library a package manager put there can be upgraded or removed
# under an installed nexus and stop it starting (protobuf and abseil from Homebrew did so until nexus wrote mosh's one
# message itself: src/link/instruction). This is the guard that keeps such a library from coming back.
#
#   system-libraries.sh <program or .app>...   check what each built program loads
#   system-libraries.sh --listing macos|linux <file>   check a saved listing (`otool -L`, or `readelf -d`'s NEEDED lines)
#   system-libraries.sh --selftest             the planted listings in tests/ci/system-libraries
#
# macOS: every library `otool -L` names must be the system's, under /usr/lib/ or /System/Library/ (an .app is checked
# file by file, every Mach-O in it). Linux: every library the program names itself (readelf's NEEDED; `ldd`'s full
# list, with what those pull in, is printed beside it) must be one of the allowed below. Exits 1 naming each library
# that is not, and on a program it cannot read or a listing with no library at all.
set -uo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)

# Linux: the shared libraries nexus may name, and why each is there. A new one fails until it is decided here.
linux_allowed=(
  libc.so.6               # the C library
  libm.so.6               # the C library's maths
  libstdc++.so.6          # the C++ standard library the distribution's clang links
  libgcc_s.so.1           # the compiler's runtime: unwinding for C++ exceptions
  ld-linux-x86-64.so.2    # the dynamic loader (x86-64)
  ld-linux-aarch64.so.1   # the dynamic loader (arm64)
  libz.so.1               # zlib: mosh's compressor on the link (macOS: the SDK's /usr/lib/libz)
  libcrypto.so.3          # OpenSSL's libcrypto: mosh's AES on the link (macOS: CommonCrypto, part of the system)
)

# Prints each library of an `otool -L` listing that is not the system's; the listing's lines naming the file checked
# (ending in a colon) are not libraries. Exit 2 when the listing names no library at all.
macos_offenders() {
  local listing=$1 count=0 line lib
  while IFS= read -r line; do
    case "$line" in
      *:) continue ;;
      "") continue ;;
    esac
    lib=$(printf '%s\n' "$line" | sed -E 's/^[[:space:]]+//; s/ \(compatibility version.*$//')
    count=$((count + 1))
    case "$lib" in
      /usr/lib/*|/System/Library/*) ;;
      *) printf '%s\n' "$lib" ;;
    esac
  done < "$listing"
  [ "$count" -gt 0 ] || return 2
}

# Prints each NEEDED library of a `readelf -d` listing that is not allowed. Exit 2 when it names none.
linux_offenders() {
  local listing=$1 count=0 lib allowed ok
  while IFS= read -r lib; do
    count=$((count + 1))
    ok=0
    for allowed in "${linux_allowed[@]}"; do
      [ "$lib" = "$allowed" ] && ok=1
    done
    [ "$ok" -eq 1 ] || printf '%s\n' "$lib"
  done < <(sed -nE 's/.*NEEDED\)?[[:space:]]+Shared library: \[(.*)\].*/\1/p' "$listing")
  [ "$count" -gt 0 ] || return 2
}

# Checks one listing; prints the verdict. Returns 0 clean, 1 an offender or nothing listed.
check_listing() {
  local os=$1 listing=$2 name=$3 offenders rc fix
  fix="build it into nexus instead"
  [ "$os" = linux ] && fix="build it into nexus instead, or decide it in linux_allowed there with why"
  offenders=$("${os}_offenders" "$listing")
  rc=$?
  if [ "$rc" -eq 2 ]; then
    echo "::error title=system libraries::$name: the listing names no library at all, so nothing was checked"
    return 1
  fi
  if [ -n "$offenders" ]; then
    while IFS= read -r lib; do
      echo "::error title=system libraries::$name loads $lib, which is not the operating system's. nexus ships with the system's libraries only (.github/system-libraries.sh says why): $fix"
    done <<< "$offenders"
    return 1
  fi
  echo "$name: the system's libraries only"
}

# The Mach-O files of a program or an .app.
macho_files() {
  local path=$1 f
  if [ -d "$path" ]; then
    while IFS= read -r f; do
      if file -b "$f" | grep -q 'Mach-O'; then printf '%s\n' "$f"; fi
    done < <(find "$path" -type f | sort)
  else
    printf '%s\n' "$path"
  fi
}

check_programs() {
  local bad=0 checked=0 path real f listing
  listing=$(mktemp "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/system-libraries.XXXXXX")
  trap 'rm -f "$listing"' RETURN
  local seen=" "
  for path in "$@"; do
    if [ ! -e "$path" ]; then
      echo "::error title=system libraries::$path does not exist: build it first"
      bad=1
      continue
    fi
    case "$(uname -s)" in
      Darwin)
        while IFS= read -r f; do
          real=$(cd "$(dirname "$f")" && pwd -P)/$(basename "$f")
          real=$(readlink -f "$real" 2>/dev/null || printf '%s' "$real")
          case "$seen" in *" $real "*) continue ;; esac
          seen="$seen$real "
          if ! otool -L "$real" > "$listing" 2>&1; then
            echo "::error title=system libraries::otool -L could not read $f"; cat "$listing"; bad=1; continue
          fi
          checked=$((checked + 1))
          check_listing macos "$listing" "$f" || bad=1
        done < <(macho_files "$path")
        ;;
      Linux)
        real=$(readlink -f "$path")
        case "$seen" in *" $real "*) continue ;; esac
        seen="$seen$real "
        readelf=$(command -v readelf || command -v llvm-readelf || true)
        if [ -z "$readelf" ]; then
          echo "::error title=system libraries::neither readelf nor llvm-readelf is on PATH (binutils or llvm)"; return 1
        fi
        if ! "$readelf" -d "$real" > "$listing" 2>&1; then
          echo "::error title=system libraries::$readelf -d could not read $path"; cat "$listing"; bad=1; continue
        fi
        checked=$((checked + 1))
        echo "$path ($real), as ldd resolves it:"
        ldd "$real" | sed 's/^/  /'
        check_listing linux "$listing" "$path" || bad=1
        ;;
      *)
        echo "::error title=system libraries::no check for $(uname -s)"; return 1 ;;
    esac
  done
  if [ "$checked" -eq 0 ]; then
    echo "::error title=system libraries::no program was checked"
    return 1
  fi
  return "$bad"
}

selftest() {
  local dir="$here/tests/ci/system-libraries" bad=0
  expect() {
    local want=$1 os=$2 file=$3 got
    if check_listing "$os" "$dir/$file" "$file" > /dev/null 2>&1; then got=pass; else got=fail; fi
    if [ "$got" = "$want" ]; then
      echo "system-libraries.sh $file: $got, as planted"
    else
      echo "::error title=system-libraries.sh self-test::$file came out $got, not $want"
      bad=1
    fi
  }
  expect pass macos macos-system.txt
  expect fail macos macos-homebrew.txt
  expect fail macos macos-rpath.txt
  expect fail macos empty.txt
  expect pass linux linux-system.txt
  expect fail linux linux-protobuf.txt
  expect fail linux empty.txt
  local said
  said=$(check_listing macos "$dir/macos-homebrew.txt" planted 2>&1)
  if ! grep -q "loads /opt/homebrew/opt/protobuf/lib/libprotobuf-lite" <<< "$said"; then
    echo "::error title=system-libraries.sh self-test::the check did not name the Homebrew library"; bad=1
  fi
  return "$bad"
}

case "${1:-}" in
  --selftest) selftest; exit $? ;;
  --listing)
    [ $# -eq 3 ] || { echo "usage: system-libraries.sh --listing macos|linux <file>" >&2; exit 2; }
    check_listing "$2" "$3" "$3"; exit $? ;;
  ""|-h|--help)
    sed -n '2,14p' "$0" | sed 's/^# \{0,1\}//'; [ $# -gt 0 ]; exit $? ;;
  *) check_programs "$@"; exit $? ;;
esac
