#!/bin/sh
# Packs the Android app into a signed APK, with no Gradle (docs/android.md, "The app"): the manifest a configure wrote
# (BUILD/android/AndroidManifest.xml, cmake/android_manifest.xml.in) linked by aapt2 against the platform's android.jar,
# the activity's one Java class (src/android/.../NexusActivity.java) compiled by javac against the same android.jar and
# made classes.dex by d8, libnexus.so stripped into lib/arm64-v8a/ uncompressed, zipalign'd (the library on a 16 KiB
# page, as Android 15 and newer want), then signed by apksigner.
#
#   tools/android-apk.sh BUILD OUT.apk KEYSTORE
#
# BUILD    an Android build directory with libnexus.so built (cmake --build BUILD --target nexus_android)
# KEYSTORE a debug keystore (keytool -genkeypair ... -alias androiddebugkey -storepass android, docs/android.md): the APK
#          is a debug build, debuggable, signed with Android's debug convention (alias androiddebugkey, password
#          "android"). A release key is another layer's, never this script's.
#
# The SDK is ANDROID_HOME (build-tools 37.0.0 and platforms/android-35), the NDK ANDROID_NDK_ROOT (its llvm-strip), and
# Java 21's javac on the PATH (d8 and apksigner run on its java). The symbolised library stays in BUILD, for reading a
# crash's stack (docs/android.md).
set -eu

if [ $# -ne 3 ]; then
    echo "usage: tools/android-apk.sh BUILD OUT.apk KEYSTORE" >&2
    exit 2
fi
build=$1
out=$2
keystore=$3
: "${ANDROID_HOME:?set ANDROID_HOME to the Android SDK (build-tools 37.0.0, platforms/android-35)}"
: "${ANDROID_NDK_ROOT:?set ANDROID_NDK_ROOT to the Android NDK r30 (its llvm-strip)}"
tools=$ANDROID_HOME/build-tools/37.0.0
platform=$ANDROID_HOME/platforms/android-35/android.jar
case $(uname -s) in
    Darwin) ndk_host=darwin-x86_64 ;;
    *) ndk_host=linux-x86_64 ;;
esac
strip=$ANDROID_NDK_ROOT/toolchains/llvm/prebuilt/$ndk_host/bin/llvm-strip
manifest=$build/android/AndroidManifest.xml
library=$build/libnexus.so
java=$(cd "$(dirname "$0")/.." && pwd)/src/android

for need in "$tools/aapt2" "$tools/d8" "$tools/zipalign" "$tools/apksigner" "$platform" "$strip" "$manifest" "$library" \
    "$keystore" "$java"; do
    if [ ! -e "$need" ]; then
        echo "tools/android-apk.sh: $need is missing (docs/android.md, \"The app\", says what each needs)" >&2
        exit 1
    fi
done

if ! command -v javac > /dev/null; then
    echo "tools/android-apk.sh: javac is not on the PATH (Java 21's, for the activity's class)" >&2
    exit 1
fi

stage=$build/apk
rm -rf "$stage"
trap 'rm -rf "$stage"' EXIT
mkdir -p "$stage/lib/arm64-v8a" "$stage/classes" "$stage/dex"
# The activity's class, against the platform's classes alone (Java 8's language, which needs no desugaring and lets
# android.jar stand as the boot class path), then dex'd for the manifest's minSdk, 33.
find "$java" -name '*.java' > "$stage/sources.txt"
[ -s "$stage/sources.txt" ] || { echo "tools/android-apk.sh: no .java sources under $java" >&2; exit 1; }
javac -source 8 -target 8 -Xlint:-options -Werror -bootclasspath "$platform" -d "$stage/classes" @"$stage/sources.txt"
find "$stage/classes" -name '*.class' > "$stage/class-files.txt"
[ -s "$stage/class-files.txt" ] || { echo "tools/android-apk.sh: javac produced no .class files" >&2; exit 1; }
"$tools/d8" --release --min-api 33 --lib "$platform" --output "$stage/dex" @"$stage/class-files.txt"
# The manifest alone, against the platform's resources (the theme it names); --debug-mode makes it debuggable, so that
# `adb shell run-as` reaches the app's files.
"$tools/aapt2" link --debug-mode -I "$platform" --manifest "$manifest" -o "$stage/unaligned.apk"
"$strip" --strip-unneeded -o "$stage/lib/arm64-v8a/libnexus.so" "$library"
# The library stored, not deflated: the manifest's extractNativeLibs false has the system map it from the APK.
(cd "$stage" && python3 -I -c '
import sys, zipfile
with zipfile.ZipFile("unaligned.apk", "a") as apk:
    apk.write("dex/classes.dex", "classes.dex", compress_type=zipfile.ZIP_DEFLATED)
    apk.write("lib/arm64-v8a/libnexus.so", compress_type=zipfile.ZIP_STORED)
')
"$tools/zipalign" -f -P 16 4 "$stage/unaligned.apk" "$stage/aligned.apk"
"$tools/apksigner" sign --ks "$keystore" --ks-key-alias androiddebugkey --ks-pass pass:android --key-pass pass:android \
    --out "$stage/signed.apk" "$stage/aligned.apk"
"$tools/apksigner" verify "$stage/signed.apk"
mkdir -p "$(dirname "$out")"
mv -f "$stage/signed.apk" "$out"
echo "tools/android-apk.sh: $out ($(wc -c < "$out") bytes)"
