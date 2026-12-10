# Windows

**To set nexus up on Windows, follow [the setup guide](setup.md#windows)**: two builds, then one command in WSL
(`nexus-server setup --window ...`) that leaves the window up with its sign-in card. This page is the background: what
runs where, the steps setup does for you, and what fresh machines found. Windows CI per pull request stays parked
(`docs/ci-tiers.md`, "Parked platforms"): a pull request never waits on Visual Studio.

On Windows only the window is native. `nexus-server`, the link (`nexus-link-relay`), the drivers and the terminal tabs
run as the Linux build inside WSL2 ([Using nexus](README.md), "The server"). There are two builds: the window, with
MSVC on Windows, and the server, with clang inside WSL2.

## 1. Prerequisites on Windows

Windows 11, or Windows Server 2022 or newer, 64-bit, with hardware virtualisation for WSL2 (on a cloud machine, one
that offers nested virtualisation), and a GPU that draws with Direct3D 12 or 11 (the window has not yet been seen
drawing without one). In an administrator PowerShell:

```powershell
wsl --install -d Ubuntu-24.04
```

Restart when it asks, then open Ubuntu once from the Start menu to make the Linux user. `wsl --status` says what WSL2
still lacks.

Over ssh (no desktop) the inbox `wsl --install` refuses ("not installed"). Enable the features, restart, then install
the WSL package from [its releases](https://github.com/microsoft/WSL/releases) (`msiexec /i wsl.<version>.x64.msi
/quiet`) and a distribution (`wsl --install -d Ubuntu-24.04 --no-launch`, or `wsl --import` of Ubuntu's WSL root
filesystem):

```powershell
Enable-WindowsOptionalFeature -Online -NoRestart -FeatureName Microsoft-Windows-Subsystem-Linux,VirtualMachinePlatform
```

WSL2 is required (Glenn, 2026-12-01: "Yes, we require WSL2"). A machine without virtualisation (AWS g4dn and g6, for
two) runs only WSL1, which nexus does not support: `nexus server setup` refuses it before doing anything, and so does
the window's link, each with one line naming the fix (`wsl --set-version <distro> 2`). `wsl -l -v` shows each
distribution's version.

Then the build tools, all from their makers:

- **Visual Studio 2022 Build Tools** with the C++ workload and its recommended components (MSVC, the Windows SDK and
  CMake): `vs_BuildTools.exe --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended --passive --wait`
  ([download](https://aka.ms/vs/17/release/vs_BuildTools.exe)).
- **Git for Windows** ([git-scm.com](https://git-scm.com/download/win)).
- **Rust** with the MSVC toolchain: `rustup-init.exe` from [rustup.rs](https://rustup.rs).

Build from a **Developer PowerShell for VS 2022** (Start menu), which puts MSVC and the CMake that came with it on the
PATH; a plain PowerShell has neither.

## 2. Build the window

```powershell
git clone https://github.com/robotgamedevelopers/nexus.git C:\src\nexus
cd C:\src\nexus
# Legacy v1 Windows client (on v2, build standalone layers with `cmake -S core` / `cmake -S app`, or `-DNEXUS_V2_CORE_ONLY=ON` for core-only)
cmake -S . -B build -A x64 -DNEXUS_V1_LEGACY=ON
cmake --build build --config Release --parallel
```

Visual Studio's generator ignores `-DCMAKE_BUILD_TYPE`; the configuration is `--config Release` at build time. A
short path such as `C:\src` keeps clear of Windows' path-length limit. The window is `build\Release\nexus.exe`.
`-DNEXUS_LTO=OFF` at the configure makes the build several times faster; leave it on for a build to keep.

The tests, likewise with the configuration named (`ctest` finds no tests without it):

```powershell
ctest --test-dir build -C Release -L unit --output-on-failure
```

## 3. Build and install the server in WSL2

In the Ubuntu shell, in the Linux home (not under `/mnt/c`, which is slow). The build needs Go 1.26 or newer, newer
than Ubuntu's own package:

```sh
sudo apt update && sudo apt install clang lld cmake ninja-build zlib1g-dev libssl-dev git curl
curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs | sh -s -- -y && . ~/.cargo/env
mkdir -p ~/.local && curl -fsSL https://go.dev/dl/go1.27.4.linux-amd64.tar.gz | tar -xz -C ~/.local
export PATH="$HOME/.local/go/bin:$PATH"
git clone https://github.com/robotgamedevelopers/nexus.git ~/nexus && cd ~/nexus
# Legacy v1 WSL2 server (omit -DNEXUS_V1_LEGACY=ON on v2 for the unified v2 build)
cmake -S . -B build -DNEXUS_V1_LEGACY=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
```

The drivers need Node 20.19 or newer as well ([the setup guide](setup.md)). `nexus-server setup --window PATH` (the
setup guide) does the rest; by hand, it amounts to putting the program and its names where the window looks for them:

```sh
mkdir -p ~/.local/bin
ln -sf ~/nexus/build/nexus ~/.local/bin/nexus
ln -sf ~/nexus/build/nexus ~/.local/bin/nexus-server
ln -sf ~/nexus/build/nexus ~/.local/bin/nexus-link-relay
~/.local/bin/nexus-server status
```

The window runs `nexus-link-relay` through `wsl.exe` in the default distribution with `~/.local/bin` first on its
PATH, and the relay starts the server (`nexus-server new`) when none answers.

## 4. Open nexus

Run `build\Release\nexus.exe`. It starts hidden; **Alt and the key left of 1** (Alt-\`) shows and hides the overlay
(on a PC keyboard Alt takes the place of the Mac's Command key, `src/style.h`). The help sheet (`/help`, or Alt+Shift+/) names
every key as a PC keyboard prints it: Alt, Ctrl, Shift, Enter, Esc, Backspace, Del, PgUp and PgDn, joined by "+"
(`docs/ui-configuration.md`, "The help sheet"). `nexus.exe --windowed` opens a normal
window instead. The window has no console: its errors go to `%USERPROFILE%\.nexus\client\nexus.log`, which can be
read while the window runs (`Get-Content -Wait`). If the relay is not installed in WSL2, that log says
`nexus-link-relay: not found` and names the fix.

The window's settings live in `%USERPROFILE%\.nexus\client`; the server's in the Linux home, `~/.nexus/server`. Sign-in,
accounts and AIs are the same as on Linux ([Accounts and AIs](accounts.md)).

## What a fresh machine found (2026-12-01)

Windows Server 2025 on AWS (c8i.2xlarge with nested virtualisation, WSL 3.0.5, Visual Studio 2022 Build Tools with
MSVC 14.44, CMake 3.31, Rust 1.100), main at f853b03c:

- WSL2 installs and runs (Ubuntu 24.04, systemd on). Over ssh, the inbox `wsl --install` refuses ("not installed");
  enable the features (`Enable-WindowsOptionalFeature -Online -FeatureName
  Microsoft-Windows-Subsystem-Linux,VirtualMachinePlatform`), restart, and install the WSL package from
  [its releases](https://github.com/microsoft/WSL/releases).
- The configure failed on `target-files.txt` with Visual Studio's multi-config generator; fixed in `cmake/tiers.cmake`.
- The window does not compile with `/W4 /WX`: MSVC warns in `src/view.cpp` (C4127 at the `wideTables` test, C4244
  int-to-float and enum-to-`PrKitWrap` conversions) and in five test files (C4127, C4456).
- `src/ui_tool.cpp` does not compile: its `quoted(std::string_view)` and `std::quoted`, found by argument-dependent
  lookup for a `std::string`, are ambiguous; a name of its own fixes it.
- `src/view.cpp` `helpBanner`: `clear.a = 0` does not compile where Prax's `PrFloat16` is a struct (MSVC);
  `clear.a = {}` does.
- With those three changed by hand, `nexus.exe` links; `window_input` fails 13 checks on Windows (draft rows, URL
  inking, tool row height, the account picker).
- The server builds in WSL2 as on Linux. With the three links in `~/.local/bin`, the window's relay started
  `nexus-server` in WSL2 and the link attached (the server's log: `Server now attached to client`).
- On that machine's display (Microsoft Basic Display Adapter, no GPU) `nexus.exe --windowed` showed an all-white
  window, and Alt-\` pressed by a program did not show the overlay. `nexus.exe --demo --screenshot` drew the panel but
  no text: with no `--state` there is no AI's tab to put the demo in, so that is an empty frame on every platform (see
  the g6 notes below).
- While the window runs, `nexus.log` was open without sharing; fixed: it can be read while the window runs.

## GPU machines (2026-12-01)

Windows Server 2025 on AWS g4dn.xlarge (NVIDIA T4, spot), NVIDIA's public data center driver 621.14, Visual Studio 2022
Build Tools, main with the fixes of #529:

- The window builds at /W4 /WX with `-DNEXUS_LTO=OFF` (configure 55 s, build under 2 minutes on 4 cores), and
  `error_log_win_unit` passes. `window_input` fails three checks of one test (and a fourth, of the terminal tab, that
  failed on macOS too and is fixed): a tool line of Latin and CJK text is 30 px tall on Windows against a 28.4 px
  pitch, where its CJK falls back to a Windows face.
- WSL2 does not run (no nested virtualisation on g4dn); under WSL1 the server builds, and the window's relay started it
  and the link attached (`Server now attached to client`), up to sign-in.
- The T4 draws nothing: the public driver runs it in MCDM (compute only), and `nvidia-smi -dm 0` (WDDM) is "Not
  Supported". A T4 that draws needs NVIDIA's GRID or gaming driver, which AWS serves only from its own S3 buckets.
  The window therefore ran on the Microsoft Basic Display Adapter (Direct3D on WARP, `d3d10warp.dll` loaded):
  `--windowed` showed an all-white window although frames presented; Alt and the key left of 1, pressed by a
  program, did not show the overlay.
- `nexus.exe --demo --screenshot` (Prax's CPU renderer, no GPU) draws the panels but no text, as on the machine above:
  an empty frame, for want of `--state` (below).
- AWS reclaimed the spot machine after an hour, so neither of those was narrowed further.

Windows Server 2025 on AWS g6.xlarge (NVIDIA L4, spot), with NVIDIA's GRID driver 621.14 for AWS (public at
`https://ec2-windows-nvidia-drivers.s3.amazonaws.com/latest/`), which runs the L4 in WDDM:

- `nexus.exe --windowed` draws: the dark UI with its text, on NVIDIA's Direct3D driver. The all-white window above was
  the T4 machine's: Direct3D on WARP beside a GPU in MCDM. WARP itself draws (the WSL2 machine below has no GPU at all,
  and the window draws there on WARP), so nothing in Prax needs to refuse it.
- WSL1 again (no nested virtualisation on g6). The server built under WSL1 (Ninja, about 30 minutes on 4 cores), and
  `build/nexus-server setup --window /mnt/c/src/nexus/build/Release/nexus.exe`, run as the distribution's default
  (non-root) user, exited 0 in about 4 minutes: unit tests passed, build placed, `SERVING`, the relay's link, the Run
  key set, the window started hidden, and the next step printed. The window's relay then attached to that server.
- The window did not show the sign-in card. Shown with `--windowed`, it drew the Chat tab and an empty draft, though
  the relay's state named the primary conversation (claude on the account main) and the server's log said
  `sign-in 1: main: needed`. Not yet narrowed: the next step is to compare the window's account state with a Mac's
  against the same server.
- Two runs of setup refused the build before that one: under the full `ctest -L unit -j 4` on WSL1,
  `swap_unit_target` (a build directory's rename refused with "Permission denied") and a driver test or two (timeouts)
  failed, and passed when run alone. Run as root, `driver_secrets` fails too (its tests take a home of `/home/ada`,
  which root can create), and those tests leave `/home/ada` behind. Fixed since: the `driver_secrets` tests take a home
  inside their working directory, and the Go tests are compiled by the build (next section).

The same g6 later that day, at #557's head:

- The Go drivers' timeouts were the compile: under `ctest -L unit -j 8` from a cold Go cache the seven `go test ./...`
  compiled at once, each on every core, and took 52 to 73 s of their 120 s (setup's own run, on a busier machine,
  went past it). The build now compiles them (`go test -run '^$'`, one module at a time): 39 s in the build, then 2
  to 8 s each in ctest, and the unit tier 11 to 18 s instead of 73 s.
- `swap_unit_target` did not fail again: 10 runs alone, five full unit tiers (`-j 8`, two of them beside the window's
  MSVC build), and the test's program run as root under `/root` and `/tmp`, all passed; a read-only directory renames
  under WSL1 as root and as the user. The earlier refusal came from a run as root moments after boot; not narrowed.
- WSL1 is less sturdy under load than the notes above made it (one reason it is no longer supported): with a Ninja build in WSL1 and the window's MSVC build at
  once, Windows stopped with bugcheck 0x139 (KERNEL_SECURITY_CHECK_FAILURE) and restarted; and once, seven `go test`
  compiles at once left one `go test` waiting forever on a compiler that had exited (a zombie it never reaped). Six
  cold compiles of the largest module, alone, never hung. Prefer WSL2 wherever the machine has virtualisation.
- `nexus.exe --state tests\window\fixtures\busy.state --demo --screenshot` (the CPU renderer, Prax at `ccc5fbb7`) draws
  the transcript with its text; the "no text" above was the empty frame of `--demo` without `--state`.
- Alt-\` sent by a program (keybd_event) does not show the overlay; but in that machine's ssh-started desktop session a
  program's key did not reach even a hot key the same program had just registered, so this says nothing about a
  person's keyboard. The hot key itself is held: another program registering Alt-\` gets "already registered" (1409).

## WSL2, from cold (2026-12-01, late)

Windows Server 2025 on AWS c8i.2xlarge with nested virtualisation (no GPU: the Microsoft Basic Display Adapter, so
Direct3D runs on WARP), WSL 3.0.5 with Ubuntu 24.04 imported as WSL2 (systemd on), Visual Studio 2022 Build Tools; main
at `67c5e068` with #557 merged in, the server built in WSL2 and the window on Windows from that one tree:

- From a machine with no `~/.nexus`, no client home and no Run key, the one command
  `build/nexus-server setup --window /mnt/c/src/nexus/build/Release/nexus.exe` exited 0 in 105 s: 278 unit tests passed,
  the build placed and current, the drivers file for claude on `main`, the systemd user unit registered, `SERVING`, the
  window in the Run key and started hidden, and the next step printed (Alt-\` and the sign-in card).
- The window's link (`nexus-link-relay --local`, read as the window reads it) carried the primary conversation, claude
  on `main`, needing sign-in; drawn from that state (`--state`, CPU renderer) it is the sign-in card.
- `nexus.exe --windowed`, started on the desktop after setup (a program cannot press the hot key there), draws the card
  ("Please sign in to claude", `main`) on WARP: `d3d10warp.dll` loaded, no GPU.
- Not shown: the overlay opened by a person's Alt-\`, and a sign-in (never run against a real account here).

## Two clean machines, by the setup guide (2026-12-02)

Windows Server 2025 on AWS (c8i.4xlarge, then m8i.4xlarge, both spot with nested virtualisation, no GPU: Direct3D on
WARP), WSL 3.0.5 with `wsl --install -d Ubuntu-24.04 --no-launch`, Visual Studio 2022 Build Tools (MSVC 14.44), main at
8ded633e:

- The window did not compile at /W4 /WX: two warnings in the window and two in its tests (#646). With those fixed it
  builds, and `ctest -C Release -L unit` passed 95 of 96: `policy_unit_wall` read the server's POSIX paths as Windows
  ones (#647). With both, 96 of 96.
- In WSL2, the guide's steps as written, then `build/nexus-server setup --window /mnt/c/src/nexus/build/Release/nexus.exe`
  exited 0 in 133 s: 284 unit tests passed, the build placed, the systemd user unit registered, `SERVING`, the window
  in the Run key and started hidden, and the next step printed.
- `nexus.exe --windowed`, started on the desktop, drew the sign-in card ("Please sign in to Claude", `main`) on WARP.
- `wsl --install ... --no-launch` over ssh leaves no Linux user (`wsl` runs as root); the guide now says how to make one.
- AWS reclaimed the first spot machine after 34 minutes; the second ran the whole path.

