# Windows

**Status: parked.** The Windows window builds and its CI runs only by hand until nexus is finished on macOS
(`docs/ci-tiers.md`, "Parked platforms"). The window builds with MSVC at /W4 /WX as of 2026-12-01, but nothing
keeps it so: expect a compile error or two on a later main. The window does not yet draw on the machines tried (the
end of this page), so it stays parked.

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

Without nested virtualisation (AWS g4dn, for one) only WSL1 runs: `wsl --set-default-version 1` before the
distribution goes in. The server builds and runs under WSL1 as well (slower to build).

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
cmake -S . -B build -A x64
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
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
```

The drivers need Node 20.19 or newer as well ([the setup guide](setup.md)). Then put the program and its two names
where the window looks for them:

```sh
mkdir -p ~/.local/bin
ln -sf ~/nexus/build/nexus ~/.local/bin/nexus
ln -sf ~/nexus/build/nexus ~/.local/bin/nexus-server
ln -sf ~/nexus/build/nexus ~/.local/bin/nexus-link-relay
nexus-server status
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
  no text. The GPU machine below did no better.
- While the window runs, `nexus.log` was open without sharing; fixed: it can be read while the window runs.

## A GPU machine (2026-12-01)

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
- `nexus.exe --demo --screenshot` (Prax's CPU renderer, no GPU) draws the panels but no text, as on the machine above.
- AWS reclaimed the spot machine after an hour, so neither of those was narrowed further.
