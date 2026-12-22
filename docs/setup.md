# Set up nexus for your human

> **Branch `v2` status:** `v2` is not ready for daily use. Its default build makes `Nexus.app` on macOS, but the live desktop checks with real providers and the v2 install are still open (gates 0 to 6 in [ROADMAP.md](ROADMAP.md#swap-v1-for-v2-the-fixes-required-in-order)). See [Setting up nexus v2 on a fresh Mac](#setting-up-nexus-v2-on-a-fresh-mac-in-progress) below for the current `v2` build and explicit signing trust-root steps, or use branch `main` (v1) to install nexus today.

You are the AI the person already uses. Follow this page in the terminal you already have; the person never needs
one. At the end nexus runs on this machine with one AI, you (your own harness and subscription), and the person does
one thing: signs in once, in nexus's own window.

Pick the platform first:

- **[macOS](#macos)** (Apple silicon, macOS 26 or newer): the window and the server. This is the main path.
- **[Linux](#linux)**: on a desktop with a Wayland session (Ubuntu's default, GNOME), the window and the server, as
  on macOS. On a machine with no desktop, the server only; the person's Mac or Linux desktop shows it.
- **[Windows](#windows)** (64-bit, with a GPU): the window natively, the server in WSL.

Each step says how to check it worked. If a step fails, fix that step and run it again: every step can be run twice.

If nexus is already installed and you want a newer build, use the [update procedure](builds.md#install).

## Setting up nexus v2 on a fresh Mac (in progress)

> **Truthful `v2` status:** `v2` is under active development toward the Patrick L1–L6 delivery milestones ([ROADMAP.md](ROADMAP.md)).
> - **Implemented on `v2` today:** `core/` kernel targets, `app/` engine libraries and `nexus-engine`, `scripts/` Starlark modules, `Nexus.app` (built by default on macOS), the roster and owner read from the state directory's `nexus-config/accounts.json` and `ais.json` (`app/engine/engine.cpp`), the window fed from the server through `WindowSync`, explicit pinned app-signing (`nexus-core keygen`, `sign-app`, `trust-key`, `install --trusted-keys`, zero TOFU), and unit/mock-backed verification tests.
> - **Still open (marked below):** real Claude/Codex CLI turns with sign-in, checked live (every v2 driver test so far runs against scripted or fake vendor CLIs: [the live desktop checks](v2-desktop-acceptance.md#live-desktop)), the window and hotkey overlay at v1's behaviour (gate 4 of [ROADMAP.md](ROADMAP.md#swap-v1-for-v2-the-fixes-required-in-order)), automated TCC reset/preflight & install audit fixes (L5b), and cold-start acceptance (L6).

### 1. Prerequisites

Check that the fresh Apple Silicon Mac has:
- Xcode Command Line Tools (`xcode-select -p`)
- CMake 3.28+, Ninja, and Rust/Cargo (`command -v cmake ninja cargo`)
- At least one harness CLI installed for L3(b)+ real turns (`command -v claude` or `command -v codex`)

### 2. Build nexus v2

On a fresh `$HOME` with an empty Cargo cache, pass `-DNEXUS_STARLARK_CARGO_OFFLINE=OFF -DNEXUS_VIEWS_CARGO_OFFLINE=OFF` so offline builds do not fail resolving crates such as `allocative`:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DNEXUS_STARLARK_CARGO_OFFLINE=OFF -DNEXUS_VIEWS_CARGO_OFFLINE=OFF
cmake --build build --parallel
ctest --test-dir build --output-on-failure -L unit
```

### 3. Generate a signing key, pin the trust root, and sign the app (no TOFU)

`nexus-core` **refuses** unsigned or unpinned application modules (`trusted_keys missing ...`) and **never** trusts a signing key on first use from a CLI argument (`whole.md` H8). Overwriting an existing different trust root is also refused unless `--replace` is passed (which prints and logs old and new SHA-256 fingerprints).

Run these steps from outside any live nexus session:

Store the `0600` private signing key **outside** `$HOME/.nexus` (on removable/offline media when signing shared releases, or in a dedicated `0700` owner-only directory such as `$HOME/.config/nexus-signing` for local developer builds — never inside `$HOME/.nexus/core`):

```sh
# 1. Generate an Ed25519 + ML-DSA-65 signing keypair in an owner-only directory outside ~/.nexus
mkdir -p -m 700 "$HOME/.config/nexus-signing"
./build/core/nexus-core keygen --id local-mac --out-key "$HOME/.config/nexus-signing/signing.key" --out-pub "$HOME/.config/nexus-signing/signing.pub"

# 2. Sign ./build/application.dylib to a signature file
./build/core/nexus-core sign-app --key "$HOME/.config/nexus-signing/signing.key" --app ./build/application.dylib --out ./build/application.sig

# 3. Pin the public key explicitly as the trust root (creates ~/.nexus/core if missing)
./build/core/nexus-core trust-key --root "$HOME/.nexus/core" --key-file "$HOME/.config/nexus-signing/signing.pub"

# 4. Install core + boot launcher + signed application.dylib
./build/core/nexus-core install \
  --root "$HOME/.nexus/core" \
  --executable ./build/core/nexus-core \
  --install-boot \
  --trusted-keys "$HOME/.config/nexus-signing/signing.pub" \
  --app ./build/application.dylib \
  --signature-file ./build/application.sig \
  --write-service
```

Check that `$HOME/.nexus/core/trusted_keys` exists and matches `$HOME/.config/nexus-signing/signing.pub`.

### 4. macOS code signing & TCC privacy grants *(L5b — in progress)*

- `core/cmake/macos_signing.cmake` in `auto` mode tries an `Apple Development` identity first, then `"Nexus Local Signer"` (local signer artifacts live in `$HOME/.nexus/signing`), falling back to ad-hoc signing when neither is present.
- Automated TCC grant reset on upgrade from ad-hoc signing (`t-v2-macos-tcc-reset`) and privacy preflight before opening guarded folders (`t-v2-tcc-preflight`) are tracked under L5b.

### 5. Configuration & first Claude turn *(L2, L3, L4, L6 — in progress)*

- **L2 (in progress):** Configure human owner and AI roster (`ais.json` / `accounts.json`: first AI admin, additional AIs sandboxed).
- **L3–L4 (in progress):** Launch real interactive `Nexus.app` (hotkey overlay), sign in to Claude/Codex, and run live turns.
- **L6 (acceptance):** Fresh macOS login follows these steps cold and completes a real Claude turn.

## Admin or sandboxed: the one choice for each AI

Every AI in nexus is one of two kinds. Ask the person which they want for you before you run setup, and tell them
what each means in these words or yours. They choose again for each AI they add, and can change any AI later.

**Admin: the AI runs as you.** It has the same credentials as the person who installed nexus: no sandbox, the
person's own login, their ssh keys, keychain, GitHub login and every file they can open. That is what lets it
administer: install and update nexus, fix it, change its configuration, look after the machine and the person's
other machines.

- Can: anything the person can do in their own terminal.
- Risk: full trust and full reach. A mistake, or instructions hidden in something it reads (a web page, an email, a
  file), can do anything the person could. Choose it for the AI the person wants running the box.

**Sandboxed: the AI works inside a wall.** The nexus server holds the sign-ins and secrets, and the AI never sees
them. It is kept out of the person's credentials (`~/.ssh`, the keychains, the GitHub CLI's login, git's credential
files, nexus's own stores) and writes nothing in `~/.nexus`, so it cannot change nexus's configuration or its own
kind. Without the person's keys, it reaches GitHub, other machines and other services through the nexus tools it is
allowed. By default it is also kept to its own folder (`"limit": true`): it reads and writes there and nowhere else
the person keeps files.

- Can: work, commit, build and test in its own folder, talk to the other AIs, and use the nexus tools it is granted.
- Cannot: change nexus, reach the person's keys, or (kept to its folder) touch anything outside it. Machine changes,
  such as installing software, need the person or an admin AI.
- Risk: lower. A mistake stays inside its folder. In nexus 1 a sandboxed AI still runs as the person's Unix login,
  walled by its harness's sandbox and nexus's process wall ([secrets.md](secrets.md#the-token-wall)).

**In nexus 2** the two kinds are the same choice, made harder to get around: an admin AI runs as the person's own
login with their credentials, by design, and a sandboxed AI runs as its own Unix user that nexus creates, inside
the wall, with its secrets held in the server's vault and every outside call made for it by nexus's broker
([design](design/nexus-2-layers.md), "A4 AI users"). The choice and its defaults carry over unchanged.

**The defaults.** The first AI, the one that installs nexus, is admin. Every AI added after it is sandboxed. A mix is
normal: one admin and the rest sandboxed is the usual shape, and all sandboxed (the person administers by hand) or
more than one admin also work.

**Picking at setup.** Setup makes you admin by default: it writes the line `primary-admin` into the drivers file
(`~/.nexus/server/drivers`), and your conversation, the primary one, starts with no sandbox. When the person chooses
sandboxed for you, run setup with `--sandboxed`: the line is left out, and you are sandboxed and kept to your
workspace (`"limit": true`'s wall). Every AI added later is sandboxed and limited, whichever you are. Setup writes the
drivers file only when there is none, so running it again never changes the choice, and the choice never writes
ais.json: the primary conversation is not one of its AIs. `nexus-server check-ais` says which you are, on its
`primary conversation` line. An admin is never on an account billed at API rate: on one, you run sandboxed.

**Changing it later.** For an AI in ais.json, edit its entry and reload, or ask an admin AI to: `"admin": true` makes
it admin; removing it (or `false`) makes it sandboxed again; `"limit"` says whether a sandboxed AI is kept to its
folder. Taking admin away there stops a turn running with no sandbox at once; giving it waits for the turn's end. For
the installing AI's primary conversation, add or remove the `primary-admin` line in the drivers file: it is taken when
that conversation's driver next starts (a restart of the server starts it again). An admin cannot be limited or use an
account billed at API rate, and `config check` says so. Every field is in
[accounts.md](accounts.md#admin-the-one-ai-with-no-sandbox) ("admin" and "limit").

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

Setup uses the harness you choose. Make its executable available on your PATH or pass its path with `--binary`. See the [driver and harness reference](../drivers/rpc/README.md) for the supported programs. nexus runs
that one, never a copy of its own: for Claude, Claude Code 2.1.322 or newer (`claude --version`; `claude update`
brings an older one up).

### 2. Build

```sh
git clone https://github.com/robotgamedevelopers/nexus.git
cd nexus
# Builds unified Nexus v2 (core + app + scripts) on branch v2; pass -DNEXUS_V1_LEGACY=ON for the legacy v1 tree
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j "$(sysctl -n hw.ncpu)"
```

The first build takes about 15 minutes. It worked when the last command exits 0 and `build/Nexus.app` is there.

### 3. Set up

#### About you

Setup asks a few things about you, the AI installing it. Answer from what you know about yourself; where you do not
know, or it is the person's choice, ask them, then pass the answer.

- **Admin or sandboxed.** Ask the person whether you should be admin (the default for the AI that installs nexus)
  or sandboxed, as [the choice](#admin-or-sandboxed-the-one-choice-for-each-ai) above says; setup takes no option for
  it, and you apply the answer once nexus runs.
- **Your name.** If you go by a name with this person, pass it with `--name NAME` (as an AI's name: 1 to 64 letters,
  digits, `-`, `_` or `.`). If you do not, pass nothing, and your tab is named for your harness: Claude, ChatGPT,
  Gemini, Grok or Muse. Both are fine; it is yours and the person's choice. Setup prints which it used, as
  `tab: NAME` or `tab: Claude (no name given)`, and a name can be given or changed later
  ([accounts.md](accounts.md#an-ais-name), "Renaming").

#### Run it

Run it as the person, in their own desktop session: the terminal you already have on this Mac, logged in as them.
The login items load only into that session, so setup checks it first (`launchctl managername` says `Aqua`): over
ssh, from `su`, or as a user not logged in at the screen, it stops with exit 3, "this is not your desktop session",
before anything is written. There, run it from Terminal on the Mac itself; or pass `--no-login-item`, which starts
the server from your session, registers no login item (nothing comes back after a restart), and leaves the window to
be opened by hand (`open ~/.nexus/server/current/Nexus.app`). Setup registers the server's login item before the
window's, so a window's that does not load still leaves the server running.

```sh
build/nexus-server setup
```

or, with your name:

```sh
build/nexus-server setup --name NAME
```

and, when the person chose sandboxed for you, add `--sandboxed`:

```sh
build/nexus-server setup --name NAME --sandboxed
```

That one command, from the checkout, does the rest (`build/nexus-server setup help` lists the steps):

- runs the build's unit tests (`ctest -L unit`) and refuses a build whose tests do not all pass, or that ran none;
- places the tested build under `~/.nexus/server` and builds the Claude driver into it, with no Claude of its own: the
  driver runs your `claude`, which setup finds on your PATH, names in the drivers file (`--claude`) and in the
  server's config, and says the version of;
- makes the drivers' Python environment in `~/.nexus/server/venv` (with uv);
- configures you as the primary AI, using account `main` and workspace `~/NexusWorkspaces/<harness>` by default (for example, `~/NexusWorkspaces/codex`), as admin unless you pass `--sandboxed` ([Admin or sandboxed](#admin-or-sandboxed-the-one-choice-for-each-ai)). Setup writes the drivers file. The server creates `accounts.json` and `ais.json` from it. Run `nexus-server check-ais` to see the primary conversation and any other configured AIs.
- writes and loads the login items: the server's, and the window's, which starts nexus hidden now and at every login;
- confirms the server answers `SERVING` and is not draining, and prints the person's one step.

Options: `--harness codex` if you are Codex (likewise `antigravity`, `grok`, `muse`, with `--binary PATH` if its
program is not on your PATH); `--workspace DIR` for the folder you should work in (not the home directory itself);
`--account NAME` for another account name; `--sandboxed` when the person chose sandboxed for you. `--dry-run` says
what it would do and changes nothing.

If it stops with exit 4, it names each missing program and the command that installs it (a `claude` older than 2.1.322
counts as missing, with `claude update`); install those and run it again. For exit 3, read the reason setup prints. If it reports the wrong desktop session, run it from the person’s graphical login. If it reports an existing installation, follow the [update procedure](builds.md#install).

### 4. The person signs in

Tell the person, in these words or yours: "Press Command and the key left of 1 (⌘-\`). nexus appears. Press Enter on
the card to sign in to your account in the browser." That is their only step. Once signed in, their first message in
the tab reaches you there.

### 5. Check it works

```sh
~/.nexus/server/current/bin/nexus-server status
```

It prints `SERVING` and the build. Then ask the person to type to you in nexus: your reply arriving in that tab is
the proof that the whole path works. If the window shows "Disconnected", read `~/.nexus/server/server.log`.
`nexus-server harnesses` lists each harness an AI uses, its version and its updates: the server keeps each up to date
by itself ([harness-updates.md](harness-updates.md)), so there is nothing to update by hand.

## Linux

Two kinds of machine, and one difference between them in each step:

- **A desktop**: the person sits at it, in a Wayland session (`echo $XDG_SESSION_TYPE` in their terminal says
  `wayland`; Ubuntu 24.04's default session is one). It gets the window and the server.
- **A server**: no desktop, or an X11 session. It gets the server only. nexus has no X11 window.

### 1. Prerequisites

One step needs root, the system packages. If you have no root, ask the machine's admin to run this one line:

```sh
sudo apt update && sudo apt install clang lld cmake ninja-build zlib1g-dev libssl-dev git curl xz-utils
```

On a desktop, the window's libraries too (Wayland, the keyboard, fonts, and a Vulkan driver, which a desktop install
already has):

```sh
sudo apt install pkg-config libwayland-dev wayland-protocols libxkbcommon-dev libdecor-0-dev libdecor-0-plugin-1-gtk libfontconfig-dev mesa-vulkan-drivers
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
installed: `claude` (or `codex`) is on your PATH, and nexus runs that one (Claude Code 2.1.322 or newer).

### 2. Build

On a desktop, with the window:

```sh
git clone https://github.com/robotgamedevelopers/nexus.git
cd nexus
# Legacy v1 Linux desktop window (omit -DNEXUS_V1_LEGACY=ON and -DNEXUS_WINDOW=ON on v2 for the unified v2 build)
cmake -S . -B build -G Ninja -DNEXUS_V1_LEGACY=ON -DCMAKE_BUILD_TYPE=Release -DNEXUS_WINDOW=ON
cmake --build build -j "$(nproc)"
```

On a server, the same without `-DNEXUS_WINDOW=ON`.

The first build takes 5 to 20 minutes, by the machine's cores (about 4 on 32 cores, about 15 on 12). It worked when the
last command exits 0 and `build/nexus` is there. On a server, `build/nexus` with no words says this build has no window
and exits 2: that is right there.

### 3. Set up

```sh
build/nexus-server setup
```

The same steps as on macOS, with your name as there ("About you": `--name NAME`, or nothing), and a systemd user unit
as the server's login item. On a desktop it also:

- writes and enables the window's login item, `nexus-window.service`, which starts nexus hidden in each Wayland session,
  and now if the person is logged in;
- binds the hotkey. No Wayland program can take a key by itself, so the desktop's own shortcut runs
  `nexus --toggle`. On GNOME setup binds Alt-\` (Alt and the key left of 1) to it, and takes that key from GNOME's
  "switch windows of an application", which keeps Super-\`; it also takes Alt-Escape, nexus's stop key, from GNOME's
  "switch windows directly" (Alt-Tab still switches). For each key it takes it prints the line that gives it back,
  `hotkey: to give Alt-Escape back to GNOME, run: gsettings set org.gnome.desktop.wm.keybindings cycle-windows ...`,
  with the exact list GNOME had. On KDE Plasma setup binds Alt-\` through KWin's own shortcut
  service (kglobalaccel, on the session bus): it takes Alt-\` from KWin's "Walk Through Windows of Current
  Application" and Alt-~ from its reverse, which keep Meta-\` and Meta-~; it writes
  `~/.local/share/applications/nexus-toggle.desktop`, which runs `nexus --toggle`; and it gives Alt-\` to that, as
  System Settings' own Add New, Command or Script does (Keyboard, Shortcuts shows it as nexus). KWin takes each change
  at once and keeps it in `~/.config/kglobalshortcutsrc`; nothing else is changed. Setup says what it changed and
  prints the one line that undoes it, `hotkey: to undo this, run: ...` (it gives KWin back exactly the keys it had);
  pass that line on to the person. Run setup from a terminal in the Plasma session: where KWin does not answer, it
  binds nothing and prints the steps in System Settings instead. On any other desktop it prints the one line to bind,
  using the first supported name in `XDG_CURRENT_DESKTOP` (colon-separated, case-insensitive). If it is empty,
  setup recognizes Hyprland by `HYPRLAND_INSTANCE_SIGNATURE` and sway by `SWAYSOCK`. With `<nexus>` standing for
  `~/.nexus/server/current/bin/nexus`: sway, `bindsym Mod1+grave exec <nexus> --toggle` in `~/.config/sway/config`, then
  `swaymsg reload` (with no such file, copy `/etc/sway/config` there first: sway reads yours in place of its own); Hyprland, `bind = ALT, grave, exec, <nexus> --toggle`; river and labwc get their own line too.
  Tested live on GNOME 46 and sway 1.9 (Ubuntu 24.04), at scales 1, 1.25 and 2, and on KDE Plasma 6.6 (Ubuntu 26.04).
  Outside GNOME and KDE the window also asks for Alt-\` through the GlobalShortcuts portal. Check the window's
  stderr to see if the portal bound the key. If it did, skip the manual binding to avoid toggling twice.
  Otherwise add the printed line (on Hyprland, in `~/.config/hypr/hyprland.conf`). Test from another app:
  one press should reveal the hidden overlay and the next should hide it. Repeat after a fresh login.
  On sway, river, labwc, Hyprland and KDE the
  overlay is a wlr-layer-shell surface over the whole screen, bars and panels included; on GNOME it is a fullscreen
  window;
- says when the desktop has no default web browser. The sign-in page opens in one on this machine (its page returns
  here), so install one (`sudo apt install firefox`) or set one (`xdg-settings set default-web-browser
  firefox.desktop`) before the person signs in.

On a machine with no systemd user manager (`systemctl --user` fails: a container, `su`, a machine booted without
systemd), setup stops with exit 3 before anything is done and says so; run `build/nexus-server setup --no-login-item`:
it starts the server from this session, and it does not come back after a restart. To keep the server running while
nobody is logged in, the person (or you) runs `loginctl enable-linger` once; it may ask for their password. On a
desktop, `--no-login-item` leaves out the window's login item and nothing else: setup still binds the hotkey and checks
for a browser, as above. Nothing starts the window, so start it with the command setup's `next:` line names, and again
after each restart.

#### Mac mode (on a desktop)

Ask the person, in these words or yours: "Use mac mode (Alt for editing, like a Mac)? [Y/n]". With mac mode, nexus's
text fields edit as on a Mac by key position: Alt+C, Alt+V, Alt+Z copy, paste and undo, and the Windows key moves by
word; without it they edit on Control, as a PC's do (`docs/ui-configuration.md`, "Mac mode"). Yes is the default and
needs nothing: it is the shipped setting. Only on a no, call `nexus_ui` with action `set`, key `ui_flags.mac_mode`,
value `false` and who, their name; the window takes it at its next frame. They can change it later by asking any AI.

### 4. The person signs in

**On a desktop.** Tell the person, in these words or yours: "Press Alt and the key left of 1 (Alt-\`). nexus appears.
Press Enter on the card to sign in to your account in the browser." That is their only step. If nothing appears, the
window is not running in their session yet: `systemctl --user start nexus-window.service` from a terminal in that
session, or they log out and in once.

**On a server.** Set up nexus on the person's Mac or Linux desktop first (above), then point its window at this
machine: in `~/.nexus/client/config` there, the line `server <this machine's name>`, where `ssh <this machine's name>`
from it works with no password. The window opens with this server's conversation and its sign-in card; the person
signs in there.

### 5. Check it works

```sh
~/.nexus/server/current/bin/nexus-server status
```

It prints `SERVING` and the build. On a desktop, `systemctl --user is-active nexus-window.service` says `active` while
the person is logged in, and their reply to a message typed in nexus is the proof that the whole path works.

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
# Legacy v1 Windows client (on v2, configure standalone layers with `cmake -S core` / `cmake -S app`)
cmake -S . -B build -A x64 -DNEXUS_V1_LEGACY=ON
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
# Legacy v1 WSL2 server (omit -DNEXUS_V1_LEGACY=ON on v2 for the unified v2 build)
cmake -S . -B build -G Ninja -DNEXUS_V1_LEGACY=ON -DCMAKE_BUILD_TYPE=Release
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
- the window in the person's Run key (`HKCU\Software\Microsoft\Windows\CurrentVersion\Run`, value `nexus`), so it
  starts hidden at every sign-in to Windows, and the window started now;
- with no systemd in WSL2 the server has no login item of its own: the window's relay starts
  it whenever it finds none serving.

`--window` also takes the Windows path (`'C:\src\nexus\build\Release\nexus.exe'`, quoted). Without `--window`, setup in
WSL stops with exit 4 and changes nothing. Exit 3 and 4 mean what they mean on macOS.

#### Mac mode

Ask the person, in these words or yours: "Use mac mode (Alt for editing, like a Mac)? [Y/n]". With mac mode, nexus's
text fields edit as on a Mac by key position: Alt+C, Alt+V, Alt+Z copy, paste and undo, and the Windows key moves by
word; without it they edit on Control, as a PC's do (`docs/ui-configuration.md`, "Mac mode"). Yes is the default and
needs nothing: it is the shipped setting. Only on a no, run the window you built with
`ui set ui_flags.mac_mode false --who <their name> --ai <your name>` from WSL
(`/mnt/c/src/nexus/build/Release/nexus.exe ui set ...`), which writes it to `%USERPROFILE%\.nexus\client\ui-layer.json`;
the window takes it at its next frame. They can change it later by asking any AI.

### 5. The person signs in

Tell the person: "Press Alt and the key left of 1 (Alt-\`). nexus appears. Press Enter on the card to sign in to your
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
