# nexus on Android

A tablet first, then a phone: a third client of `nexus-server`, a thin portal like the desktop window and the iOS
app (`docs/ios.md`). It is built from the same sources as the iOS client, with the same in-app ssh. The layers, bottom
up, are the roadmap's `android-client` row (`docs/roadmap.sexp`); this page grows with them.

## Building

On a Linux machine with CMake, Ninja, the Android NDK r30, rustup with the Android target
(`rustup target add aarch64-linux-android`), which the Starlark policy runtime (policy/native, Rust) needs, and
qemu's user mode (`qemu-aarch64`, Ubuntu's `qemu-user`) to run the tests:

```sh
# Legacy v1 Android client (for v2 core cross-compile, configure core/ directly: cmake -S core ...)
cmake -S . -B build-android -G Ninja -DNEXUS_V1_LEGACY=ON \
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

## Reaching the server

As the iOS app does (`docs/ios.md`, "Reaching the server"), and with the same code: over ssh inside the app
(`src/link/inapp_ssh.h`, libssh2 over OpenSSL's libcrypto, both built from source at iOS's pins by
`cmake/ios_link.cmake`) it runs `nexus-server new` on the server's machine, then keeps mosh's session to the port and
key that prints (`src/link/client.h`).

- **Post-quantum key exchange only:** `mlkem768x25519-sha256`, and a server whose sshd does not allow it is refused at
  the handshake, never met with a classical exchange.
- **The device's key** is an ECDSA P-256 key the app makes on first use, kept as SEC1 PEM in `ssh-key`, mode 0600, in
  `no_backup`, the app's no-backup files directory, with backups off (`allowBackup="false"`): a file of nexus's, as
  AGENTS.md has every key, and never in a backup. Its public line goes into the server's
  `~/.ssh/authorized_keys` behind `tools/nexus-ios-gate`, exactly as an iPhone's does.
- **The server's host key** is trusted on first use and kept in `known_hosts` in `no_backup`, beside the device's key
  (`src/main_android.cpp` gives the in-app ssh that directory); a different key later is refused.

`android_ssh_unit` runs iOS's own cases of the in-app ssh (`tests/ios/ssh_unit.cpp`) through qemu.
`android_ssh_functional` runs it end to end through qemu against iOS's fixture (`tests/ios/sshd_fixture.sh`): an sshd
of the test's own on 127.0.0.1 that allows only the post-quantum hybrids, behind the real gate, and a second allowing
only classical exchanges, which the link must refuse, as it must a changed host key.

## The app

The app is `libnexus.so`, built from `src/main_android.cpp` over Prax's Android backend: the iOS app's view, frame
host, board and link (`cmake/android.cmake`, `NEXUS_ANDROID_WINDOW`, on by default). Its activity is
`NexusActivity` (`src/android/com/robotgamedevelopers/nexus/NexusActivity.java`), the platform's own
`android.app.NativeActivity` with what only Java can report to the window: nexus's only Java, one class. `tools/android-apk.sh`
packs them into an APK with no Gradle: the manifest (`cmake/android_manifest.xml.in`: package
`com.robotgamedevelopers.nexus`, minSdk 33, targetSdk 35, `INTERNET`, backups off, every configuration change taken by
the activity) linked by `aapt2` against `platforms/android-35/android.jar`, the class compiled by `javac` against the
same jar and dex'd by `d8`, the library stripped into `lib/arm64-v8a/` uncompressed, `zipalign` (16 KiB pages), then
`apksigner`. It needs the SDK's `build-tools;37.0.0` and `platforms;android-35`, and Java 21 (`javac`, and `java` for
`d8` and `apksigner`) on the PATH.

**The activity.** Under the edge-to-edge layout that targetSdk 35 enforces, the window fills the screen, under the
status bar, the taskbar (a tablet's navigation bar) and the camera's cutout, and only `WindowInsets` says where they
are. `NexusActivity` hands the decor view's insets to the window at the start and at every change:
`systemBars() | displayCutout()` on each side, and `ime()`'s bottom, in pixels (`prAppAndroidSetInsets`). Prax makes them
the frame's safe area and keyboard in logical pixels, as UIKit's are on iOS, and nexus lays out inside them
(`src/keyboard_room.h`): the header starts below the status bar and the prompt ends above the taskbar. The natives are
registered by `JNI_OnLoad` when the class loads the library; NativeActivity then opens the same library for its window.

**The form factor.** A window whose smaller side is 600 logical pixels or more (Android's own line, sw600dp) is a
tablet's, else a phone's (`src/idiom.h` `idiomForWindow`), and `View::idiom` takes it each frame. Every phone and tablet
rule follows from it in shared code, as on iPad and iPhone (AGENTS.md, "Phones and tablets"): the SM-X940 takes the
iPad's form, with no header clock (the system's status bar shows the time, `DeviceFacts::systemShowsClock`) and its
content 20 points from each side on one edge (`ui_style.tablet_edge`).

**The keyboard.** The activity holds one view for the input method, `ImeView`, whose input connection
(`EditorInfo`: multi-line text with autocorrect and capitals, `IME_FLAG_NO_EXTRACT_UI | IME_FLAG_NO_FULLSCREEN`, so the
prompt stays on screen beside the keyboard) hands each edit to `src/android_ime.h`: committed text types, a composition
(an autocorrect's word in progress, a swipe) is Prax's composition events, and Return, Backspace and Delete are the
keys they are, through Prax's key table, so the soft keyboard queues and deletes with the shared rules, as a hardware
keyboard does. The soft keyboard comes up only when the person taps the prompt, with no hardware keyboard attached:
never for the prompt's focus alone, at launch, on resume or on a tab switch, though the prompt keeps the focus so that
a hardware keyboard types into it at once (`src/soft_keyboard.h`: `softKeyboardMove` decides, and `PromptTap` finds the
tap in the window's events). It goes down when the prompt stops editing (Prax's hook, `prAppAndroidSetTextInputFn`)
or a hardware keyboard is attached. The activity reads the
hardware keyboard from its `Configuration` (`KEYBOARD_QWERTY` and not hidden) at the start and at every change, and
hands it to the window (`prAppAndroidSetHardwareKeyboard`): `DeviceFacts::hardwareKeyboard` takes it each frame, so the
keyboard's room is not kept for one. A hardware key's character is read from the key event (`getUnicodeChar`, the layout's and Shift's)
before the input method sees it, since Prax's Android backend reports keys by position only; a key held with Control,
Alt (Command, `style.h`) or Meta types nothing.

**Links.** Prax's Android backend opens no URL, and the NDK cannot start an activity, so the window's link opener (`src/url_opener.h` `handedBrowser`) hands each link to `NexusActivity.openUrl` over JNI, on the opener's own thread (attached to Java for its life, detached as it ends): an `ACTION_VIEW` intent, `CATEGORY_BROWSABLE`, as a new task, so the device's browser opens a sign-in page, a chat's link or a board's. A link the system cannot take (no browser, or no activity open) is said in the log by its length alone.

**A finger's drag.** On the tablet a finger's drag over the transcript scrolls it and does not select, as on iPad
(`View::touchPans`): `src/touch_pan.h` turns a touch that moves past the slop into a cancelled pointer and a pan of
`Scroll` events, and a lift at speed into a coast with UIScrollView's decay (`src/finger_scroll.h`), the events Prax's
UIKit backend makes on iOS. A tap, a mouse, a pen and a second finger pass as they came; a finger on a coast stops it.

```sh
cmake --build build-android --target nexus_android
# once, a debug key that never leaves its directory (Android's debug convention: alias androiddebugkey, password android)
keytool -genkeypair -noprompt -keystore <dir>/debug.keystore -storetype PKCS12 -storepass android -keypass android \
  -alias androiddebugkey -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=Android Debug,O=Android,C=US"
ANDROID_HOME=<sdk> ANDROID_NDK_ROOT=<ndk> tools/android-apk.sh build-android nexus-debug.apk <dir>/debug.keystore
adb install -r nexus-debug.apk
```

The APK is a debug build (debuggable, so that `adb shell run-as` reaches its files). The symbolised library stays in
the build directory as `libnexus.so`, for reading a crash's stack; the APK carries it stripped. A release key is the
release layer's.

**Launching.** The arguments are the launch intent's extras, each key an option of the iOS app's
(`src/android_launch.h`): `state`, `lost` (a boolean), `server`, `server-command`, `ssh-port`. Two more are the
activity's own, for looking at the window without changing a setting of the device: `orientation` (`portrait` or
`landscape`, which the activity asks for with `setRequestedOrientation` whatever the tablet's rotation) and `hide-bars`
(`navigation` hides the taskbar, `all` the status bar too, through the window's `WindowInsetsController`; a swipe from
the edge shows them for a moment). An extra nexus does not take, or a value it does not know, is refused in the log and
the activity finishes. `am start -S` stops a running copy first, so the extras are read:

```sh
adb push tests/window/fixtures/busy.state /data/local/tmp/busy.state
adb shell run-as com.robotgamedevelopers.nexus cp /data/local/tmp/busy.state files/busy.state
adb shell am start -S -n com.robotgamedevelopers.nexus/.NexusActivity \
  --es state /data/user/0/com.robotgamedevelopers.nexus/files/busy.state
adb shell am start -S -n com.robotgamedevelopers.nexus/.NexusActivity --es server me@studio
adb exec-out screencap -p > shot.png
```

With no server named and none kept, the window asks for one (`src/server_choice.h`) and keeps it; a server named with
`--es server` is kept when none is, as on iOS, so the next launch from the launcher does not ask.

**Where it keeps its files.** The client home is `files/.nexus/client` (HOME is the app's files directory, set before
anything reads it), and it keeps there what every window keeps (`src/client_home_keep.h`): the AIs' order, the tab
layout, the selected tab, the text scale, hide mode, and for its server the kept drafts and every AI tab's held message
and draft, read as the link starts and written as they change and whenever the app leaves the foreground. The
device's key and `known_hosts` are in `no_backup`; the key's public line is copied to
`/storage/emulated/0/Android/data/com.robotgamedevelopers.nexus/files/nexus-ssh-key.pub`, which `adb pull` reads.

**The log.** stdout and stderr go to the system log under the tag `nexus`, and Prax's own under `prax`:
`adb logcat -s nexus:* prax:* AndroidRuntime:* DEBUG:*`. The window says when it opens (the display's size, refresh
rate and ratio), its first frame (size and safe area), and whenever it cannot draw, with why.

**What the tablet showed** (Samsung SM-X940, Mali-G1-Ultra, Android 16, 2026-12-03), and where each gap closed:

- Prax's Vulkan backend required `vertexPipelineStoresAndAtomics`, which this Mali lacks, so the window could not draw:
  the fork's `vulkan-vertex-stores-optional`, in the pin.
- After the app went to the background and back, the window stayed black (Studio kept its swap chain over the destroyed
  native window): the fork's `studio-surface-change`, in the pin.
- The safe area was empty under the edge-to-edge layout, so the tab strip drew under the status bar and the prompt
  under the taskbar: the activity's insets (above).
- The header drew its own clock beside the status bar's: none on Android (`DeviceFacts::systemShowsClock`).
- The tablet took the phone's form: the form factor (above).
- The soft keyboard never came up, and a finger's drag selected text: the keyboard and the finger's drag (above).

## Sounds

The window plays the same cues as the desktop's and the iOS app's (`sounds` in `docs/policy.md`: send, hold, nudge,
copy, tab, session_close, session_new, dialog, confirm, cancel, discard, step, ready), through the same voice (`src/ui_sounds.h`). Its output is an
AAudio stream of nexus's own (`src/ui_audio_aaudio.h`, `src/ui_audio_android.cpp`), playback only: float frames, shared
with other apps and never exclusive, low latency, opened when a cue comes and kept open while cues follow. The stream
is the system's own sounds (usage `ASSISTANCE_SONIFICATION`, content `SONIFICATION`, as a key's click), so the system's
volume for them sets the level, and silent and vibrate modes and Do Not Disturb mute it; it asks for no audio focus, so
a cue plays over music rather than stopping it. A device that goes away (headphones out) stops the stream, and the
next cue opens a fresh one. `/quiet` and `/loud` set the selected conversation's sound and are kept per server, as on
the desktop. The log says once which stream plays, or why none does (`adb logcat -s nexus`).

`ui_audio_aaudio_unit` drives the stream over a fake AAudio. `build_unit_ui_audio_packaged_android`, and a check after
every link, fail a `libnexus.so` that holds no voice over AAudio (`cmake/ui_audio_packaged.cmake`).

## Tests

Every test of an Android build runs on the build machine through `qemu-aarch64`, as a static program (bionic's
`libc.a`; a dynamic Android program needs Android's own loader). No device and no emulator: the shared libraries'
unit tests run as the desktop runs them, with `android_unit_build_parts` (the build holds no processes and is Android
arm64's) and its reversed witness, and `android_launch_unit` (the launch's extras, arguments and directories). `android_form_unit` runs
the tablet's form and insets: the form factor from the window's smaller side, and the activity's pixels through Prax's
own arithmetic (its Android backend's `androidFrameInsets`, compiled from the pinned source) to the box nexus lays out
in, with the input method over the taskbar, a cutout on one side and a hardware keyboard's room. `android_keys_unit` runs
the input method's edits (`src/android_ime.h`) and the key codes they press through Prax's own Android key table
(`android_input.cpp`, compiled from the pinned source) to nexus's queue and editing keys. `android_soft_keyboard_unit` runs when the soft keyboard comes up: only for a tap on the prompt.
`android_touch_pan_unit` runs
a finger's taps, drags, flicks, coasts caught and cancels through `src/touch_pan.h`. The app
itself is a shared library over Android's own loader, which qemu's user mode has not: it is built there and run on a
device. ci.yml's `android` job runs the `tier_pr` tests on every pull request, inside its
2 minutes, from a build directory and an NDK that `cache-warm.yml` keeps warm on each Linux runner. The tests too slow through qemu for a pull request (`tests/tiers.txt`) run in nightly.yml's `android-nightly`, with every other test of the build.
