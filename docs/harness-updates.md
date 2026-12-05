# Keeping each harness up to date

nexus keeps each command-line harness its AIs use (Claude Code, Codex, Grok, Antigravity, Muse) on a current version by
itself, so a person never has to know that an AI needs a newer harness. It is on by default; nothing is set up.
`nexus-server harnesses` shows each harness, its version, when it was last checked and what the last update did.

The owner, 2026-12-01: "OK I think i would like nexus to do the claude update (and equivalent updates for command line
harnesses automatically)."

## Checking from a conversation

Type `/update` in the conversation whose harness you want to check. Nexus answers in that conversation, even during a
turn. It asks the binary updater to check now and refreshes the model picker. Binary pins still apply. Grok and
Antigravity need a signed-in account to list models. Their binary updaters check by running the update at a safe
moment. Muse reports its installed version and needs a manual install. A release found by a check follows the same
idle-time install and rollback rules as a scheduled update.

Antigravity reuses a successful model-effort discovery for the same account for 24 hours. A newly opened session
that advertises a changed model list or changed effort levels for its current model refreshes sooner. An explicit
`/update` requests fresh discovery even within that interval.

## What it does

- **A check at most once a day.** For each harness an AI uses, the server reads the version installed (its program's
  `--version`, which asks no vendor) and, once a day, asks the vendor for the newest version (one small request). It
  asks once more, before the day is out, when an AI's start is refused for a version too old (the Claude driver's
  floor), but only once for each version installed. A check asks nothing else of the vendor and installs nothing.
- **An install only at a safe moment.** A newer version is installed only when no AI on that harness has a turn open or
  background work running. While the install runs, every start of that harness's driver runs the version that was
  installed before (the drivers line's program is pinned to its real file), never the version being tried. A harness
  whose drivers line does not name its program cannot be held that way, and its update waits (the server log says so
  once). The Claude driver's line names it from PR #596 on; a drivers file written before that has Claude lines that
  name none, and they are held all the same: while a Claude update runs, each start of such a line is given
  `--claude <the real file>` by the server (`Drivers::resolve`), as setup writes it now, so no install needs a hand edit
  of its drivers file for Claude to update itself. Claude lines that name different claudes from each other, and
  any other harness's line that names no program, still wait.
- **The AIs checked before and after.** Before the install and after it, the server runs every AI's no-provider check
  on that harness (each driver's `--check` with its tools step, the install canary of PR #588). An AI that was ready
  before and is not after sends the harness back to the version before, at once: its links flipped back, or the copy
  nexus kept put back. That version is refused and never installed again. A harness whose updater can only install its
  newest is held on the version it went back to until that version changes by other hands.
- **A ceiling.** Nothing newer than a version a driver declares it works with is installed (none is declared today).
- **A stop in the middle.** The server keeps its book (`harness-updates` in its directory). Read back in the middle of an
  update (a stop, a crash), the next safe moment sends the harness back to the version before: the version tried was
  never judged.
- **What it says.** One server log line per check and per update (the harness, from and to, and why). Nothing appears in
  the window: a failure of an AI's session is never a transcript item (AGENTS.md), and an update that went back left
  the AI as it was. `nexus-server harnesses` shows the same.

Copies nexus keeps to go back to are in `harness-keep/<harness>/<version>` in the server's directory, the one before the
current version only (a clone on APFS, so it costs no space until the vendor's updater rewrites the file).

## Turning it off, and pins

The server policy's `harness_updates` (`policy/rules/config.json`, docs/policy.md) has `every_seconds` (86400, a day;
`0` turns the daily check off, and a start refused as too old still checks once) and `pins`, harness to version, as
`{"claude": "2.1.333"}`: a pinned harness is never updated. A policy that fails checks and installs nothing until it
answers.

## How each harness updates

Each was read from the installed program's own help and strings, its README or changelog, and its files on disk,
without running anything that contacts a vendor. No updater has been run by nexus's tests or by hand.

| Harness | Install it reads | Update command | Checks without installing | Goes back by | Not determined |
|---|---|---|---|---|---|
| Claude Code (`claude`) | native: `~/.local/bin/claude` links to `~/.local/share/claude/versions/<version>`, earlier versions kept | `claude install <version>` (a named version; `claude update` installs the newest) | yes: the release server's `latest` (`https://downloads.claude.ai/claude-code-releases/latest`, the text `claude update` reads) | the link flipped back | whether `latest` is the channel `claude update` follows for every install (`stable` is the other) |
| Codex (`codex`) | standalone: `~/.local/bin/codex` through `~/.codex/packages/standalone/current`, which links to `releases/<version>-<target>` | `codex update` (the newest; it runs the vendor's install script) | yes: the tag of the latest GitHub release (`api.github.com/repos/openai/codex/releases/latest`, which Codex's own update notice reads) | the `current` link flipped back, the release directory put back from the copy kept if the updater removed it | whether the install script keeps earlier releases; a named version |
| Grok (`grok`) | `~/.grok/bin/grok` links to `~/.grok/downloads/grok-<version>-<target>`, earlier ones kept | `grok update` (the newest, its README) | no: its updater is its check, run only at a safe moment | the link flipped back | its own `update --check` and `--version` (in its strings, not in its help: not used); it also checks on launch (`[cli] auto_update`) |
| Antigravity (`agy`) | one file, replaced in place | `agy update` (its changelog) | no | the copy nexus kept put back over the file | a check or a named version; its own background updater (it can change the version between nexus's checks) |
| Muse (`muse`) | one file | none known | no | none | any update mechanism: it reports its version; update it the way it was installed |

A harness updated by hand, or by its own updater, is seen at the next check (`nexus-server harnesses`).

## The model

`models/HarnessUpdate.tla` holds the rules: an update never begins with a turn open (`NeverCut`), a version that stops
an AI that was ready is never left installed (`NoBreakerKept`), no turn runs on a version under trial (`TurnsOnGood`), a
refused version is never installed again (`BrokenOnce`), no check runs before it is due (`NotEarly`), nothing past a
ceiling is installed (`UnderCeiling`), and a pinned harness is never updated (`PinHolds`); each has a reversed witness
in `models/witnesses/WHarnessUpdate*.cfg`. `tests/server/harness_update_walk.cpp` walks the real code and
`HarnessUpdateTrace.tla` checks every walk is a behaviour of the spec, with four planted bugs rejected (an update during
a turn, a broken version kept, a start on the version under trial, checks far more often than the interval).
