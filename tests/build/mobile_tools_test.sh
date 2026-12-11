#!/bin/sh
# Deterministic Linux-runnable unit tests for tools/nexus-ios-gate, tools/ios-device-run, and tools/android-apk.sh.
# Zero network, zero real clock, zero Xcode/Android SDK required.
# Usage: sh tests/build/mobile_tools_test.sh <repo-root> <work-dir>
set -eu

root=${1:?usage: mobile_tools_test.sh <repo-root> <work-dir>}
work=${2:?usage: mobile_tools_test.sh <repo-root> <work-dir>}
rm -rf "$work"
mkdir -p "$work"

failures=0
check() {
    name=$1
    shift
    if "$@"; then
        echo "ok   $name"
    else
        echo "FAIL $name" >&2
        failures=$((failures + 1))
    fi
}

# 1. POSIX shell syntax check on all 3 scripts
check "sh -n nexus-ios-gate" sh -n "$root/tools/nexus-ios-gate"
check "sh -n ios-device-run" sh -n "$root/tools/ios-device-run"
check "sh -n android-apk.sh" sh -n "$root/tools/android-apk.sh"

check "bash -n nexus-ios-gate" bash -n "$root/tools/nexus-ios-gate"

# 2. nexus-ios-gate full test suite + verify LC_ALL is not overwritten when execing SHELL
check "gate_test.sh" sh "$root/tests/ios/gate_test.sh" "$root/tools/nexus-ios-gate"
mkdir -p "$work/gate_bin"
cat > "$work/gate_bin/fake_shell" <<'STUB'
#!/bin/sh
printf 'LC_ALL=%s\n' "${LC_ALL:-}"
STUB
chmod +x "$work/gate_bin/fake_shell"
gate_q="'\''"
gate_lc_cmd=$(printf 'exec "$SHELL" -l -c '\''%s'\''' "${gate_q}nexus-server${gate_q} ${gate_q}new${gate_q}")
gate_lc_out=$(LC_ALL=en_US.UTF-8 SHELL="$work/gate_bin/fake_shell" SSH_ORIGINAL_COMMAND="$gate_lc_cmd" sh "$root/tools/nexus-ios-gate")
check "nexus-ios-gate preserves LC_ALL=en_US.UTF-8" test "$gate_lc_out" = "LC_ALL=en_US.UTF-8"

# 3. ios-device-run argument and injection validation
expect_rc() {
    want=$1
    shift
    set +e
    "$@" >/dev/null 2>&1
    got=$?
    set -e
    [ "$got" -eq "$want" ]
}

check "ios-device-run refuses missing args" expect_rc 2 sh "$root/tools/ios-device-run"
check "ios-device-run refuses CMake injection in TEAM_ID" \
    expect_rc 2 sh "$root/tools/ios-device-run" "TEAM;evil" "00008120-0001" "$work/b" "$work/o"
check "ios-device-run refuses regex metachar in DEVICE_UDID" \
    expect_rc 2 sh "$root/tools/ios-device-run" "ABC123DEF4" ".*" "$work/b" "$work/o"
check "ios-device-run refuses slash in DEVICE_UDID" \
    expect_rc 2 sh "$root/tools/ios-device-run" "ABC123DEF4" "../evil" "$work/b" "$work/o"
check "ios-device-run fails closed when nexus.app missing" \
    expect_rc 1 sh "$root/tools/ios-device-run" "ABC123DEF4" "00008120-0001" "$work/missing" "$work/o"

# 4. android-apk.sh validation + hermetic atomic output & cleanup tests
check "android-apk.sh refuses missing args" expect_rc 2 sh "$root/tools/android-apk.sh"

fake_sdk="$work/sdk"
fake_ndk="$work/ndk"
fake_bin="$work/bin"
fake_build="$work/android-build"
case $(uname -s) in
    Darwin) ndk_host=darwin-x86_64 ;;
    *) ndk_host=linux-x86_64 ;;
esac
mkdir -p "$fake_sdk/build-tools/37.0.0" "$fake_sdk/platforms/android-35" \
         "$fake_ndk/toolchains/llvm/prebuilt/$ndk_host/bin" \
         "$fake_bin" "$fake_build/android"
: > "$fake_sdk/platforms/android-35/android.jar"
: > "$fake_build/android/AndroidManifest.xml"
printf 'ELF' > "$fake_build/libnexus.so"
: > "$work/debug.keystore"

# Stub javac, d8, aapt2, llvm-strip, zipalign, apksigner
cat > "$fake_bin/javac" <<'STUB'
#!/bin/sh
out=""
while [ $# -gt 0 ]; do
    if [ "$1" = "-d" ]; then out=$2; shift 2; else shift; fi
done
printf 'CAFE' > "$out/NexusActivity.class"
STUB
cat > "$fake_sdk/build-tools/37.0.0/d8" <<'STUB'
#!/bin/sh
out=""
while [ $# -gt 0 ]; do
    if [ "$1" = "--output" ]; then out=$2; shift 2; else shift; fi
done
printf 'DEX' > "$out/classes.dex"
STUB
cat > "$fake_sdk/build-tools/37.0.0/aapt2" <<'STUB'
#!/bin/sh
out=""
while [ $# -gt 0 ]; do
    if [ "$1" = "-o" ]; then out=$2; shift 2; else shift; fi
done
python3 -I -c 'import sys, zipfile; zipfile.ZipFile(sys.argv[1], "w").writestr("AndroidManifest.xml", "m")' "$out"
STUB
cat > "$fake_ndk/toolchains/llvm/prebuilt/$ndk_host/bin/llvm-strip" <<'STUB'
#!/bin/sh
out=""
while [ $# -gt 0 ]; do
    if [ "$1" = "-o" ]; then out=$2; shift 2; else shift; fi
done
printf 'STRIPPED' > "$out"
STUB
cat > "$fake_sdk/build-tools/37.0.0/zipalign" <<'STUB'
#!/bin/sh
while [ $# -gt 2 ]; do shift; done
cp "$1" "$2"
STUB
cat > "$fake_sdk/build-tools/37.0.0/apksigner" <<'STUB'
#!/bin/sh
if [ "$1" = "verify" ]; then
    [ "${FAIL_VERIFY:-0}" = "0" ] || exit 1
    exit 0
fi
out=""
last=""
while [ $# -gt 0 ]; do
    if [ "$1" = "--out" ]; then out=$2; shift 2; else last=$1; shift; fi
done
cp "$last" "$out"
STUB
chmod +x "$fake_bin/javac" \
    "$fake_sdk/build-tools/37.0.0/d8" \
    "$fake_sdk/build-tools/37.0.0/aapt2" \
    "$fake_sdk/build-tools/37.0.0/zipalign" \
    "$fake_sdk/build-tools/37.0.0/apksigner" \
    "$fake_ndk/toolchains/llvm/prebuilt/$ndk_host/bin/llvm-strip"

# Happy path: creates verified APK atomically and cleans up $build/apk stage
out_ok="$work/out/app.apk"
check "android-apk.sh happy path creates APK" \
    env PATH="$fake_bin:$PATH" ANDROID_HOME="$fake_sdk" ANDROID_NDK_ROOT="$fake_ndk" \
    sh "$root/tools/android-apk.sh" "$fake_build" "$out_ok" "$work/debug.keystore"
check "android-apk.sh happy path wrote out.apk" test -s "$out_ok"
check "android-apk.sh happy path cleaned stage" test ! -e "$fake_build/apk"

# Failure path: apksigner verify fails -> unverified out.apk MUST NOT be written and stage MUST be cleaned up
out_bad="$work/out/bad.apk"
check "android-apk.sh fails closed when apksigner verify fails" \
    expect_rc 1 env FAIL_VERIFY=1 PATH="$fake_bin:$PATH" ANDROID_HOME="$fake_sdk" ANDROID_NDK_ROOT="$fake_ndk" \
    sh "$root/tools/android-apk.sh" "$fake_build" "$out_bad" "$work/debug.keystore"
check "android-apk.sh did not leave unverified bad.apk" test ! -e "$out_bad"
check "android-apk.sh cleaned stage on failure" test ! -e "$fake_build/apk"

rm -rf "$work"
[ "$failures" -eq 0 ] || { echo "mobile_tools_test: $failures failed" >&2; exit 1; }
echo "mobile_tools_test: all passed"
