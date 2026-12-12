// Setup (docs/setup.md; docs/builds.md "First install"): the first install of nexus on this machine, from the build
// tree just built, in one command. A person's own AI runs it; the person does only the sign-in, in Nexus's own window.
//
//   nexus server setup [--harness claude|codex|antigravity|grok|muse] [--name NAME] [--account NAME]
//                      [--workspace DIR] [--binary PATH] [--window PATH] [--sandboxed] [--no-login-item]
//                      [--dry-run] [--dir DIR]
//
// The steps, each one done only when it is not done already, so that a second run changes nothing:
//   check      not WSL1 (Windows needs WSL2: refused, exit 3, before anything else, naming `wsl --set-version`); on
//              macOS, the person's own desktop session (`launchctl managername` is Aqua: refused, exit 3, naming
//              both ways on, unless --no-login-item); run
//              from a build tree (its CMakeCache.txt names the checkout); the server directory holds no server
//              that setup did not make (a build placed, a server serving, or a login item for it: refused, exit 3,
//              pointing to `install`); every program it needs is there (else exit 4, each with its install command),
//              the Claude harness one that answers `--version` with Claude Code kMeasuredClaude or newer
//   test       the build's own unit tests (`ctest -L unit`), which must run at least one test and fail none; their
//              count is the build's test evidence (docs/builds.md "What binds tested to the content")
//   stage      the one program, its helpers, the Claude driver (`npm ci`, `npm run build`, production modules only,
//              without the optional per-platform Claude the Agent SDK would bundle: `--omit=optional`)
//              and the formats file, in <dir>/setup-stage, as docs/builds.md "Staging a build of the one program"
//   place      `builds place` with the evidence, the record <dir>/setup written, `builds current`
//   python     the driver launcher's Python environment, <dir>/venv (uv, else python3 3.11 or newer): nexus_policy
//              and nexus_rpc, never outside the server directory; made again when policy/requirements.lock has changed
//              since (its hash in the environment, kVenvLockMarker)
//   config     the drivers file for one AI, the installing harness on the account NAME (default main) in the
//              workspace (default ~/NexusWorkspaces/<harness>; the Claude driver with `--claude` the person's own
//              claude), and the server config's `claude` program, the same path; a file already there is left as it
//              is and said. --name: the name the installing AI goes by, which its tab shows (primary-name); none,
//              the tab shows its harness's product (Claude, ChatGPT, Gemini, Grok, Muse). The installing AI is admin
//              (`primary-admin`: no sandbox, docs/setup.md "Admin or sandboxed"); --sandboxed: it is sandboxed and
//              limited to its workspace, as every AI added later is
//   links      ~/.local/bin/nexus-server and ~/.local/bin/nexus-receive (default directory only); inside WSL also
//              ~/.local/bin/nexus-link-relay, which the Windows window runs through wsl.exe
//   login item the launch agent (macOS, and the window's own at login) or the systemd user unit (Linux), written
//              under HOME and registered with the service manager, the server's first, so that a window's
//              that does not load still leaves the server running; --no-login-item writes it and registers nothing,
//              and starts the server from this session instead (it does not come back after a restart). Inside
//              WSL with no systemd the server has no login item: it is started from this session, and the
//              window's relay starts it after a restart. A Linux build with the window gets the window's unit too,
//              nexus-window.service, which starts it hidden in each graphical session, and now when one is up
//   browser    Linux with the window: a desktop with no default web browser (xdg-mime) is said, as the sign-in
//              page opens in one on this machine
//   hotkey     Linux with the window: the desktop's own shortcut for Alt-backtick, which runs `nexus --toggle`
//              (GNOME: bound here through gsettings; KDE Plasma: through kglobalaccel, kdeHotkey below, with the
//              one command that undoes it printed; any other desktop: the line to bind is printed)
//   window     inside WSL only: the Windows window (--window, the build's nexus.exe) in the person's Run key
//              (HKCU), so that it starts hidden at login, and started now once the server serves
//   confirm    the server answers SERVING on the placed build
//   next       what the person does next: the sign-in in Nexus's window, and nothing else
// --dry-run says each step it would take and changes nothing. No step needs root; none touches another server
// directory than DIR.

#pragma once

#include "server/drain.h"

#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace nexus::server::setup {

constexpr int kExitOk = 0;        // set up (or already set up: nothing changed), and serving
constexpr int kExitFailed = 1;    // a step failed: the line says which, and why
constexpr int kExitUsage = 2;     // the command line does not read
constexpr int kExitRefused = 3;   // not a build tree, a server setup did not make is already here, or WSL1
constexpr int kExitMissing = 4;   // a program setup needs is missing: each is named with its install command

// What setup is run in.
struct Context {
    std::string serverDir;   // --dir, else $HOME/.nexus/server
    std::string home;        // $HOME
    std::string self;        // this program's resolved path (a build tree's Nexus.app/Contents/MacOS/Nexus or nexus)
    std::string path;        // $PATH: what the login item's server runs with, so it finds node and the harness
    bool macos = false;      // the launch agent and Nexus.app; else the systemd user unit and bin/nexus
    bool window = false;     // Linux: this build has the window (launch_mode.h programHasWindow); macOS always has
    std::string hostName;    // for the next step on Linux (the Mac's window names this machine)
    std::string desktop;     // Linux: $XDG_CURRENT_DESKTOP ("ubuntu:GNOME", "sway", "KDE", "Hyprland"), which names the
                             // hotkey's step; empty (over ssh, say): GNOME when its settings answer, else the general line
    bool wsl = false;        // Linux inside WSL on Windows: the window is the Windows build's nexus.exe (--window)
    bool wsl1 = false;       // inside WSL1 (wsl_version.h): refused before any step, with the fix named
    std::string distro;      // WSL_DISTRO_NAME, for that refusal's fix
    bool systemd = true;     // a systemd user manager runs (WSL2 without systemd has none)
    unsigned cores = 4;      // ctest's -j
};

struct Options {
    std::string harness = "claude";
    std::string name;        // --name: the name the installing AI goes by, on its tab; empty: its harness's product
    std::string account = "main";
    std::string workspace;   // empty: ~/NexusWorkspaces/<harness>
    std::string binary;      // the harness program for codex, antigravity, grok, muse (empty: found on the PATH); mock: none
    std::string window;      // WSL: the Windows build's nexus.exe, a Windows path (C:\...) or one under /mnt
    bool sandboxed = false;  // --sandboxed: the installing AI is sandboxed; else admin (the drivers file's primary-admin)
    bool loginItem = true;   // false: --no-login-item
    bool dryRun = false;
    bool autoSignIn = false; // --auto-sign-in, mock only: its sign-in completes with no click (unattended runs)
};

struct Run {
    int code = -1;           // the exit status, or -1 when it did not run or ended on a signal
    std::string out;         // standard output and error together, when captured
};

// What setup does to the world outside its own files, a seam the functional test fills: the programs it runs and
// finds, the service manager, and the server's control socket.
struct Ports {
    // Runs argv (argv[0] a program name or path) in `cwd`. `capture`: its output comes back in Run::out; else it goes
    // to this process's standard error as it runs.
    std::function<Run(const std::vector<std::string>& argv, const std::string& cwd, bool capture)> run;
    // The absolute path of `program` on Context::path, or "".
    std::function<std::string(const std::string& program)> which;
    // The file the login item `name` (a launchd label or a systemd unit) is loaded from, or "" when the service manager
    // does not know it. One loaded from another file is another server's: setup never registers or starts it.
    std::function<std::string(const std::string& name)> loadedFrom;
    // Registers the login item in `file` as `name` with the service manager and starts it. False with why.
    std::function<bool(const std::string& file, const std::string& name, std::string* why)> registerItem;
    // Starts the registered login item `name` (it is loaded and not running). False with why.
    std::function<bool(const std::string& name, std::string* why)> startItem;
    // --no-login-item: starts `<dir>/current/bin/nexus-server supervise --start --dir <dir>` from this session,
    // detached. False with why.
    std::function<bool(std::string* why)> startHere;
    // The server's `status` on DIR's control socket.
    std::function<ServerSeen()> status;
    std::function<std::uint64_t()> nowMs;
    std::function<void(std::uint64_t)> sleepMs;
    std::uint64_t confirmMs = 60'000;   // how long the confirm waits for SERVING
};

struct Result {
    int exit = kExitOk;
    std::vector<std::string> out;   // what was done (or would be, with --dry-run), then the next step
    std::vector<std::string> err;   // why it stopped
};

// The record setup writes once a build is placed: <dir>/setup.
struct Record {
    std::string build, harness, account, workspace;
};
std::string recordText(const Record& r);
bool readRecord(const std::string& text, Record* out);

// The Linux window's login item: a systemd user unit, part of the graphical session, which starts `program` (the
// placed build's bin/nexus) hidden. It starts only where a Wayland display is in the user manager's environment, so on
// a machine nobody is logged in to it waits for the next login rather than fail.
std::string windowUnit(const std::string& program, const std::string& home, const std::string& path);
inline constexpr const char* kWindowUnitName = "nexus-window.service";

// KDE Plasma's part of the `hotkey` step. KWin holds Alt-` (and Alt-~, its reverse) for "Walk Through Windows of
// Current Application", and its shortcut service, kglobalaccel, lives in KWin on the session bus, where `busctl
// --user` reaches it. Setup takes Alt-` and Alt-~ from that pair (their other keys, Meta-` and Meta-~ by default,
// stay), writes ~/.local/share/applications/nexus-toggle.desktop running `toggle`, and binds Alt-` to it as KDE's own
// custom shortcuts are bound (System Settings, Keyboard, Shortcuts shows it as Nexus). kglobalaccel takes each change
// at once and keeps it in ~/.config/kglobalshortcutsrc; nothing else is touched. `busctl` is its path; `home` is HOME.
struct KdeHotkey {
    bool reached = false;            // kglobalaccel answered; else nothing was changed and the line to bind is printed
    std::vector<std::string> did;    // what changed, in order
    std::string undo;                // the one command that puts back what changed; "" when nothing did
    std::string fail;                // a change kglobalaccel refused, or the file not written: what was left undone
};
inline constexpr const char* kKdeDesktopFile = "nexus-toggle.desktop";
KdeHotkey kdeHotkey(const std::string& busctl, const std::string& home, const std::string& toggle,
                    const std::function<Run(const std::vector<std::string>& argv)>& run);
// The desktop entry kglobalaccel launches on Alt-`: hidden from menus, with no launch feedback, running `toggle` (its
// Exec, quoted as the Desktop Entry Specification says).
std::string kdeDesktopEntry(const std::string& toggle);

// The drivers file for one AI: the installing harness as the primary conversation (server/driver_table.h).
struct DriverPaths {
    std::string python;      // <dir>/venv/bin/python
    std::string node;        // claude: the node program
    std::string claudeMain;  // claude: <dir>/current/drivers/claude/dist/src/main.js
    std::string binary;      // the harness's program: claude's the Claude Code the driver runs (its --claude)
};
std::string driversText(const Options& o, const std::string& workspace, const DriverPaths& p);

// The harnesses whose vendor program nexus fetches for itself when --binary names none (drivers/rpc/nexus_rpc/
// harness_fetch.py): Grok, Antigravity and Muse, each the vendor's build for this machine's platform, verified, kept in
// the server directory's harness-binaries. Claude Code and Codex are the person's own installs.
bool fetchesHarness(const std::string& harness);
// The command that fetches it, run with the drivers' Python: its path is the last line it prints.
std::vector<std::string> fetchCommand(const std::string& python, const std::string& harness, const std::string& dir);

// The steps that make the drivers' Python environment `venv` (its interpreter `venvPython`) from the checkout `source`,
// with uv when `uv` names it, else `python3`'s venv and pip; `haveVenv` when the interpreter is there already. What comes
// from the network is source/policy/requirements.lock alone, each wheel by its sha256; nexus's own packages are then
// built with the setuptools it put there, with no build isolation and no dependency fetched (audit r2, supply). uv
// steps copy (--link-mode copy) and use no cache that outlives the step (--no-cache). The last two steps are the
// checks (venvRecordScript, venvCheckScript).
std::vector<std::vector<std::string>> pythonSteps(const std::string& uv, const std::string& python3,
                                                  const std::string& venv, const std::string& venvPython,
                                                  bool haveVenv, const std::string& source);

// The modules nexus runs from the drivers' Python (drivers files, setup, docs), and what they import first.
inline constexpr const char* kVenvModules[] = {
    "nexus_policy", "ai_identity", "nova_steer", "starlark", "nexus_rpc", "nexus_rpc.driver", "nexus_rpc.enroll",
    "nexus_rpc.usage", "nexus_rpc.harness_fetch", "nexus_rpc.refresh_catalog", "nexus_rpc.broker_tools"};
// The last two python steps, run with the new venv's Python before the marker is written and before rewriteVenvPaths
// edits the scripts' #! lines. First venvRecordScript with -I -S (no site, so not even a .pth of the venv runs): every
// installed file in the venv's site-packages with a hash in its distribution's RECORD matches it (a file changed in a
// cache it was linked from is caught). Every other file there is refused, but a distribution's RECORD and the pycs
// Python writes for checked sources, which are removed (see venvRecordScript). Only then venvCheckScript with -I:
// every module in kVenvModules imports and lives inside the venv (an install sent elsewhere, by a pip.conf `target=`
// or anything else, is caught).
std::string venvRecordScript();
std::string venvCheckScript();

// The file in the drivers' Python environment that names the lock it was made from: the sha256 of
// source/policy/requirements.lock, written once every python step has passed. Setup makes the environment again when
// the checkout's lock hashes otherwise (a version or hash bumped), so a changed lock is never left uninstalled.
inline constexpr const char* kVenvLockMarker = "nexus-lock.sha256";
// Setup never installs into a venv already there (pip and uv keep an installed package of the pinned version without
// checking its hash): it removes the old one's marker, makes a fresh one at <venv>.new, marks it once every step has
// passed, mends the paths it names (rewriteVenvPaths), and puts it in place with replaceDir.
inline constexpr const char* kVenvFreshSuffix = ".new";
inline constexpr const char* kVenvOldSuffix = ".old";
// Each venv step passes --prompt venv, so its activate scripts' prompt is "venv", never "venv.new".
// A venv names its own path where it was made: the #! line of each console script (pip, starlark-python), the
// activate scripts, and pyvenv.cfg's `command`. Before the swap these are rewritten from `fresh` to `live` (text files
// in fresh/bin, not symlinks or binaries, and pyvenv.cfg), so the venv in place names no venv.new. The .pyc files
// keep the old path in their code objects, which Python replaces with the real source path when it loads one.
// False with why when a file cannot be written.
bool rewriteVenvPaths(const std::string& fresh, const std::string& live, std::string* why);
// Puts the directory `fresh` in place of `live`: in one step where the system can swap two paths (the old one is
// then removed), else `live` aside as `live`.old, `fresh` in, `live`.old removed, and the old one put back if
// `fresh` cannot go in. A `live` not there is a plain rename. False with why; `fresh` is then left for the caller.
// `exchange` false skips the one-step swap (the test of the other way).
bool replaceDir(const std::string& fresh, const std::string& live, std::string* why, bool exchange = true);
// The sha256 (hex) of source/policy/requirements.lock; empty when it cannot be read.
std::string lockHash(const std::string& source);
// True when the environment `venv` was made from the lock hashing `hash`: its marker names it. False for an empty hash.
bool venvMatchesLock(const std::string& venv, const std::string& hash);

// What the primary conversation's tab is called, as setup prints it: "tab: Rowan" for --name Rowan, else "tab: Claude
// (no name given)", the harness's product (docs/accounts.md, "An AI's name").
std::string tabLine(const Options& o);

// The Claude Code version the Claude driver's walls and stream were measured on (drivers/claude/src/claude.ts
// kMeasuredClaude, the pinned Agent SDK's claudeCodeVersion): the driver refuses an older one, and so does setup.
constexpr const char* kMeasuredClaude = "2.1.322";

// What `<claude> --version` ran as (`r`) says of the Claude at `path`: "" when it is kMeasuredClaude or newer, with
// the version in *version; else the one line that says what is wrong and the fix.
std::string claudeRefusal(const Run& r, const std::string& path, std::string* version);

// `ctest` output: the number of tests that ran when all passed, else 0 with why.
std::size_t testsPassed(const std::string& ctestOutput, std::string* why);
// ctest's -j: the cores this process may run on (`allowed`, Linux's affinity mask; 0 where there is none, as on macOS),
// never more than are online. A container, a CI runner's cpuset or `taskset` gives fewer than are online, and a run
// as wide as the machine there times out the window's unit tests (the cold run of 2026-12-04: -j 64 on 12 cores).
unsigned testJobs(long online, long allowed);

// The calls that finish a file setup writes, a seam the unit test fails (setup_unit_write).
struct FinishCalls {
    int (*fchmod)(int fd, mode_t mode) = ::fchmod;
    int (*fsync)(int fd) = ::fsync;
};
// Writes `text` to `path` through a file beside it (`path`.setup-tmp) renamed over it, with `mode`. False with why;
// then the file beside it is closed and gone.
bool writeFile(const std::string& path, const std::string& text, mode_t mode, std::string* why,
               const FinishCalls& calls = {});

// The build tree and the checkout of a build tree's program (`self`): false with why when it is not one.
bool buildTreeOf(const std::string& self, bool macos, std::string* build, std::string* source, std::string* why);

// The confirm: waits up to ports.confirmMs for the server to serve, not draining (as handover's and install's
// confirms ask). True when it does; `*last` is the status it last read.
bool confirmServing(Ports& ports, ServerSeen* last);

// Setup with these ports.
int run(const Context& ctx, const Options& options, Ports& ports, Result& r);

// The real ports for `ctx`.
Ports realPorts(const Context& ctx);

// `nexus server setup ...` (the words after `setup`), and its help.
int command(const Context& ctx, const std::vector<std::string>& args, Result& r);
std::string help();

} // namespace nexus::server::setup
