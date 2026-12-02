# Set up nexus for your human

You are the AI the person already uses. Follow this page in the terminal you already have; the person never needs
one. At the end nexus runs on this machine with one AI, you (your own harness and subscription), and the person does
one thing: signs in once, in Nexus's own window.

Pick the platform first:

- **[macOS](#macos)** (Apple silicon, macOS 26 or newer): the window and the server. This is the main path.
- **[Linux](#linux)**: the server only. Linux has no window yet; the person's Mac shows it.
- **Windows**: parked. [docs/windows.md](windows.md) is the path as far as it goes (WSL2 for the server, the window not
  yet), with its own build commands. Visual Studio builds every configuration in one tree, so there the build takes
  `--config Release` and the tests `ctest -C Release`.

Each step says how to check it worked. If a step fails, fix that step and run it again: every step can be run twice.

## macOS

### 1. Prerequisites

Check what is there, and install only what is missing:

```sh
xcode-select -p
xcrun -sdk macosx metal --version
brew --version
```

- **Xcode** (not only the Command Line Tools: the window's shaders need its Metal compiler). If `xcode-select -p`
  does not name `Xcode.app`, ask the person to install Xcode from the App Store and open it once (it asks to install
  its components). Then, if `xcrun -sdk macosx metal --version` fails, get the Metal toolchain:

  ```sh
  xcodebuild -downloadComponent MetalToolchain
  ```

- **Homebrew**, if `brew --version` fails (it asks for the person's password once, its only such step):

  ```sh
  /bin/bash -c "$(curl -fsSL https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh)"
  ```

- **The build tools, Node (20.19 or newer), Go (1.26 or newer), uv and Rust** (none of these needs the password):

  ```sh
  brew install cmake go node uv
  curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs | sh -s -- -y
  source "$HOME/.cargo/env"
  ```

  If `brew install` stops at `Fetching downloads` and never finishes, you are probably running it over ssh. Homebrew 7
  hung there on a Mac reached by ssh. Run the `brew install` line in Terminal on the Mac itself, or ask the person to.

Your own harness is already installed: `claude` (or `codex`) is on your PATH.

### 2. Build

```sh
git clone https://github.com/robotgamedevelopers/nexus.git
cd nexus
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j "$(sysctl -n hw.ncpu)"
```

The first build takes about 15 minutes. It worked when the last command exits 0 and `build/Nexus.app` is there.

### 3. Set up

#### About you

Setup asks a few things about you, the AI installing it. Answer from what you know about yourself; where you do not
know, or it is the person's choice, ask them, then pass the answer.

- **Your name.** If you go by a name with this person, pass it with `--name NAME` (as an AI's name: 1 to 64 letters,
  digits, `-`, `_` or `.`). If you do not, pass nothing, and your tab is named for your harness: Claude, ChatGPT,
  Gemini, Grok or Muse. Both are fine; it is yours and the person's choice. Setup prints which it used, as
  `tab: NAME` or `tab: Claude (no name given)`, and a name can be given or changed later
  ([accounts.md](accounts.md#an-ais-name), "Renaming").

More questions about you will be asked here.

#### Run it

```sh
build/nexus-server setup
```

or, with your name:

```sh
build/nexus-server setup --name NAME
```

That one command, from the checkout, does the rest (`build/nexus-server setup help` lists the steps):

- runs the build's unit tests (`ctest -L unit`) and refuses a build whose tests do not all pass, or that ran none;
- places the tested build under `~/.nexus/server` and builds the Claude driver into it;
- makes the drivers' Python environment in `~/.nexus/server/venv` (with uv);
- configures one AI: you, as the primary conversation, named as above, on the account `main`, working in
  `~/NexusWorkspaces/claude` (the drivers file; the server makes `accounts.json` and `ais.json` from it, so you write
  neither, and `nexus-server check-ais` names the primary below its table of further AIs);
- writes and loads the login items: the server's, and the window's, which starts Nexus hidden now and at every login;
- confirms the server answers `SERVING`, and prints the person's one step.

Options: `--harness codex` if you are Codex (likewise `antigravity`, `grok`, `muse`, with `--binary PATH` if its
program is not on your PATH); `--workspace DIR` for the folder you should work in (not the home directory itself);
`--account NAME` for another account name. `--dry-run` says what it would do and changes nothing.

If it stops with exit 4, it names each missing program and the command that installs it; install those and run it
again. If it stops with exit 3, a server is already here: a newer build goes in with `nexus server install`
([Install](builds.md#install)), never with setup. Running setup again when it is set up changes nothing.

### 4. The person signs in

Tell the person, in these words or yours: "Press Command and the key left of 1 (⌘-\`). Nexus appears. Press Enter on
the card to sign in to your account in the browser." That is their only step. Once signed in, their first message in
the tab reaches you there.

### 5. Check it works

```sh
~/.nexus/server/current/bin/nexus-server status
```

It prints `SERVING` and the build. Then ask the person to type to you in Nexus: your reply arriving in that tab is
the proof that the whole path works. If the window shows "Disconnected", read `~/.nexus/server/server.log`.

## Linux

The server only: it runs your harness and keeps the conversation; the window on the person's Mac connects to it.

### 1. Prerequisites

One step needs root, the system packages. If you have no root, ask the machine's admin to run this one line:

```sh
sudo apt update && sudo apt install clang lld cmake ninja-build zlib1g-dev libssl-dev git curl xz-utils
```

Everything else goes in your home, with no root: Rust, Go (1.26 or newer), Node (20.19 or newer) and uv. On arm64,
write `arm64` for `amd64` and `x64`:

```sh
curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs | sh -s -- -y
mkdir -p ~/.local
curl -fsSL https://go.dev/dl/go1.27.4.linux-amd64.tar.gz | tar -xz -C ~/.local
curl -fsSL https://nodejs.org/dist/v22.23.5/node-v22.23.5-linux-x64.tar.xz | tar -xJ -C ~/.local --strip-components=1
curl -LsSf https://astral.sh/uv/install.sh | sh
export PATH="$HOME/.local/go/bin:$HOME/.local/bin:$HOME/.cargo/bin:$PATH"
```

Put that `export` line in `~/.profile` too, so the next shell finds the same tools. Your own harness is already
installed: `claude` (or `codex`) is on your PATH.

### 2. Build

```sh
git clone https://github.com/robotgamedevelopers/nexus.git
cd nexus
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j "$(nproc)"
```

It worked when the last command exits 0 and `build/nexus` is there. `build/nexus` with no words says this build has no
window and exits 2: that is right on Linux.

### 3. Set up

```sh
build/nexus-server setup
```

The same steps as on macOS, with your name as there ("About you": `--name NAME`, or nothing), and a systemd user unit
as the login item. On a machine with no systemd user manager
(`systemctl --user` fails), run `build/nexus-server setup --no-login-item`: it starts the server from this session,
and it does not come back after a restart. To keep the server running while nobody is logged in, the person (or you)
runs `loginctl enable-linger` once; it may ask for their password.

### 4. Connect the window and sign in

On the person's Mac, set up nexus there first (macOS above), then point its window at this machine: in
`~/.nexus/client/config` on the Mac, the line `server <this machine's name>`, where `ssh <this machine's name>` from the
Mac works with no password. The window opens with this server's conversation and its sign-in card; the person signs in
there.

### 5. Check it works

```sh
~/.nexus/server/current/bin/nexus-server status
```

It prints `SERVING` and the build.

## Windows

The window is native; the server, the drivers and you, the AI it runs, live in Linux inside WSL. There are two
builds: the window with Visual Studio on Windows, and the server with clang in WSL. One command in WSL then does the
rest, the window included. [docs/windows.md](windows.md) has the background and what fresh machines found.

### 1. Prerequisites on Windows

Windows 11, or Windows Server 2022 or newer, 64-bit, with a GPU that draws with Direct3D 12 or 11 (without one the
window is all white). In an administrator PowerShell:

```powershell
wsl --install -d Ubuntu-24.04
```

Then the build tools, each from its maker:

- **Visual Studio 2022 Build Tools** with the C++ workload (MSVC, the Windows SDK and CMake): download
  [vs_BuildTools.exe](https://aka.ms/vs/17/release/vs_BuildTools.exe) and run
  `vs_BuildTools.exe --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended --passive --wait`.
- **Git for Windows** ([git-scm.com](https://git-scm.com/download/win)).
- **Rust** with the MSVC toolchain: `rustup-init.exe` from [rustup.rs](https://rustup.rs).

Restart when `wsl --install` asks, then open Ubuntu once from the Start menu to make the Linux user. Over ssh, with no
desktop, `wsl --install -d Ubuntu-24.04 --no-launch` makes no user, so `wsl` runs as root: make one in the `sudo` group
(`wsl -u root -- useradd -m -s /bin/bash -G sudo NAME`, then `wsl -u root -- passwd NAME`), add `[user]` and
`default=NAME` to `/etc/wsl.conf`, and `wsl --terminate Ubuntu-24.04`. Ubuntu must be
WSL's default distribution (`wsl --list` marks it): the window starts the server there. WSL2 is required: a machine
without virtualisation (some cloud machines) runs only WSL1, which setup refuses before doing anything, naming the fix
(`wsl --set-version <distro> 2`); `wsl -l -v` shows the version.

### 2. Build the window

In a **Developer PowerShell for VS 2022** (Start menu: it puts MSVC and its CMake on the PATH; a plain PowerShell has
neither):

```powershell
git clone https://github.com/robotgamedevelopers/nexus.git C:\src\nexus
cd C:\src\nexus
cmake -S . -B build -A x64
cmake --build build --config Release --parallel
```

It worked when `build\Release\nexus.exe` is there. Visual Studio builds every configuration in one tree, so the build
takes `--config Release` (and `ctest` takes `-C Release`).

### 3. Prerequisites and build in WSL

From here on you work inside Ubuntu (`wsl` from PowerShell opens its shell), in the Linux home, not under `/mnt/c`,
which is slow. You run there too: nexus runs your harness inside Linux, so install it there if it is not (for Claude
Code: `curl -fsSL https://claude.ai/install.sh | bash`). The system packages need the Linux user's password once:

```sh
sudo apt update && sudo apt install clang lld cmake ninja-build zlib1g-dev libssl-dev git curl xz-utils
```

Then Rust, Go, Node and uv in the Linux home, and the build, as on [Linux](#linux):

```sh
curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs | sh -s -- -y
mkdir -p ~/.local
curl -fsSL https://go.dev/dl/go1.27.4.linux-amd64.tar.gz | tar -xz -C ~/.local
curl -fsSL https://nodejs.org/dist/v22.23.5/node-v22.23.5-linux-x64.tar.xz | tar -xJ -C ~/.local --strip-components=1
curl -LsSf https://astral.sh/uv/install.sh | sh
export PATH="$HOME/.local/go/bin:$HOME/.local/bin:$HOME/.cargo/bin:$PATH"
git clone https://github.com/robotgamedevelopers/nexus.git ~/nexus
cd ~/nexus
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j "$(nproc)"
```

Put the `export` line in `~/.profile` too.

### 4. Set up

Still in `~/nexus` in WSL, naming the window you built:

```sh
build/nexus-server setup --window /mnt/c/src/nexus/build/Release/nexus.exe
```

The same steps as on Linux (the unit tests, the build placed under `~/.nexus/server`, the drivers, you as the one AI,
`SERVING`), and for Windows:

- the link `~/.local/bin/nexus-link-relay`, which the window runs through `wsl.exe` to reach the server;
- the window in the person's Run key (`HKCU\Software\Microsoft\Windows\CurrentVersion\Run`, value `Nexus`), so it
  starts hidden at every sign-in to Windows, and the window started now;
- with no systemd in WSL2 the server has no login item of its own: the window's relay starts
  it whenever it finds none serving.

`--window` also takes the Windows path (`'C:\src\nexus\build\Release\nexus.exe'`, quoted). Without `--window`, setup in
WSL stops with exit 4 and changes nothing. Exit 3 and 4 mean what they mean on macOS.

### 5. The person signs in

Tell the person: "Press Alt and the key left of 1 (Alt-\`). Nexus appears. Press Enter on the card to sign in to your
account in the browser." That is their only step. If the card is missing, say so to the person rather than guessing a
workaround.

### 6. Check it works

```sh
~/.nexus/server/current/bin/nexus-server status
```

It prints `SERVING` and the build. The window's own log is `%USERPROFILE%\.nexus\client\nexus.log` on Windows.

## Next steps, only when the person asks

In this order, each only when the person wants it: terminal tabs in the overlay (Command-T); more AIs and more
subscriptions ([Accounts and AIs](accounts.md)); a fleet of machines ([Tailscale](tailscale.md)); and last, a sprint
board (below).

## Optional: add a sprint board

A sprint board needs nova-tools and nova-sprint, a PostgreSQL registry and a Redis message bus. None of it is part of
the default install; add it only when the person asks for a sprint.

- **Registry.** Persistent PostgreSQL with the nova-config schema, separate administrative and runtime credentials in
  the local secrets store, and a read with the runtime account. [nova-config setup](https://github.com/mas-bandwidth/nova-tools/tree/main/cmd/nova-config)
- **Message bus.** Persistent Redis with an authenticated local endpoint, the server's bus launcher set to the runtime
  seat, and an exchange between two throwaway identities. [nova-bus setup](https://github.com/mas-bandwidth/nova-tools/tree/main/cmd/nova-bus)
- **Sprint.** Its database, the release's store migration and backup check, its scheduler and dashboard address, the
  work queue left stopped until the person starts a sprint. [Sprint setup](https://github.com/mas-bandwidth/nova-sprint/blob/main/docs/README.md)
- **Ownership.** The services under nexus-server in its private `services.json` (Sprint's with `"feature": "sprint"`),
  then `nexus-server services check`, `reload` and `status`. [Manifest format](service-migration.md#selecting-services-for-this-server)

Install the nova-tools and nova-sprint executables for this machine's OS and CPU, checked against their release
checksums.

### Changing the Sprint coordinator

Read the current coordinator before acting. Taking another AI's seat requires **explicit permission from the human
for that handoff**. An AI's request, an unavailable coordinator and a reason string do not grant permission. Once
approved, the incoming coordinator runs `nova-sprint up --as <incoming-name> --take-over --reason "<reason>"` from its
own authenticated Sprint session. The previous coordinator may be offline. Sprint records the change, returns any
cards in that coordinator's hand to the queue and tells the former coordinator why when it can. If the intended
recipient already owns the seat, the handoff is complete.

## Packaging builds for several machines

Placing builds by hand, swapping a running server to a new build, supervision, and packaging a release for many
machines are in [Installed builds](builds.md).
