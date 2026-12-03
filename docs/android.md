# nexus on Android

A tablet first, then a phone: a third client of `nexus-server`, a thin portal like the desktop window and the iOS
app (`docs/ios.md`). It is built from the same sources as the iOS client, with the same in-app ssh. The layers, bottom
up, are the roadmap's `android-client` row (`docs/roadmap.sexp`); this page grows with them.

## Building

On a Linux machine with CMake, Ninja, the Android NDK r30, rustup with the Android target
(`rustup target add aarch64-linux-android`), which the Starlark policy runtime (policy/native, Rust) needs, and
qemu's user mode (`qemu-aarch64`, Ubuntu's `qemu-user`) to run the tests:

```sh
cmake -S . -B build-android -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=<ndk>/build/cmake/android.toolchain.cmake \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-33 -DCMAKE_BUILD_TYPE=Release
cmake --build build-android -j "$(nproc)"
ctest --test-dir build-android -L unit -j "$(nproc)"
```

`.github/android-ndk.sh CACHES` fetches the NDK into `CACHES` and checks it against the SHA-1 Google publishes.

- **arm64-v8a only**, and **API 33 (Android 13) or newer**: bionic has `backtrace` from 33, which Prax's failure
  report uses. A configure for another ABI or an older API fails, saying so (`cmake/android.cmake`).
- **The client alone**, as on iOS: no nexus-server, no terminal tabs, no attachments, nothing over Prax's
  `lib/process` (`src/build_parts.h`: `NEXUS_PROCESSES` is 0). An app has no ssh, shell or server to start.
- **Prax's TLS is off** for now: its Android backend is OpenSSL's, which needs libssl built for the target, and only
  the sprint tab's page uses it.

## Tests

Every test of an Android build runs on the build machine through `qemu-aarch64`, as a static program (bionic's
`libc.a`; a dynamic Android program needs Android's own loader). No device and no emulator: the shared libraries'
unit tests run as the desktop runs them, with `android_unit_build_parts` (the build holds no processes and is Android
arm64's) and its reversed witness. ci.yml's `android` job runs the `tier_pr` tests on every pull request, inside its
2 minutes, from a build directory and an NDK that `cache-warm.yml` keeps warm on each Linux runner. The tests too slow through qemu for a pull request (`tests/tiers.txt`) run in nightly.yml's `android-nightly`, with every other test of the build.
