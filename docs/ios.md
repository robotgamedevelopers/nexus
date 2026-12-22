# nexus on iPhone and iPad

One universal app for iPhone and iPad: a second client of `nexus-server`, a thin portal like the desktop window. It
sends what the person types and shows the server's state; every decision stays on the server (AGENTS.md). It is built
from the same sources as the desktop window, over Prax's UIKit backend and its Metal renderer.

## Building

On a Mac with Xcode 27 (its iOS SDK, its Metal toolchain: `xcodebuild -downloadComponent MetalToolchain`) and rustup
with the iOS targets (`rustup target add aarch64-apple-ios aarch64-apple-ios-sim`), which the Starlark policy runtime
(policy/native, Rust) needs:

```sh
# Legacy v1 iOS app — simulator, where the tests run (for v2 core cross-compile, configure core/ directly: cmake -S core ...)
cmake -S . -B build-ios-sim -DNEXUS_V1_LEGACY=ON -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT=iphonesimulator \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_BUILD_TYPE=Release
cmake --build build-ios-sim -j "$(sysctl -n hw.ncpu)"
ctest --test-dir build-ios-sim -j "$(sysctl -n hw.ncpu)"

# Legacy v1 iOS app — devices (arm64)
cmake -S . -B build-ios -DNEXUS_V1_LEGACY=ON -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT=iphoneos \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_BUILD_TYPE=Release
cmake --build build-ios -j "$(sysctl -n hw.ncpu)"
```

The build also fetches and compiles what the desktop takes from the machine, each a pinned release checked by its
SHA-256 (`cmake/ios_link.cmake`): OpenSSL 3.5's libcrypto (Apache-2.0) and libssh2 (BSD-3-Clause), the latter pinned
to an upstream commit until a libssh2 release has post-quantum key exchange. A host include path in the environment (`CPATH`, `C_INCLUDE_PATH`, `CPLUS_INCLUDE_PATH`,
`OBJC_INCLUDE_PATH`, as a Homebrew shell setup may set) would shadow them, so configure refuses while one is set: build
with `env -u CPATH cmake ...`.

The app is `build-ios*/nexus.app`, signed ad hoc as the simulator requires. The simulator build's tests run on a
simulator device through Prax's runner (ctest's emulator), which boots an available iOS device unless
`PR_SIMULATOR_DEVICE` names one. The [iOS workflow](../.github/workflows/ios.yml) builds the device and simulator targets and runs the simulator’s `tier_pr` tests when dispatched manually. Before a release, build both targets at the exact release commit. See [CI coverage for parked platforms](ci-tiers.md#parked-platforms-windows-ios-and-watch).

To see the app in the simulator: `xcrun simctl install booted build-ios-sim/nexus.app`, then
`xcrun simctl launch booted com.robotgamedevelopers.nexus`. With `--state FILE` after the identifier it shows a server's
state file, as `nexus --screenshot --state FILE` draws it on the desktop.

## On an iPhone: Talk to your AIs

On an iPhone the app opens on a menu of your tabs with a microphone at the bottom: say an AI's name and what to
ask, and the reply comes back on the menu, spoken. Speech is recognized on the phone and sent as an ordinary prompt.
An AI's own page has the way back, the transcript and the prompt, whose microphone is plain dictation. The form comes
from the client policy by device idiom; an iPad keeps the desktop's strip. See [voice.md](voice.md) for the form, the
voice turn, its tests (`-DNEXUS_IOS_SPEECH_TESTS=ON`, then `ctest -L speech` on a simulator) and how a watch reuses it.

## Reaching the server

The app reaches nexus-server as the desktop window does: over ssh it runs `nexus-server new` on the server's machine, then
keeps mosh's session to the port and key that prints (`src/link/client.h`). An iOS app cannot run `/usr/bin/ssh`, so the
ssh is inside the app (`src/link/inapp_ssh.h`, libssh2 over OpenSSL's libcrypto); everything after it is the desktop's
code. The macOS window uses the system's `/usr/bin/ssh` and the person's own ssh config.

- **Which server.** The client config's `server user@host` (`Library/Application Support/.nexus/client/config` in the
  app's container), or `--server user@host` at launch. The user is part of it: the device has no ssh config to take one
  from. On a tailnet, the host is the server's tailnet name, reached through the Tailscale app. The sshd is on port 22
  unless `--ssh-port N` at launch names another (a test's own sshd, say).
- **The device's key.** The app makes an ECDSA P-256 key on first use and keeps it in the Keychain, this device only
  (`kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly`, never synchronizable: `src/link/keychain_store.h`), so it is in
  no iCloud Keychain and no backup another device can restore; it never leaves the device. AfterFirstUnlock, not
  WhenUnlocked, because the link dials again by itself and may do so while the device is locked; the key file it
  replaces had the same protection class. A key an older build kept in the client home (`ssh-key`, 0600) is moved
  into the Keychain at the next connection, the same key, so no server has to take a new line: read, added, read back
  and matched by its public line, and only then the file removed; a move cut short leaves the file until the
  Keychain's copy matched (`src/link/device_key_store.h`, `models/DeviceKeyMigration.tla`). A Keychain that cannot be
  read is an error in the link's line, never a reason to make a new key. Its public line is in the app's Documents
  (`nexus-ssh-key.pub`, shown by the Files app and a Mac's Finder), and in the window's message when the server does not
  take it.
- **On the server's machine** the line goes into `~/.ssh/authorized_keys` behind `tools/nexus-ios-gate`, installed in
  `~/.local/bin`, so that the key runs `nexus-server new` and `nexus-server history-page` and nothing else:

  ```
  restrict,command="$HOME/.local/bin/nexus-ios-gate" ecdsa-sha2-nistp256 AAAA... nexus-ios
  ```

- **The server's host key** is trusted on first use and kept in `known_hosts` in the client home; a different key later is
  refused with a warning that the server identity has changed.
- **A post-quantum device key, off.** The key the app uses stays the ECDSA P-256 key above.
  `InAppSshOptions::postQuantum` defaults false and the app does not set it, so nothing writes this key until the path
  is proven on a device. When it is on, the key is `ssh-mldsa44-ed25519`: ML-DSA-44 and Ed25519, in `ssh-mldsa44.pem`,
  `ssh-ed25519.pem` and `ssh-mldsa44-ed25519.pub`, never in place of `ssh-key`. The public blob is the method name and then one ssh string of
  the two raw public keys. libssh2 wraps the signature; the callback returns the raw ML-DSA-44 signature (an empty
  context) followed by the raw Ed25519 signature. These files are not the Keychain. The gate checks the command, not
  the key type, so the same `nexus-ios-gate` line can name either key.
- **Post-quantum key exchange.** The app offers `mlkem768x25519-sha256` (ML-KEM-768 with X25519) and no other key
  exchange, so a server whose sshd does not allow it is refused at the handshake, with the reason in the link's line;
  it never falls back to a classical exchange. OpenSSH 9.9 and later allow it by default, and an sshd may be set to
  allow only the hybrids (`KexAlgorithms mlkem768x25519-sha256,sntrup761x25519-sha512@openssh.com`). The other
  hybrid, `sntrup761x25519-sha512@openssh.com`, is not in libssh2. The host keys asked for are ECDSA first, as before,
  so a host key already kept is the one shown again.
- **What it runs there.** `nexus-server new`, unless the client config's `server-command <words>` (or
  `--server-command <words>` at launch) names another command, as on the desktop: words split at spaces and tabs, with no
  quoting (`src/link/bootstrap.h` serverCommandWords), such as the mock's `/usr/bin/env HOME=<home> <nexus-server> new
  --dir <dir>`. A key behind `nexus-ios-gate` runs only `nexus-server new` and `history-page`, so the gate refuses any
  other command: a server command reaches only a server whose key is not behind the gate.

Until the server has sent a tab, the window shows a short connection status. A failure names the step that failed.
Only a key exchange failure shows “The key exchange failed.” A timeout or disconnect has its own message.
A key exchange error alone cannot tell us whether the server supports the offered algorithm. The diagnostic log
records the local failure description, command status and handshake error number when available. Neither the
caption nor that log entry includes the command, host or raw error output. Version mismatches still get an update card.

## On a device

`tools/ios-device-run TEAM_ID DEVICE_UDID build-ios OUT_DIR [-- --server user@host]` signs a device build for a paired
iPhone or iPad with Xcode's own signing (the development certificate in the keychain, and a team provisioning profile,
which Xcode makes the first time), installs it with `devicectl` and launches it. `xcrun devicectl device capture screenshot`
takes the device's screen.

## What iOS leaves out, by design

An iOS app starts no processes: the system gives it none. So the iOS build leaves out, rather than building to fail at
run time, everything that runs one (`src/build_parts.h`, `NEXUS_PROCESSES`; `cmake/ios.cmake`):

- **nexus-server**, its store and drivers. The server runs on a Mac or Linux machine; the app reaches it.
- **Attachments.** A file goes to the server through ssh running `nexus-receive`, a child process. The in-app ssh
  runs only the link's commands, so attaching a file, or pasting text long enough to become one, says that it is not
  available on iOS yet; nothing is lost.

## Terminal tabs

A terminal tab on iOS is a shell that runs on the server (`docs/terminals.md`): nexus-server starts it, keeps its
screen and keeps it running while the app is away; the tab shows the screen and sends what is typed, through the link
the app already has. On the iPad, the + after the last tab, or Command-T on a keyboard, opens one; on the iPhone, the
New terminal row at the end of the list does (the stock client policy's `menu_rows`, while the server can open one).
The close at the end of the key row, or Command-W, closes the tab and ends its shell, as on the Mac. A terminal another
window opened, on this device or another, shows in a tab of its own here too, and as a row in the iPhone's list.

Under the screen is a row of the keys the on-screen keyboard lacks: Escape, Tab, Control (held for the next key) and
the arrows, then close. The phone's keyboard types the rest; a hardware keyboard types everything. iOS hands a
hardware key's character to the app after the key itself, at times after the next keys: so a key that types a
character sends it as the key goes down, and the character that follows is dropped, so that `ls` then Return reaches
the shell as typed
(`TerminalKeys`, `src/remote_terminals.h`; Prax's own terminal view would need the same on iOS).

What a terminal tab keeps on the device: the screen, in memory, while the tab is open. Nothing in a file or a log.

## Sounds

The window plays the same cues as the desktop's (`sounds` in `docs/policy.md`: send, hold, nudge, copy, tab, dialog,
cancel and the rest), through the same voice (`src/ui_sounds.h`) over an AudioQueue. The app's audio session is
ambient: a cue mixes with what another app plays rather than stopping it, and the Ring/Silent switch silences it, as it
does the keyboard's clicks. `/quiet` and `/loud` set the selected conversation's sound and are kept per server, as on the
desktop; nothing sounds while the app is locked.

## Where it keeps things

The app's home is `Library/Application Support/.nexus/client` inside its own container (`src/client_home.h`): HOME on
iOS is the container, whose top an app may not write. It holds what the desktop window's `~/.nexus/client` holds.

## The overlay

An iOS app's window is the system's to show, so there is no overlay and no global hotkey: the app's window fills its
scene, on iPhone and on iPad. Command is the key left of the space bar on an iPad's keyboard, as on a Mac, so the
window's keys are the desktop's.

The window is laid out inside the safe area, clear of the status bar and the home indicator, and while the on-screen
keyboard shows, in the room above it, so the prompt sits at the safe area's foot or just above the keyboard. A tap
outside the prompt's box ends editing and lowers the keyboard, as in other apps; a drag or a scroll, a tap in the
prompt's box and a tap on a tab do not, and the draft stays. A tap in the prompt's box, or a key typed, edits again.

## The lock

nexus shows nothing until the device's owner unlocks it (`src/client_lock.h`, as on the desktop): no Dashboard, no AI
tabs or their names, nothing typed reaches nexus. The lock screen asks the system with LocalAuthentication's
device-owner policy, so Face ID or Touch ID, with the device's passcode behind it (`src/lock_ios.mm`;
`NSFaceIDUsageDescription` in `cmake/ios_info.plist.in`). It asks at launch and whenever the app comes back after a
relock; after a refusal, or the idle timeout (client policy `lock_idle_minutes`, ten minutes as shipped), it waits for a
tap on the lock screen, so that a refusal is never answered by the same prompt in a loop.

It locks again when the app goes to the background, when it goes inactive while unlocked (the app switcher, Control
Centre, a call), when the device's screen locks, and after the idle timeout. Input that arrives locked is dropped, never
held for later; the voice stops listening and speaking, and an AI's reply is not spoken until the unlock. While the app
is not active its window is covered, so the app switcher's snapshot shows nothing of nexus. What each iOS event means to
the lock is `src/ios_lock.h`; its behaviour is checked against `models/ClientLock.tla` by the traces of
`tests/model/ios_lock_walk.cpp`, and `ios_lock_unit` tests it on a simulator.

On the simulator, Features > Face ID > Enrolled, then Matching Face or Non-matching Face, answers the prompt; from a
shell, `xcrun simctl spawn DEVICE notifyutil -s com.apple.BiometricKit.enrollmentChanged 1` and `notifyutil -p
com.apple.BiometricKit.enrollmentChanged` enroll, and `notifyutil -p com.apple.BiometricKit_Sim.pearl.match` (or
`.nomatch`) answers.

## For Prax

What nexus works around on iOS, for Prax to take up (Prax stays pinned; nexus does not patch it):

- Studio's window panel pads its content to the safe area but stays the screen's height, so a window of full height
  runs past the home indicator; and it does not leave room for the on-screen keyboard (`PrAppFrame.keyboard`). nexus
  builds its window in a box of its own from `PrAppFrame.safeArea` and `keyboard` (src/keyboard_room.h contentBox,
  FrameHost::buildAbove).
- A button has no accessibility label: the back chevron on an AI's page should read "Back" to VoiceOver.
- Text has no ellipsis: nexus shortens a long title from the last layout's measure (src/view.cpp fitPhoneTitle).
- The UIKit backend sends touches as pointer events with no scrolling, so the menu's scroll is nexus's own
  (src/finger_scroll.h).
