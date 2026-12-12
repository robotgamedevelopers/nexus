# Using nexus

nexus is a keyboard-driven client, on macOS and on a Linux desktop (Wayland), for working with several AI harnesses. Each AI gets a named tab, a conversation and a working directory. The server runs the harnesses and keeps their state. You can close the client and reconnect while a turn continues on the server.

For a first install, point your current AI harness at the repository and ask it to [set up nexus](setup.md). The AI handles the commands (on macOS and Linux they end in one, `build/nexus-server setup`). You handle your provider sign-in, and one choice: whether each AI is [admin or sandboxed](setup.md#admin-or-sandboxed-the-one-choice-for-each-ai) (the installing AI is admin by default, every AI added later sandboxed).

## Picking a setup

The client and server can run on the same Apple silicon Mac with macOS 26 or newer. An always-on server can keep working while the laptop sleeps. Start with the harness you already use. You can add AIs or other harnesses later. [Accounts and AIs](accounts.md)

On a [Linux desktop](setup.md#linux), build the Wayland window. On [Windows](windows.md), the window is native and the server and terminal tabs run in WSL2. The [iPhone and iPad guide](ios.md) covers the device and simulator builds; on an iPhone you talk to your AIs by voice ([voice.md](voice.md)). The [Android guide](android.md) covers the Android build, a tablet first. The [Apple Watch prototype](watch.md) runs against a Mac relay in the simulator. See its [remaining device work](watch.md#not-yet) and the [platform roadmap](ROADMAP.md).

## Find a guide

| What you want to do | Where to start |
|---|---|
| Send a message, use the keyboard, or give an AI a goal | [The window today](#the-window-today) · [Keyboard profile](policy.md#start-with-the-keyboard-driven-client) · [Session goals](goals.md) |
| Add an AI or change its account | [Accounts and workspaces](accounts.md) · [Admin or sandboxed](setup.md#admin-or-sandboxed-the-one-choice-for-each-ai) · [Sign-in and secrets](secrets.md) |
| Change the appearance, shortcuts, or tab types | [UI settings](ui-configuration.md) · [Preview and apply a profile](policy.md#edit-preview-and-apply) · [Plugin registration](plugins.md) |
| Operate a server or update an installation | [The server](#the-server) · [Install an update](builds.md#install) · [Service migration](service-migration.md) · [Continuity across restarts](continuity.md) |
| Understand access and authentication | [Desktop and server security](security.md) · [Authentication contracts](authentication.md) · [Account state machines](account-layer.md) |
| Work on nexus itself | [Source map](the-code-that-runs-you.md) · [Driver protocol](driver-protocol.md) · [Wire and store formats](formats.md) · [CI tiers](ci-tiers.md) · [Formal models](../models/README.md) |
| Try a client without a provider subscription | [Mock provider (testing nexus only)](mock.md#the-mock-provider) · [Scripted development server](mock.md) |

## The window today

On macOS the client starts hidden at login and connects to its server. Command plus the tilde key
(the physical key left of 1, without Shift) toggles the overlay from any app. `nexus server setup` (docs/setup.md)
writes the window's login item, which starts it from `~/.nexus/server/current/Nexus.app`. With no `server` line in
`~/.nexus/client/config` the window runs its server on this machine directly, with no ssh. A `server <host>` line
(for example, `server buildbox`) names a server on another machine, reached over ssh with no password prompt.

To update a running macOS client from a local build, run the following in the checkout.

~~~sh
tools/nexus-update-client build/Nexus.app ~/Applications/Nexus.app
~~~

The update script verifies the staged application signature and atomically swaps the installed bundle.
The open window watches that directory and takes a compatible native renderer on its next frame.
Its session, selected tab and unsent draft stay in the running host. Updates that change the host,
its C++ interfaces or its build configuration take effect on the next launch. Installing the first
build with this support also takes one relaunch. A Developer ID build requires the replacement to
meet its signing requirement. Local builds use ad-hoc signing by default.

On a Mac with an active graphical login that no person is using, `NEXUS_TEST_DISPLAY=1 python3
tests/window/client_reload_mac.py build` exercises an isolated window and temporary app copies using a
single-configuration Ninja build; without `NEXUS_TEST_DISPLAY=1` it refuses, as every test that opens a window does.

The overlay is a see-through window over the whole screen, above other apps and their fullscreen
Spaces, with no Dock icon.
Escape hides it too, and so does switching away: Command-Tab, a click on another app, or Mission Control. With
`--windowed` it is a normal window instead.

Each AI the server holds (its `ais.json`, `docs/accounts.md`) has a tab, and an AI added or removed there
gets or loses its tab as soon as the server applies the change (`nexus-server config reload`). The dashboards come
first: one tab for each `dashboard [id=<id>] <url> <name>` line in the server's config (`docs/accounts.md`), in its order,
labelled with its name, and none when it has no such line. Cmd-1 to Cmd-0 select the first ten. Drag a tab to
reorder the tabs; the order is kept across launches. The [shipped keyboard profile](policy.md#start-with-the-keyboard-driven-client) enables message staging. Enter holds ordinary text locally and an empty Enter releases the held text. With an empty composer and no local hold, Command-Enter gives feedback without interrupting a turn. For the other send and interrupt cases, see [prompt controls](ui-configuration.md#prompt-controls). Cmd-Escape is stop. Cmd-plus and Cmd-minus make all text larger and smaller,
and the size is kept across launches.

Cmd-T opens a terminal tab after the AI tabs. By default the login shell starts in your home directory.
The title stays blank until the shell name is available.
Cmd-W closes the console and selects its left neighbor in the same group, or its right neighbor at the left edge.
Closing the last console in the group returns to the previously selected open tab. The console also closes when its shell exits. Terminal tabs can be dragged among themselves, never in among the AIs. The
terminal tabs open at quit come back at the next launch, in the same order, each a new login shell in the directory
its shell was last in (the home directory if that is gone); what a terminal showed, and any program running in it, do
not come back. On a terminal tab every key that is not a Command chord, Escape included, goes to the shell. The
window opens on the tab that was selected when it quit, a terminal tab included.

The desktop window reads these optional lines from `~/.nexus/client/config` at launch. On Windows the file is
`%USERPROFILE%\.nexus\client\config`. The shell and its arguments stay fixed.

- `terminal-directory /work/my project` starts new tabs in that directory. Use an absolute path, inside WSL2 on
  Windows. Spaces are literal. Restored tabs still use their saved directories. Missing directories fall back to home.
- `terminal-scrollback 20000` keeps up to 20,000 lines per tab. The default is 10,000. Choose 1 through 1,000,000.
- `terminal-prewarm off` waits for a tab before starting its shell. By default macOS and Linux prepare a spare shell
  in the configured directory. Windows always waits.
- `terminal-wsl-term xterm` sets TERM inside WSL2. The default is `xterm-256color`.

On Windows a terminal tab runs the default WSL2 distribution's login bash. By default it starts in
its home directory (`wsl.exe --cd ~ --exec /usr/bin/env TERM=xterm-256color /bin/bash --login -i`), with the prompt its
own `.bashrc` sets. A restored tab starts in the directory its shell was last in when that is a Linux directory still
there, and in the WSL2 home otherwise. Without WSL2, or with no Linux distribution it can start, the tab shows one line
saying what is missing and how to install it (`wsl --install` in PowerShell); close it with Cmd-W and open a new one
once WSL2 runs. `wsl --status` in PowerShell says what WSL2 lacks, and `wsl --list --verbose` which distribution is the
default.

A terminal tab shows the title its program sets. While its shell runs ssh, the tab shows where ssh goes instead: the
fleet machine's name from `nova-config machine list` when the destination is the machine's name,
`<name>.<tailnet>.ts.net`, its address or any of those after `user@`, and otherwise the host as typed. A program on the
remote side that sets its own title does not change it. When ssh ends, the tab has its label from before the session
back until its shell sets a new title. A nested ssh on the remote machine is not seen: the tab names the machine the
local ssh reaches.

For those machine names, nexus finds `nova-config` on the PATH your login shell gives,
or at the full path its config names (`nova-config <path>` in `~/.nexus/client/config`, below); without it, ssh tabs
show the host as typed.

The window writes its errors to stderr. On Windows it has no terminal, so unless stderr was redirected they go to
`%USERPROFILE%\.nexus\client\nexus.log`, appended to on each launch; if the hotkey does not register, a message box says
so and names that file. On Windows only the window is native: `nexus-server` and the link run as the Linux build inside WSL2
(below, "The server").

## Where nexus keeps things

Everything nexus keeps lives under `~/.nexus` (mode 0700), in two homes, each mode 0700 and each with its own
config. Whichever side starts first makes `~/.nexus`; each side makes its own home. Every token and key is a file of mode 0600 there: none is read from
the Keychain, the environment or another tool's directory (`~/.claude` included).

```
~/.nexus/client/                the window
    config                      its settings, including the terminal preferences above
    tab-order.txt, tab-layout.json, selected-tab.txt, text-scale.txt, hide-mode.txt, terminals.txt
                                its saved order, layout, selection, text size, hide mode and terminals (every
                                window, desktop, iOS and Android, keeps these through src/client_home_keep.h)
    kept-drafts.txt, kept-drafts.lock
                                the drafts of AIs taken off a server, kept by server and name until they return,
                                and the lock every window's change of them takes
    composers.txt, composers.lock
                                every AI tab's held message and draft, by server and name, given back at the
                                next launch, and the lock every window's change of them takes
    nexus.log                   Windows only: its errors
~/.nexus/server/                nexus-server (`--dir` gives another directory)
    config                      its settings (it takes none yet)
    drivers                     which program drives which AI
    store/                      the tabs and what each window has had applied
    server.sock, server.log     its control socket (mode 0600) and its log
    accounts/<name>/            one harness login each (always here, whatever `--dir` says)
        oauth-token             the Claude account's token, mode 0600
```

A config file holds one setting per line, `<key> <value>`; a line starting with `#` is a comment. A key the side does
not know is a warning and skipped; a key with no value, or one given twice, is an error naming the file and the line
(the server does not start on one; the window logs it and goes on without that line). No config file means the
defaults: `nova-config` found on the login shell's PATH, and `server localhost`.

On Windows the two sides are two machines as far as nexus is concerned: the native window's home is
`%USERPROFILE%\.nexus\client` (with its own config), and `nexus-server`, inside WSL2, keeps its own
`$HOME/.nexus/server` in the Linux home there. They are different directories on purpose; each side reads only its own.

## The server

`nexus --server <host>` is the window talking to `nexus-server` on another machine. The window runs
`ssh <host> nexus-server new` (through the login shell there, so `~/.local/bin` on its PATH is enough), which starts
the server if it is not running and prints one line, `NEXUS CONNECT <port> <key>`: a UDP port and a session key the
window keeps in memory and nowhere else. From then on the window and the server talk over UDP through mosh's
transport (AES-128-OCB, roaming, retransmission by diff); ssh is not used again. Until the window has the server's
first state it says it is connecting and takes no typing; after that it is quiet unless it has heard nothing from the
server for 6 s, when it says how long.

On Windows the window's link runs inside WSL2, not in the window: mosh's transport does not run natively on Windows (its
sender reads `/dev/urandom` for each datagram). The window starts `nexus-link-relay` (built with `nexus-server`; put it
in `~/.local/bin`, as `nexus-server` is) with `wsl.exe` in the default WSL2 distribution, through a plain `sh -c` with
`~/.local/bin` first on its PATH, not a login shell (a profile that prints would come out ahead of the relay's first
frame), and talks to it over the relay's standard input and output: the window's actions
to it, the link's state back (`src/relay/relay_wire.h`). The relay does what the window's link does on macOS and
Linux. With the default server, `localhost`, it runs `nexus-server new` in WSL2 itself, with no ssh; with
`--server <host>` it runs ssh from WSL2. If the relay ends, the window says why (with what
`wsl.exe` or the relay's process wrote that was not the relay's protocol, as text) and starts another after a second, then longer, up to 10 s
(`src/relay/relay_life.h`, modelled in `models/RelayLife.tla`); that is a new link, as a new launch of the window is.
Actions sent to the old one and not yet acknowledged by the server are never sent again (the server might have applied
one whose acknowledgement was lost, and would apply it twice): the window says how many may not have arrived, and puts
a message among them back in its tab, pending, to send again after a look at the conversation. Actions not yet handed
to the old relay go to the next. No action, sign-in steps and secrets included, is handed to a relay before its own
Hello is read and found this build's: a relay that is missing or of another build is shown as the reason the link
failed, and what waited goes, in order, to the next relay that is this build's. The window starts `wsl.exe` from Windows' system directory (System32), and ssh on
macOS and Linux as `/usr/bin/ssh`, never by a name found on PATH; a missing one is an error that names the path. In a
test build only (CMake option `NEXUS_TEST_WSL_RELAY`, refused in a Release build), `NEXUS_WSL_RELAY`, when set
(through `WSLENV`), is the relay's command in WSL2 in place of `nexus-link-relay`: its program, then what goes after
the host, split at spaces (a test's `-- <command>` for the server); a release never reads it.

What syncs, so far: each prompt sent or queued in the window goes to the server once, in order, and the server
runs the configured AI’s driver. Its reply appears in the same tab. Every window connected to the server shows every
tab's transcript and queue. A window that was away for long sees "N earlier entries not shown" in place of what it
missed (the server sends each transcript's newest 16 entries, so that a diff stays small however far behind a window
is). The AI tabs are the server's AIs, sent in its state; a server from before that list sends none, and the
window then shows the AIs of the server's sessions.

`nexus-server` keeps every tab's transcript and queue, and how far it has applied each window's actions, in
`~/.nexus/server/store/`: each action is written and synced there before any window sees it, so a restart, or the server
killed, loses nothing a window was shown. A window that names itself (`nexus-server new --client <id> --next <n>`)
can open a new session after a restart and send its actions again from action n under the same numbers; the server
applies only those it had not, and refuses a session that would skip some. It listens on a Unix socket only its user
can use, `~/.nexus/server/server.sock` (mode 0600, in a directory of mode 0700), logs to `~/.nexus/server/server.log`
when started for you (by `setup`, its login item or `new`; `serve` run by hand logs to stderr) (never a key; every line,
its own and those of the drivers and helpers it starts, begins with the time it was written, UTC to the millisecond:
`2026-12-01T01:00:55.123Z nexus-server: serving on ...`; src/server/log_stamp.h),
and takes UDP on ports 60001 to 60999, one per window. `nexus-server stop` stops it. `nexus-server stop-turn <session|ai>` stops one AI's current turn,
as Command–Escape does, for when no window can send it; the log records every stop with what it stopped. If the
disk fails under the store, the server stops; started again, it opens the store from what is durable.

An AI is reached through a driver, a child process of `nexus-server` per AI that speaks the line protocol
in [docs/driver-protocol.md](driver-protocol.md). Which program drives which AI comes from `~/.nexus/server/drivers`
(an example: [drivers/claude/drivers.example](../drivers/claude/drivers.example)). Adapters for Codex, Antigravity, Grok and Muse, including their account requirements, are documented in the [RPC driver guide](../drivers/rpc/README.md). The server keeps each harness up to date by itself, once a day at a moment no AI on it works, and goes back if an AI stops working on the new version ([keeping each harness up to date](harness-updates.md); `nexus-server harnesses`). The Claude driver,
[drivers/claude](../drivers/claude), runs Claude on the Claude Agent SDK (TypeScript, Node 20.19 or newer; the SDK is a
dependency fetched by npm, never kept in this repository) with permission prompts bypassed, in the AI's directory.
The Claude it runs is the person's own Claude Code, the one `--claude <path>` names in its line (setup writes it, the
same path as `claude` in the server's config, which signs accounts in); a line without `--claude`, from before setup
wrote it, runs the configured `claude`, else the one on the PATH or in `~/.local/bin`, `~/.claude/local`,
`/opt/homebrew/bin`, `/usr/local/bin` or `/usr/bin`. It installs none of its own, and refuses to start with no
Claude named or found, or with a Claude that does not run or is older than 2.1.322, the version its walls and
stream were measured on. Installed for the server, its packages are the production ones without the SDK's optional
per-platform Claude (`npm ci --omit=dev --omit=optional`): 61 MiB on macOS arm64, where with the bundled copy it was
379 MiB (measured 2026-12-01 with `du`).
It runs only on a subscription: it removes every API-key variable from Claude's environment, loads no Claude settings
files unless told to, and refuses any session that would bill an API key or another provider, with a `no-credential`
error saying why and what to do. Paid extra usage an account has turned on is the account owner's choice: the turn
goes on, and the person is told once per driver process ("<account> is now using paid extra usage"). nexus never
buys usage, changes a plan or turns extra usage on. Its login is the account its `--account <name>` names, and
nothing else: the token in `~/.nexus/server/accounts/<name>/oauth-token` reaches Claude on a descriptor, never in an
environment, and Claude keeps its own state in `~/.nexus/server/harness/claude/<name>` as `CLAUDE_CONFIG_DIR`. Any
`CLAUDE_CONFIG_DIR` or `CLAUDE_CODE_OAUTH_TOKEN` the server's environment carries is removed; the Keychain's login and
`~/.claude` are never used. Keeping the token from the AI it runs is best effort, not isolation: its shell runs in the OS
sandbox with the accounts' directory out of reach, its file tools are kept out of it, its network goes through a proxy
that refuses this machine's own addresses, and writing the files on its list of what runs outside the sandbox is
denied to it, by rule (a list, not complete). None of the routes the tests try reads the token; some routes stay open, listed per OS in [docs/secrets.md](secrets.md) ("The token
wall"), among them this machine reached by way of another one. On Linux and WSL2 that sandbox's bubblewrap and socat
are built by nexus (`cmake/sandbox.cmake`), not installed. Without the directory, or with a token file that is missing,
not one line, or readable by anyone but its owner,
the driver refuses to start with a `no-credential` error naming the file. With the server running and the window connected, start the in-app sign-in for the configured account:

```sh
nexus-server config sign-in main
```

Replace `main` with the account linked to the AI. Follow the sign-in in nexus, select the AI’s tab, type
a message and use the send shortcut for your profile. The server reports the result of sign-in to the command.
See [accounts and AIs](accounts.md) for configuration.

If this machine also hosts Nova services, nexus can run its Sprint scheduler, workers and other configured
programs while every client is closed. Check the server's children with `nexus-server services status`.
[Select services and transfer an existing installation](service-migration.md).

Edit `policy/rules/client.star`, `server.star` and their JSON config in your nexus fork. Both hosts run their own
rules. Preview a change with `build/nexus-policy preview`, then use `apply` to pick it up at the next decision
without rebuilding or restarting. The window application defines shortcuts, panels and tab registrations. The server application creates sessions, handles messages and selects accounts after a usage limit. See [wiring plugins in a fork](plugins.md) for the native and Starlark registration APIs.
The driver launcher can load each AI's live nova-config definition, opening prompt and home documents. The Claude driver applies them on fresh and resumed sessions. See [customizing nexus in your fork](policy.md).

Model and effort can be set in the drivers file and
changed between turns. Build and test it:

```sh
cd drivers/claude
npm ci --omit=optional   # the pinned SDK and tools, from package-lock.json, without the SDK's bundled Claude
npm run check     # compile (strict), lint, unit tests
NEXUS_LIVE_ACCOUNT=<name> npm run test:live # opt-in: the real driver on the real SDK and your own claude (NEXUS_LIVE_CLAUDE, else the PATH's), on ~/.nexus/server/accounts/<name>; spends the subscription
```

To try it, set nexus up on this machine with [the setup guide](setup.md): `build/nexus-server setup` from a build
puts the server, the drivers and one AI in place and starts it. A server on another machine is set up there the same
way; then the window's `server <host>` line names it, where `ssh <host>` works without a password prompt and the UDP
ports above are reachable.

Claude and Codex support workspace conversations. Antigravity, Grok and Muse have conversation adapters with their own subscription and vendor requirements. See the [adapter table](../drivers/rpc/README.md).

## What it builds on

- [Prax](https://github.com/pdoane/prax), the UI library, pinned.
- [mosh](https://github.com/mobile-shell/mosh) 1.4.0, the transport between the window and `nexus-server`: its
  network and crypto sources, fetched at the release tag and compiled unmodified (`cmake/mosh.cmake`). mosh is GPL v3
  or later; section 13 of the GPL v3 and of nexus's AGPL v3 allows the two to be combined, each keeping its own
  licence and notices.
- On Linux and WSL2, the Claude driver's sandbox programs, built from their release sources by `cmake/sandbox.cmake`,
  pinned by SHA-256 and compiled unmodified: [bubblewrap](https://github.com/containers/bubblewrap) 0.13.1 (LGPL v2
  or later), [socat](http://www.dest-unreach.org/socat/) 1.8.1.3 (GPL v2), and
  [libcap](https://git.kernel.org/pub/scm/libs/libcap/libcap.git) 2.78 (BSD or GPL v2, linked into bubblewrap). Each
  is a separate program nexus runs, keeping its own licence and notices.
- [nova-tools](https://github.com/mas-bandwidth/nova-tools) and
  [nova-sprint](https://github.com/mas-bandwidth/nova-sprint): nexus calls their command-line tools. It runs
  no AI models itself.

## Build

[The setup guide](setup.md) has the prerequisites for macOS and Linux, each with its install command, and the build:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j "$(sysctl -n hw.ncpu)"     # on Linux: -j "$(nproc)"
build/nexus-server setup                           # the first install on this machine (docs/setup.md)
```

On macOS the build is `build/Nexus.app`, the window and the server (`build/nexus-server` is a link to its program).
On Linux, and inside WSL2 on Windows, the same commands build the server, `build/nexus`, the drivers and their tests.
On a Linux desktop, add `-DNEXUS_WINDOW=ON` for the window too: the same `build/nexus`, a Wayland client over Prax's
Wayland backend with fontconfig's fonts and Vulkan (never X11). Without it Prax's desktop backends are left out, so a
server needs none of their packages ([the setup guide](setup.md#linux) lists them). It builds with clang and lld, which
the configure picks where they are installed. The window and the server use Rust and Cargo (the dependency versions
locked in `policy/native/Cargo.lock`) to embed Starlark, and Go for the Tailscale shim and the helpers.

Tests: `ctest --test-dir build -L unit`, `-L functional`, and `-L model` (needs Java and `TLA2TOOLS_JAR`; see
[models/README.md](../models/README.md)). The link's functional tests run `nexus-server` over `ssh localhost`, which has
to work without a password prompt; configure with `-DNEXUS_E2E_TAILNET=<this machine's tailnet address>` to run the
round trip over the tailnet too.

License: GNU AGPL v3.
