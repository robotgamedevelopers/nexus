#!/usr/bin/env bash
# Offline regression checks for .github/ and tools/ packaging & CI scripts.
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/packaging-scripts-test.XXXXXX")
trap 'rm -rf "$work"' EXIT

# 1. model-jobs.sh must reject backslashes in run/skip regexes (not treat \; as literal semicolon).
shards="$work/shards.txt"
cat > "$shards" <<'EOF'
bad_bs pr foo\bar - -
EOF
if MODEL_SHARDS="$shards" bash "$repo/.github/model-jobs.sh" false > "$work/mj.out" 2> "$work/mj.err"; then
  echo "FAIL: model-jobs.sh accepted a backslash in regex" >&2
  exit 1
fi
grep -q "backslash" "$work/mj.err"
echo "model-jobs.sh backslash refusal: ok"

# 2. tailscale-status.sh must emit valid JSON when DESCRIPTION has newlines, tabs, quotes, and backslashes.
mkdir -p "$work/bin"
cat > "$work/bin/curl" <<EOF
#!/usr/bin/env bash
while [ \$# -gt 0 ]; do
  case "\$1" in
    -d) printf '%s' "\$2" > "$work/status-body.json"; shift 2 ;;
    -w) printf '%s' "201"; shift 2 ;;
    *) shift ;;
  esac
done
EOF
chmod +x "$work/bin/curl"
PATH="$work/bin:$PATH" \
  GH_TOKEN=dummy GITHUB_REPOSITORY=org/repo OS=linux SHA=deadbeef \
  STATE=failure TARGET="https://example.invalid/run/1" \
  DESCRIPTION=$'line1\t"quoted"\\slash\nline2' \
  bash "$repo/.github/tailscale-status.sh" > /dev/null
python3 -I - "$work/status-body.json" <<'PY_JSON'
import json, sys
with open(sys.argv[1], encoding="utf-8") as f:
    obj = json.load(f)
assert obj["state"] == "failure"
assert obj["context"] == "tailscale-linux"
assert "\n" in obj["description"] and "\t" in obj["description"]
assert '"quoted"\\slash' in obj["description"]
PY_JSON
echo "tailscale-status.sh JSON escaping: ok"

# 3. build-tests.sh --pack must clean up its pack.* temp dir if zstd/tar fails, and handle spaced target paths.
mkdir -p "$work/bdir/sub dir" "$work/packtmp"
printf 'not-an-elf' > "$work/bdir/sub dir/prog"
cat > "$work/bdir/CTestTestfile.cmake" <<'EOF'
add_test(t1 "echo" "ok")
EOF
cat > "$work/bdir/test-targets.txt" <<'EOF'
t1 tgt1
EOF
cat > "$work/bdir/target-files.txt" <<EOF
tgt1 $work/bdir/sub dir/prog
EOF
mkdir -p "$work/failbin"
cat > "$work/failbin/zstd" <<'EOF'
#!/bin/sh
exit 1
EOF
chmod +x "$work/failbin/zstd"
if PATH="$work/failbin:$PATH" RUNNER_TEMP="$work/packtmp" \
  bash "$repo/.github/build-tests.sh" --pack "$work/out.tar.zst" "$work/bdir" -R '^t1$' > /dev/null 2>&1; then
  echo "FAIL: build-tests.sh --pack succeeded with failing zstd" >&2
  exit 1
fi
if [ -n "$(ls -A "$work/packtmp")" ]; then
  echo "FAIL: build-tests.sh --pack leaked staging directory in $work/packtmp" >&2
  exit 1
fi
bash "$repo/.github/build-tests.sh" --pack "$work/out.tar" "$work/bdir" -R '^t1$' > /dev/null
tar -tf "$work/out.tar" | grep -qF "sub dir/prog"
# Missing unbuilt directory must report "was not built", not "is outside" after a failed cd.
cat > "$work/bdir/target-files.txt" <<EOF
tgt1 $work/bdir/sub dir/prog
tgt_missing $work/bdir/missing dir/prog
EOF
cat > "$work/bdir/CTestTestfile.cmake" <<'EOF'
add_test(t1 "echo" "ok")
add_test(t_miss "echo" "ok")
add_test(t_empty "echo" "ok")
EOF
cat > "$work/bdir/test-targets.txt" <<'EOF'
t1 tgt1
t_miss tgt_missing
t_empty
EOF
if bash "$repo/.github/build-tests.sh" --pack "$work/miss.tar" "$work/bdir" -R '^t_miss$' > "$work/miss.out" 2>&1; then
  echo "FAIL: build-tests.sh --pack succeeded for unbuilt missing dir target" >&2
  exit 1
fi
grep -q "was not built" "$work/miss.out"
! grep -q "is outside" "$work/miss.out"
# Selection with zero binary targets must pack cleanly without unbound-array or empty-tar failure.
bash "$repo/.github/build-tests.sh" --pack "$work/empty.tar" "$work/bdir" -R '^t_empty$' > /dev/null
test -s "$work/empty.tar"
echo "build-tests.sh --pack cleanup, spaces, missing-dir & empty: ok"

# 4. source-times.sh apply must clean up its temporary files even if touch fails.
mkdir -p "$work/strepo" "$work/sttmp"
git -C "$work/strepo" init -q
printf 'a\n' > "$work/strepo/a.txt"
git -C "$work/strepo" add a.txt
git -C "$work/strepo" -c user.name=t -c user.email=t@example.invalid commit -q -m init
(cd "$work/strepo" && bash "$repo/.github/source-times.sh" record "$work/st-manifest") > /dev/null
cat > "$work/failbin/touch" <<'EOF'
#!/bin/sh
exit 1
EOF
chmod +x "$work/failbin/touch"
if (cd "$work/strepo" && PATH="$work/failbin:$PATH" TMPDIR="$work/sttmp" \
  bash "$repo/.github/source-times.sh" apply "$work/st-manifest") > /dev/null 2>&1; then
  echo "FAIL: source-times.sh apply succeeded with failing touch" >&2
  exit 1
fi
if [ -n "$(ls -A "$work/sttmp")" ]; then
  echo "FAIL: source-times.sh apply leaked temp files in $work/sttmp" >&2
  exit 1
fi
echo "source-times.sh apply cleanup: ok"

# 5. tools/android-apk.sh must quote @argfile paths with spaces and create missing output parent dirs.
mkdir -p "$work/sdk/build-tools/37.0.0" "$work/sdk/platforms/android-35" \
  "$work/ndk/toolchains/llvm/prebuilt/linux-x86_64/bin" "$work/apk build/android" "$work/apkbin"
touch "$work/sdk/platforms/android-35/android.jar" "$work/apk build/android/AndroidManifest.xml" \
  "$work/apk build/libnexus.so" "$work/apk.keystore"
cat > "$work/sdk/build-tools/37.0.0/aapt2" <<'EOF'
#!/bin/sh
out=""
while [ $# -gt 0 ]; do
  case "$1" in -o) out=$2; shift 2 ;; *) shift ;; esac
done
python3 -I - "$out" <<'PY_APK'
import sys, zipfile
with zipfile.ZipFile(sys.argv[1], "w") as z:
    z.writestr("AndroidManifest.xml", b"m")
PY_APK
EOF
cat > "$work/sdk/build-tools/37.0.0/d8" <<'EOF'
#!/bin/sh
out=""
while [ $# -gt 0 ]; do
  case "$1" in --output) out=$2; shift 2 ;; *) shift ;; esac
done
touch "$out/classes.dex"
EOF
cat > "$work/sdk/build-tools/37.0.0/zipalign" <<'EOF'
#!/bin/sh
cp "$5" "$6"
EOF
cat > "$work/sdk/build-tools/37.0.0/apksigner" <<'EOF'
#!/bin/sh
if [ "$1" = sign ]; then
  out=""
  src=""
  while [ $# -gt 0 ]; do
    case "$1" in --out) out=$2; shift 2 ;; --*) shift 2 ;; *) src=$1; shift ;; esac
  done
  cp "$src" "$out"
fi
EOF
cat > "$work/ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip" <<'EOF'
#!/bin/sh
out=""
src=""
while [ $# -gt 0 ]; do
  case "$1" in -o) out=$2; shift 2 ;; -*) shift ;; *) src=$1; shift ;; esac
done
cp "$src" "$out"
EOF
cat > "$work/apkbin/javac" <<'EOF'
#!/bin/sh
dir=""
arg=""
while [ $# -gt 0 ]; do
  case "$1" in
    -d) dir=$2; shift 2 ;;
    @*) arg=${1#@}; shift ;;
    *) shift ;;
  esac
done
grep -q '^".*"$' "$arg"
mkdir -p "$dir/p"
touch "$dir/p/A.class"
EOF
chmod +x "$work/sdk/build-tools/37.0.0/"* "$work/ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip" "$work/apkbin/javac"
ANDROID_HOME="$work/sdk" ANDROID_NDK_ROOT="$work/ndk" PATH="$work/apkbin:$PATH" \
  sh "$repo/tools/android-apk.sh" "$work/apk build" "$work/new dir/out.apk" "$work/apk.keystore" > /dev/null
test -f "$work/new dir/out.apk"
echo "android-apk.sh @argfile quoting & output dir: ok"

# 6. tools/ios-device-run must skip a malformed profile missing ExpirationDate rather than aborting under set -eu.
mkdir -p "$work/ioshome/Library/Developer/Xcode/UserData/Provisioning Profiles" "$work/iosbuild/nexus.app" \
  "$work/iosout" "$work/iosbin"
touch "$work/ioshome/Library/Developer/Xcode/UserData/Provisioning Profiles/bad.mobileprovision" \
  "$work/ioshome/Library/Developer/Xcode/UserData/Provisioning Profiles/good.mobileprovision"
cat > "$work/iosbin/security" <<'EOF'
#!/bin/sh
if [ "$4" = "${4%good.mobileprovision}" ]; then
  printf '%s\n' '<plist><string>DEV-1</string></plist>'
else
  printf '%s\n' '<plist><string>DEV-1</string><key>GOOD</key></plist>'
fi
EOF
cat > "$work/iosbin/plutil" <<'EOF'
#!/bin/sh
case "$2" in
  Entitlements.application-identifier) printf 'TEAM1.com.robotgamedevelopers.nexus\n' ;;
  ExpirationDate)
    if grep -q '<key>GOOD</key>' "$6"; then printf '2099-01-01T00:00:00Z\n'; else exit 1; fi ;;
  DeveloperCertificates.0) printf 'QQ==\n' ;;
  Entitlements) cp "$6" "$5" ;;
esac
EOF
cat > "$work/iosbin/openssl" <<'EOF'
#!/bin/sh
printf 'SHA1 Fingerprint=AA:BB\n'
EOF
cat > "$work/iosbin/codesign" <<'EOF'
#!/bin/sh
exit 0
EOF
cat > "$work/iosbin/xcrun" <<'EOF'
#!/bin/sh
exit 0
EOF
chmod +x "$work/iosbin/"*
HOME="$work/ioshome" PATH="$work/iosbin:$PATH" \
  sh "$repo/tools/ios-device-run" TEAM1 DEV-1 "$work/iosbuild" "$work/iosout" > /dev/null
echo "ios-device-run profile loop & ExpirationDate guard: ok"

# 7. tools/nexus-deploy-main PASS regex must not truncate on 'n'.
re=$(sed -n "s/^PASS=\$(grep -oE '\\(.*\\)' .*$/\\1/p" "$repo/tools/nexus-deploy-main")
got=$(printf '100%% tests passed, 0 tests failed out of 28, none skipped\n' | grep -oE "$re")
test "$got" = "100% tests passed, 0 tests failed out of 28, none skipped"
echo "nexus-deploy-main PASS regex: ok"

echo "packaging-scripts-test: ALL PASSED"
