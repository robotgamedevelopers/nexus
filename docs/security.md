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
it (`drivers/rpc/bin/python`, `drivers/claude/src/broker.ts`). `nexus_github` runs on the person's own GitHub login;
`nexus_ssh` runs on the person's ssh setup for the admin alone, and for every other AI as that AI's own login with its
own key (below); the AI never reads a key or a token: its sandbox reads `~/.ssh/known_hosts` and
`~/.ssh/config` but no key in `~/.ssh`, the walled project shell reads nothing of `~/.ssh` (its `ssh`, `scp` and
`sftp` only name `nexus_ssh`), and `gh` runs only an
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

### No AI but the admin reaches root through them

Every AI but the admin runs as the person's unix user, who has passwordless sudo on the Macs and whose ssh setup logs
in to fleet logins with sudo; the wall is what stands between such an AI and root, and these two tools run outside it
(owner, 2026-12-11: "You are the admin. No other AIs should be able to get root."). So for every AI the server has not
marked admin (the driver's own mark, `--no-sandbox`; the Claude driver serves them only to a walled AI, so its calls
are never the admin's):

- `nexus_ssh` reaches a machine only as the AI's own login there, with the AI's own key, and nothing else. The
  `ai-logins` play (every Linux machine) and `ai-users-macos` (every Mac) make each AI a login of its name with its own
  public keys and no sudo; its private key is `ID_<NAME>` in the server login's store (`~/.config/nova-secrets`), seat
  `nexus-server`. The broker builds the client call with no ssh config (`-F /dev/null`), the AI's user, the machine's
  address from the registry, no agent, no ControlMaster socket, no forwarding and a known host key
  (`StrictHostKeyChecking=yes`), and runs it through the vault helper, `nexus-secrets ai-ssh <ai> -- <ssh or scp> ...`
  (`tools/secrets/ai_ssh.go`), which refuses any call that is not that shape, reads `ID_<NAME>` into a file of its own
  in a 0700 directory under `~/.nexus/server/ai-ssh` for that one client call, and removes it when the client ends.
  The AI does no setup. A machine where the AI has no login, an AI with no key in the store, or a client that cannot
  read the key's type is refused in words that say which; there is no fallback to the person's keys, the fleet's
  login or root. The client is nova-fleet openssh's (`/usr/local/bin/ssh`, `scp`) where the machine has it, else the
  system's. `tests/driver/ai_ssh_cases.json` is the call, held by both sides (`test_git_grant.py` `AIsOwn`,
  `ai_ssh_test.go`).
- `nexus_github` starts no workflow itself and writes nothing under `.github/`: `workflow run`, `enable` and `disable`,
  `run rerun`, `issue transfer` and `label clone`, the API's workflow dispatches and run and job reruns, any write
  under `.github/`, any git data written through the API (its pushes go through its own git grant), and every GraphQL
  mutation are the admin's alone. Every other write names its repository (`--repo OWNER/NAME`, or the API path) and
  needs that repository's grant, the line `<ai> github.repo.<owner>.<name>` in the server's `tool-grants` (read as
  `tools/capabilities` reads it: the login's own file, 0600, one link); reads are as before. Until each AI has a GitHub
  identity of its own (`ai-github-own-login` in `docs/roadmap.sexp`) this is the guard. It is not a wall around CI:
  any change an AI can land in a repository, a push through its git grant, a pull request or a write its
  `github.repo` grant allows, runs as whatever login runs that repository's CI, through the build, the tests and the
  scripts the workflows call, not only the workflow files. A repository whose CI runs on self-hosted runners that run
  as the person (today the Macs' runners run as the person's login, with passwordless sudo; moving them to logins
  without sudo is in progress) is, for an AI that can push to it or holds its grant, the same as running as the
  person: root. Grant `github.repo` and git routes on such a repository only to an AI you would give that.

The admin's calls are as they were. An AI's own ssh alias (`github_ssh_alias` in its registry row) replaces the
person's login for its git; moving every AI to a GitHub login of its own is on the roadmap (`ai-github-own-login`).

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
