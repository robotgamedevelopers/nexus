# Security: the OS session, provider accounts and the server link

## Access to the desktop client

The signed-in operating-system session is sufficient to use nexus. The desktop client does not add a Touch ID,
password or Windows Hello check. Command-backtick reveals the overlay directly, and `--windowed` opens directly.
Launching the overlay still shows nothing and takes no focus until its hotkey is pressed.

This is the owner’s 2026-11-26 decision, replacing the earlier mandatory per-client unlock. A live desktop client
creates no client lock, authenticator, idle-lock timer or session-lock watcher. Sleep, hiding the overlay and idle
time do not introduce a separate nexus authentication step. The operating system controls access to its desktop
session; anyone who can use that session can use nexus.

## Provider accounts

Provider sign-in remains separate. nexus reuses a saved login and renews it where the provider supports renewal.
An account that needs sign-in still uses the in-app account card and the provider’s browser flow. See
[accounts](accounts.md) and [secrets](secrets.md) for account selection, cancellation and credential handling.
Removing the client unlock does not sign an account out or delete its saved login.

## The server link

With the default local server, the desktop window runs the bootstrap on the same machine. On Windows that local server runs in WSL2. When the server is on another machine, SSH authenticates the remote host and login using the person’s SSH configuration. The bootstrap
hands back a UDP port and session key; mosh then carries the link encrypted and authenticated with that key
(AES-128-OCB). The session's UDP port is bound on the one address the window sends to (the server's address ssh
resolves for it, which the bootstrap states as `NEXUS_UDP_ADDRESS`), not on every interface; an address that is not
the server's own, behind a NAT, falls back to every interface. The server authenticates the machine and account that can connect over SSH. It does not depend on a
client-side unlock claim. Provider credentials and SSH authentication are unchanged by the client access decision.

## Links the window opens

The window hands a link to the system only when it is an `http://` or `https://` address (`webLink` in
`src/url_opener.h`), whether it comes from chat, sign-in or a dashboard; any other scheme is dropped. A dashboard
page opens a link only on the person's own click: a click a script makes opens nothing. The dashboard page starts at
an address checked as a dashboard tab's is (`sync::boardAddress`).

## Retained lock fixtures

`--screenshot` draws a state file or the demo, never the live window. `--locked` additionally draws the historical
lock-screen fixture and is accepted only with `--screenshot`.

The isolated lock component (`src/client_lock.h`, `src/window_lock.h`), its platform adapters and its model
(`models/ClientLock.tla`) remain covered by their unit tests and implementation traces. Those tests describe the
retained component, not a lock enforced by the live desktop client. Release builds still reject the test-only
stand-in authenticator (`nexus_no_test_authenticator`), and `nexus-server builds place` refuses a tree whose program
(`Nexus.app/Contents/MacOS/Nexus`, `bin/nexus`, `bin/nexus-server`) holds its words, naming `stand-in-authenticator` (the
words are one list, `cmake/stand_in_markers.cmake`, shared by both checks).

## GitHub and ssh for an AI

An AI commits in its own home itself. Its `git pull`, `git fetch` and `git push` to any GitHub repository go
through its driver (`drivers/rpc/nexus_rpc/git_grant.py`): Git's ext transport takes the AI's GitHub URLs to two
sockets the driver serves, and the driver runs ssh to github.com for each connection, outside the sandbox. Every
driver also serves a walled AI `nexus_github` (the GitHub CLI) and `nexus_ssh` (a command on a fleet machine in the
registry, never this one, or a copy between one and the AI's work directory or its own tmp (its TMPDIR), landing at the path given; a copy_to makes a missing remote folder) as tools, from one implementation
(`broker_tools.py`, its tools defined in `tools.json`, as every nexus tool is): the Codex, Antigravity, Grok and Muse drivers in
process, and the Claude driver by running `broker_tools.py mcp-call` once per call from the build's RPC runtime beside
it (`drivers/rpc/bin/python`, `drivers/claude/src/broker.ts`). GitHub logins, ssh identities, and per-AI service credentials (`nexus_bsky`, `nexus_mail`, `nexus_discord`) come from
`nexus-config/credentials.json` ([docs/policy.md](policy.md#credentials), resolving strictly per-AI credentials for
social/mail tools and never falling back to a default for them); the AI never reads a key or token. The server
(`wallFloor`) drops `~/.ssh` from every walled AI's sandbox, the project shell's `ssh`, `scp` and `sftp` are stand-ins
(`ssh_stand_ins`) naming `nexus_ssh` without touching `~/.ssh`, Codex's `GitGrant` sockets sit under `~/.nexus/git`
(`codex_socket_root`) outside `/private/var/tmp`, and `gh` runs only an
allowlist of commands, subcommands and API endpoints and methods (the work of pull requests, issues, reviews, runs and
releases; never a credential, key, hook, collaborator, secret or setting) and reads no local file but a release's
files from the AI's home (an `@` argument is a file to gh, so it is refused, except exactly `@me` as the value of
`--author` or `--assignee`, gh's name for the login). Each call is one `nexus broker:` line in the server
log.

A `nexus_ssh` run is a job on the machine (`models/SshJob.tla`): the command runs there detached from the ssh
connection, in a session of its own under `nohup`, and writes its output and then its exit code into
`~/.nexus-jobs/<job>/` in the remote login's home. The call waits up to its `timeoutSeconds` (default 150, of any length: the AI's own lever, `timeoutArg` in `tools.json`, with no ceiling)
and returns the exit code and output when the command finishes in time, or a job ID if it is still running. Use `wait` with that ID to wait again and collect its exit status. The remote job reader takes the last 128 KiB of output. A result past 64 KiB is shown as its head and the path of a file in your work dir holding all of it (docs/policy.md, "A tool answer too large for one turn"). For a long listing, narrow the command on the remote host or write its result to a file you can retrieve with `copy_from`. Nothing that ends a call (its own seconds, the harness's deadline, a dropped connection, the driver
stopping) ends the command. A job is removed a day after its exit code was returned, when the next run starts on that
machine; one whose exit was never returned stays.

An AI's own ssh alias (`github_ssh_alias` in its registry row) replaces the person's login for that AI; moving
every AI to a fleet login with fewer permissions is on the roadmap (`ai-github-own-login` in `docs/roadmap.sexp`).

github.com is not the only git host an AI's home may be on. The hosts git reaches through the driver are a closed
list: github.com, and the hosts the person names under `git_hosts` with each one's ssh user, port and the name its key
is pinned under (`docs/policy.md`, "Git hosts"). The launcher reads the host from the AI's own registry row, never from
the walled side, and a host that is not on the list gets no grant. Toward a second host there is no person's login to
fall back on: the driver runs ssh on the AI's own alias for that host (`git_hosts.<host>.aliases.<ai>`), whose key is
that AI's alone, and an AI with no alias of its own has no git there. The driver pins the host's key by name
(`-oHostKeyAlias`, `StrictHostKeyChecking=yes`), and the AI still reads neither key nor token. Repositories beyond
the home are granted per AI by name (`git_hosts.<host>.repos.<ai>`: `"owner/name"` or `"owner/*"`), on the same alias:
the driver decides each connection's repository against the list before any ssh, matching exactly (an owner's `*`
never reaches another owner, a look-alike or another case), and a list that does not read refuses the whole of
`git_hosts`; nothing falls back to a broader route (`models/GitRoutes.tla`, bound by its trace walk).

A deploy login is the one other place `nexus_ssh` reaches: `action login` sends one command line to a forced-command
account (a gate on the far side runs only its own verbs, as `web-deploy` and `vg-deploy` do), on the AI's own key
(`docs/policy.md`, "Deploy logins"). That an AI gets no shell there rests on that forced command, on the far side: the list
must name only logins whose every key line forces a gate. The list is the person's, under `ssh_logins` in the server profile's
`config.json`, and names AIs, never keys: the launcher gives a driver only the routes of the AI the server started it
for, each with that AI's key path derived from its name (`~/.ssh/nexus-git-mas/<ai>` under the server login's home),
and the driver derives it again and refuses a route that differs. ssh runs with no configuration file
(`-F /dev/null`), that key alone, no agent, proxy, shared connection, forwarding or sent environment, the host's key
pinned by name; the key must be there (ssh would otherwise try the person's default keys). The line is plain words,
none a short option or an absolute path, with no newline, control character, quote or shell syntax, and is sent as written: no job script.
Its standard input, when the AI names a file (512 MiB at most), is what the descriptor that was checked held, piped,
never the path opened again, and
every broker call's own folder is under the server login's `~/.nexus/server/broker-tmp`, never where the AI writes, so
nothing scp sends can be swapped for a link. root, nova and the server's own login are never a deploy login.

### An AI and its sub-agents

A sub-agent acts as its AI, as in v1.0.80, where both share one connection to the nexus tools. It sends bus messages and
mail and sets the AI's presence as the AI does, and to everybody else each is the AI's own act: a message or a presence
does not say that a sub-agent sent it. It uses `nexus_ssh`, and `nexus_github` with the writes every AI has: the
broker starts those programs with their credentials, in the broker's own wall. A call's audit record marks a sub-agent's
(`is_child`).

The admin AI's sub-agent is trusted as the admin is. `nexus_secrets` exec, the admin's alone among the AIs, starts a
program outside the wall, as the server's login and with the secrets the call names (never an account's sign-in), for the
admin's sub-agent too; so what that login can reach, it can reach. The policy also lets the admin and its sub-agents manage seats, and every AI and
its sub-agents ask the person for a value of the AI's vault; this build does not serve either yet.

The limits that follow are those of single tools, and no wall around the admin's sub-agent. nexus does not give a
sub-agent `nexus_child_batch`, as in v1, nor `nexus_game_call`, and starts no fleet play for one, nor any helper handed a
secret by name.

A nova helper that needs a password of the server's (nova-sprint, nova-config, and the fleet's plays) is the server's own
run, for whichever AI asks, as in v1: outside the AI's wall, as the server's login, in a directory no AI writes, so that the
password never enters a wall. Every AI reads the fleet's registry and acts in the sprint under its own name; a change to
the registry, or a play, needs the admin mark or the server's grant of it. For every AI
but the admin, a file `nova-sprint` is told to read or write must lie, links followed, in the AI's own directory, and a
repository is named, never given as a directory. The admin's other
helpers run outside the wall too; every other AI's, and the admin's sub-agents', are walled. A play reaches the login's ssh
agent. And
where the server's policy leaves the other AIs no login on a machine, `nexus_ssh` gives the admin's sub-agents none.

### The push guard

The push guard is a set of git hooks (`push-guard.yml` installs them, `tools/toolkit/assets/fleet`): its `pre-push`
refuses a push that sends a commit an AI made under a guarded person's address, and each other hook runs the
repository's own hook of that name. Nexus gives it to every AI by construction, whatever the harness: it is installed
in one place, `~/.nexus/server/push-guard` (a directory of the server's user that no one else can change, or a link to
one, holding `git-hooks/`), and the launcher every AI's driver line runs through (`nexus_policy ai-driver`) adds
`core.hooksPath` naming its `git-hooks` to the driver's environment, after the git settings already there
(`GIT_CONFIG_COUNT` and its pairs). The Claude driver passes it to Claude's commands; the Codex, Antigravity, Grok and
Muse drivers give it to the AI's walled shell and to Codex's shell after the GitHub grant's own settings, with the
guard's directory (its hooks and the programs and rules they run) readable in the wall, Claude's limited wall as the
others (`wall.ts` `pushGuardOf`). The admin's git has it too: the Claude and RPC drivers' commands inherit the driver's
environment, and the Codex driver names the launcher's git settings again for Codex's shell, which drops
`GIT_CONFIG_KEY_0` by default. Every harness's way is one row of `tests/driver/push_guard_cases.json`, and each driver's
test fails when a harness has none. With nothing installed there,
the AI starts as before and the server log says, once at the server's start, that no push guard is installed and where
it goes; a guard another user owns or could change refuses the start. Placing it is an operator step: neither
`nexus-server install` nor `tools/nexus-deploy-main` creates `~/.nexus/server/push-guard`, and the fleet's `push-guard`
play writes the hooks for each seat login's own git (`~/.config/nova-fleet`, `core.hooksPath`), not this directory.

The guard refuses a commit after it is made; an AI's own identity keeps one from being made under a person's address
at all. The launcher gives every AI's driver the AI's own `GIT_AUTHOR_*` and `GIT_COMMITTER_*`, which beat the login's
`~/.gitconfig`, and refuses an AI's start when that address is a `person` line of the guard's rules, another AI's, or
malformed (`docs/accounts.md`, "An AI's git identity").

### No keychain for an AI's git

No git an AI runs asks a credential helper the person's config names, or prompts. On a Mac the person's global config
names `credential.helper=osxkeychain`, so a push or private fetch an AI's git made over https put a keychain dialog on
the person's screen (2026-12-17: three to five in ten minutes, from a push and a `git submodule update`); rules in
briefs did not stop it. Every AI's environment, of every harness, walled or admin, carries an empty `credential.helper`
as a `GIT_CONFIG_COUNT` pair after the git settings already there (never in place of them), which resets the list of
helpers every config file built (system, global, local, the URL-specific ones too), and `GIT_TERMINAL_PROMPT=0`,
`GIT_ASKPASS=/usr/bin/false` and `SSH_ASKPASS=/usr/bin/false`. git that needs a credential then fails at once, with
"terminal prompts disabled"; an anonymous clone works, and ssh remotes are unaffected. A pair from the environment is
read before any `-c`, so a deliberate `git -c credential.helper=...` (nova-secrets exec's clone recipe) still works.

The launcher adds it to every driver's environment (`nexus_policy no_keychain`: ai-driver, primary-driver, driver), and
each driver adds it again to what it builds, once however many layers apply it: the Claude driver to Claude's
environment (`env.ts` `noKeychainGitEnv`, in `main.ts` for walled and admin alike), the RPC driver to each harness's
process (`account_runtime.process_env`), the project shell (`project_tools.guarded`, and the admin's shell) and Codex's
shell, whose policy names every pair again since it drops `GIT_CONFIG_KEY_n` (`git_grant.no_keychain_env`). Every
harness is a row of `tests/driver/no_keychain_cases.json`, which the launcher's, the RPC driver's and the Claude
driver's tests answer; `tests/driver/no_keychain_check.py`, run by hand, proves it on a real git against local servers.

## v2: what a walled AI's wall does not keep

nexus v2 puts one wall round an AI's whole harness (`sandbox-exec` on macOS, Landlock and seccomp on Linux). Codex's own
sandbox, which would be a second one round each command, is off: macOS refuses a sandbox inside a sandbox. Known limits:

- **A walled Antigravity AI reaches this machine's own loopback ports on macOS**, as in v1: its language server listens on one
  and it connects to it. While the person signs a Claude account in, that sign-in's address is for a moment an argument of
  a program of this login, which any process of the login can read. So such an AI could spoil that one sign-in; it gets no
  login by it, and the person signs in again.
- **An AI's shell can read its own harness login.** Codex, Grok, Antigravity and Muse keep theirs in a file in the AI's own
  account home, which the harness must read, and the AI's commands run inside the same wall. v1 ran each Codex command
  in Codex's own sandbox, which hid that file from it. No other AI's login can be read. Claude's token is handed over on
  a descriptor, not as a file.
- **What git runs is kept from a limited AI in one place only: the repository at the top of its work directory, on macOS.**
  There it cannot write `.git/hooks`, `.git/config` or `.git/commondir`, nor a `.git` that is a file, nor move `.git`
  away. Its own commits, branches and tags work. Not covered: a repository the AI makes there itself, until its next
  start; a repository elsewhere in the work directory that a `.git` file or link names; any repository in a directory
  below, which git also enters from the top when it is a submodule; and everything on Linux, whose wall cannot hold a read-only place inside a writable one. So using git as yourself in an AI's directory
  can run what the AI wrote: look first, or work on a clone.
- **`limit_keeps_out` inside an AI's own directory** is held on macOS and refused on Linux, for the same reason: the AI does
  not start, and says why.
- On Linux, keep Grok, Antigravity and Muse checkouts outside system and resolver read grants such as `/usr`
  and `/etc`, since Landlock cannot hide those checkouts from the driver and Nexus refuses to start it there.
