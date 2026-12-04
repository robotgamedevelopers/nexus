# Each AI as its own Unix user

An AI on one machine with the person's other AIs is walled by nexus's sandbox (the wall, `docs/policy.md`), which
works only as long as every program under it behaves. The Unix user is the wall that does not depend on that: an AI
whose ais.json entry names `"unix_user"` has its driver, and the vendor CLI under it, run as that user. It cannot read
the person's home, another AI's folders or the server's store of logins; the person keeps full control of its folders.

The code: `src/server/ai_user.h` (pure: the argv, the environment's allow-list, the spec, the plans, the sudo rule),
`src/server/ai_launch.cpp` (the launcher, the start through sudo, the runtime's publish),
`src/server/ai_user_command.cpp` (`nexus-server ai-user`). The model: `models/AIUser.tla`.

## What runs as whom

- **nexus-server** runs as the person, always. It holds every login, the broker, the store and the sign-ins; a
  sign-in is always the person's (`docs/authentication.md`).
- **The admin AI** (the first AI of a setup, the one that set nexus up) runs as the person: it administers the person's
  machine with the person's rights.
- **Every other AI** may run as a user of its own: `"unix_user": "stella"` in its ais.json entry. Without the field it
  runs as the person, as before.

ais.json refuses a `"unix_user"` that is not a Unix user name, is `root`, is on an admin AI, or is named by two AIs.

## The launch

For an AI with a `"unix_user"`, the server starts its driver as

    /usr/bin/sudo -n -C 5 -u <user> -- <runtime>/bin/nexus server ai-launch <user>

one argv of one fixed shape per user, and the only command the sudo rule (below) lets the person run as that user.
Nothing of the driver's command, environment or login is in the argv or passes through sudo's environment
(`env_reset`, no `SETENV`). The server keeps descriptor 3 (the build's hold, as for any driver) and descriptor 4, one
end of a socket pair (`-C 5` keeps both open through sudo; the rule's `closefrom_override` allows exactly that). On
descriptor 4 it writes the launch: the driver's argv, the allow-listed variables, its directory, the provider and
account, and the account's login files. The launcher, running as the user:

1. refuses the whole launch unless it runs as that user (uid and euid, never root) and the launch checks out: the
   program under the runtime root, every variable on the list, a known provider, an account name, only that
   provider's login files (`specRefusals`); a refused launch exits 126 with its reasons and runs nothing;
2. makes the user's own private folders, `~/.nexus/server/harness/<provider>/<account>` and `~/.nexus/tmp` (0700),
   and seeds the login there (below);
3. starts the driver in its own process group, with `HOME`, `USER`, `LOGNAME`, `SHELL`, `PATH`, `TMPDIR` of the
   user's own and the allowed variables (`NEXUS_WALL_READ`, `NEXUS_WALL_WRITE`, `NEXUS_WALL_DENY`, `NEXUS_TOOL_ANSWER`,
   `LANG`, `LC_ALL`, `LC_CTYPE`, `TERM`, `TZ`); the wall keeps applying, widened only by the user's own harness home
   and temporary folder and the runtime root (read);
4. forwards the signals sudo relays, and ends the driver's whole tree when the driver ends, or when sudo is gone (a
   SIGKILL of the server's reaches sudo, never the other user's processes; the launcher sees its parent change and
   ends everything);
5. sends back a login the harness renewed, and when the last launch on the account leaves, takes the login file away.

Standard input and output are the driver's, as for any driver, so nothing else about drivers changes
(`docs/driver-protocol.md`).

## Logins

A login reaches the harness over descriptor 4 and lives, while launches hold it, in the AI user's own harness home,
mode 0600, in a folder no one else can enter. The vendor CLIs need a file: each reads its login only from a file in its
home (or the macOS keychain, which a headless other user does not have).

| Harness | Login file, in `~/.nexus/server/harness/<provider>/<account>/` | As another user |
| --- | --- | --- |
| Codex (Stella) | `.codex/auth.json` (`CODEX_HOME`, `cli_auth_credentials_store="file"`) | runs headless; checked on mini-m5 as `stella`: `codex login status` reads the file login, `Not logged in` without it. It needs a working directory it can read (the launcher's is the AI's work dir, else the user's home) |
| Grok (Johnny) | `.grok/auth.json` (`GROK_HOME`) | file login, as the driver already runs it; not yet run as another user on a bench (the grok binary is on the Studio only) |
| Muse (Aurora) | `.config/muse/auth.json` (`TBH_CREDENTIAL_BACKEND=file`) | file login, as the driver already runs it |
| Antigravity (Emma) | `.gemini/antigravity-cli/antigravity-oauth-token` (`AGY_CLI_FORCE_FILE_TOKEN_STORAGE`, keychain denied by its sandbox profile) | file login; agy checks the file is its own user's, which the launcher's copy is. Not yet run as another user (agy runs on the Studio only) |
| Claude | the server's own login, renewed by the server | refused: runs as the person until the server hands its login over at launch |

The receipt `.nexus-enrolled` is seeded beside the login and never taken back. Alex is not in nexus's ais.json (his
model runs locally, outside nexus): nothing of this applies to him until he has a nexus driver; his user needs only his
folders.

The rule is never to spend a login twice: a harness that renews its token makes the old one dead, so the server must
never hand the old one over again (`models/AIUser.tla`, `NeverSpent`, `LiveKept`):

- The first launch to hold an account seeds the file: the server's copy, unless the file left there is a renewal of
  what the last launch was given, and the server never got it back (a launch cut before it could send it): that one is
  kept and sent back at once (`seedDecision`).
- A renewal (the file changed) is sent back as `back <file> <content>`; the server writes it into its store atomically,
  0600, and answers `ok <file> <stamp>`.
- The last launch to leave takes the file away only when the server acknowledged what it holds (`takeAway`); a
  launch's `.nexus-launch.gate` and `.nexus-launch.life` locks make the first and the last exact across concurrent
  sessions.
- A crash leaves the file for the next launch's seed.

## The runtime

The person's home is 0700 and everything under `~/.nexus` is the person's, so the AI user cannot run the programs the
drivers file names there. The server publishes what a launch needs into the runtime root, the one place nexus keeps
outside `~/.nexus` (`docs/one-home.md`):

- `/Users/Shared/nexus-<person>` on macOS (the same volume as the home, so each copy is an APFS clone),
  `/var/lib/nexus-<person>` on Linux (a reflink where the file system has them);
- owned by the person, group `nexus-ai`, 0750: the AI users read and run it, nobody writes it but the person, others
  see nothing;
- `bin/nexus` (the server's own binary, which is the launcher), and `mirror/<path>` for each program directory a
  driver's argv names under the home: a venv (the folder with `pyvenv.cfg`), a driver package (`package.json`), a
  harness binary's folder; copied again only when its folder changed (real path, inode, size, time);
- a login, key or the person's configuration is never published: `.nexus/server/accounts`, `harness`, `harness-keep`,
  `nexus-config`, `store`, `.nexus/client`, `.ssh`, `.config/nova-secrets`, `.gnupg` and `Library/Keychains` are
  refused by name, as is any folder holding one of them.

A driver's data flags (`--cwd`, `--memory-dir`, `--read-dir`, `--write-dir`, `--keep-out`, `--project-root` and the account and model
flags) are never published: they name the AI's own folders, which the AI user owns. Note: a nexus profile directory
named in the drivers file (ais.json, accounts.json, identities.json, policy.star: no logins) is published like a
program's folder, so the AI users can read the AI roster and the policy.

`nexus-server ai-user publish [--force]` publishes it by hand; a switch publishes it first, and every launch checks it.

## The switch-over

    nexus-server ai-user plan <ai> <user> [--memory DIR]    # print what switch would do, change nothing
    nexus-server ai-user switch <ai> <user> [--memory DIR]
    nexus-server ai-user back <ai> [--plan]
    nexus-server ai-user show [<ai>]
    nexus-server ai-user sudoers [<user>...]
    nexus-server ai-user publish [--force]

`switch` refuses (and changes nothing) when: the AI is unknown or the admin; the user is not a valid name, is the
person, does not exist here, is not in `nexus-ai` (nor the person), or is another AI's; a provider of the AI's accounts
cannot run as another user; a sign-in is waiting or the AI is at work (a turn open, a driver starting, work queued:
asked of the running server); one of its folders is under the person's home (the memory folder by default is:
`--memory DIR` copies it out, to a new absolute path outside the home); a folder is not a directory or its parents do
not let the user through.

Then, in this order (`models/AIUser.tla`): for each of the AI's folders (its work dirs on this machine, its memory),
the person's ACL first (`chmod -R +a "<person> allow <everything>,file_inherit,directory_inherit"`; Linux
`setfacl -R -m u:<person>:rwX,d:u:<person>:rwX`), then the owner (`chown -R <user>:<user>`), so the person never loses
the folder (`PersonKeeps`), then nothing for others (`chmod -R o-rwx`: the other AI users are others); then ais.json gets `"unix_user"` and the server reloads its config; then the AI's idle
drivers are retired, and its next turn starts as the user. Old homes the AI keeps reading get a read ACL.

`back` is the reverse, in the safe order: ais.json first and the idle drivers retired, and only then the folders
taken back (`chown -R <person>:<group>`, the ACLs off with `chmod -R -N` or `setfacl -R -b`): a turn still running as
the user never loses its folders (`TurnCanWrite`). A turn that started in the moment between stops the command, which
says so; run it again when the turn ends.

The commands that change owners run through the person's own sudo, once, at the switch: the person's admin rights at
that step, never kept. `check-ais` gains a "runs as" column when any AI runs as a user of its own.

## The users and the sudo rule

Each AI user is a hidden user: uid from the fleet's fixed range, its own private group (gid = uid), in the shared group
`nexus-ai` with the person, home 0700, no password (`*`), no login, no GUI, shell `/bin/zsh`. On the fleet the users
are made by the nova-tools play (`ai-users-macos`); a new setup makes them itself (below).

`nexus-server ai-user sudoers <user>...` prints the sudo rule for the person running it:

    Cmnd_Alias NEXUS_AI_LAUNCH = /Users/Shared/nexus-glenn/bin/nexus server ai-launch stella, \
        /Users/Shared/nexus-glenn/bin/nexus server ai-launch johnny
    Defaults!NEXUS_AI_LAUNCH env_reset, closefrom_override, !use_pty, !log_output, !lecture
    glenn ALL = (stella) NOPASSWD: /Users/Shared/nexus-glenn/bin/nexus server ai-launch stella
    glenn ALL = (johnny) NOPASSWD: /Users/Shared/nexus-glenn/bin/nexus server ai-launch johnny

One command per user, its whole argv fixed: no shell, no other program, no other user, no environment. Install it as
`/etc/sudoers.d/nexus-ai`, owner root, group wheel (root on Linux), mode 0440, after `visudo -cf` passes on it. The
fleet's play installs the same rule from `tools/fleet/nexus-ai.sudoers.j2` (variables `nexus_person`,
`nexus_runtime_root`, `nexus_ai_users`; `ansible.builtin.template` with `validate: visudo -cf %s`), which
`server_unit_ai_user` holds to `sudoersText`. The
runtime's `bin/nexus` is writable only by the person, who could already run anything as themselves: the rule gives the
person the AI users, which is the point, and gives the AI users nothing.

## ssh

An AI that is not the admin has no ssh of its own (no ssh on PATH, no `~/.ssh`, no agent, port 22 denied). It uses
nexus_ssh, and the server runs the call as that AI (Glenn, 2026-12-04: "They can use MCP to ssh around, using their own
keys.", "this should be automatic."). Nothing has to be turned on: the server names `"ssh"` in its `server` line to
every driver but the admin's, and the drivers send each nexus_ssh call to it as an `ssh` line
(docs/driver-protocol.md). The admin's nexus_ssh is unchanged: its driver's broker runs it on the person's own ssh.

The code: `src/server/ssh_call.h` (pure: the caller, the key's name, the login's refusal, the plan's argv and
environments), `src/server/ssh_run.h` (the call's life, the server's world of real processes, the answer and the log
line), `Drivers::sshAsk` (the line, off the server's main loop), `policy/rules/server/fleet.star` (`ssh_target`). The
model: `models/SshCall.tla`.

- **Who it logs in as.** The AI's own login on the host: its ais.json `"unix_user"`, else its name. Never `glenn`,
  `nova` or `root`, and never the person's own login: such a call is refused before anything runs. The host must be a
  fleet machine in the inventory (`nova-config machine list`, read through the session's vault binding); this machine
  is a fleet machine like any other on this path, so the "this machine" refusal of the admin's path does not apply.
- **Which key.** `ID_<NAME>` (the AI's name in capitals, `-` as `_`; `ID_STELLA`) from the seat `nexus-server`, opened
  with the person's key file `~/.config/nova-secrets/nexus-server.key`. `nova-secrets exec --only ID_<NAME>` pipes it
  straight into the call's own agent (`ssh-add -t <the call's timeout and a minute> -`): the key's value is never on an
  argv, in a file, in a log, in the server or seen by the AI.
- **The call's agent and forwarding.** Each call has its own folder (`<dir>/ssh/<16 hex>`, 0700) with its own
  `ssh-agent -D` holding that one key. ssh reads it through `IdentityAgent` and the key's public half
  (`IdentitiesOnly`, `-F /dev/null`), and `ForwardAgent=<that agent's socket>`: an onward ssh from the host
  authenticates with the AI's own key and nothing else. No step's environment holds `SSH_AUTH_SOCK`, so the person's
  agent is never reached and never forwarded. On every path the agent is stopped and the folder removed (`CleanEnd`).
- **Host keys.** Checked against the person's `~/.ssh/known_hosts`, copied into the call's folder (StrictHostKeyChecking
  yes); a host the person has never reached is refused.
- **Copies.** The local file is in the AI's work directory (never its tmp, which the person cannot read). `copy_to`
  stages it through a descriptor checked where it is open (a regular file with one link, inside the directory and
  outside any `.git`); `copy_from` delivers after an scp that exited 0, through the folder's descriptor, never through
  a link. A new file belongs to the person, mode 0660, in the folder's group, the AI user's own (on Linux, where it
  would take the person's group, it is given the folder's group, else read and write for all, which reaches only the
  AI: its folders are closed to others, above, "The switch-over").
- **The log.** One line per call in the server log, refused or run, never a command, path or output:
  `nexus ssh: ai=stella login=stella host=amd-1 action=run result=exit 0` (result `exit N`, `timeout`, `stopped`,
  `refused` or `failed at <step>`).
- **Bounds.** A run takes `timeout_seconds` (1 to 3660; 600 without), its output cut at the plan's limit; a server that
  stops ends its calls within a fifth of a second.

A host is reachable this way once the AI's public key is in its login's `authorized_keys` and `ID_<NAME>` is in the
seat; until then the call fails at its key or its transfer and says so.

## Tests

- `server_unit_ai_user` (`tests/server/ai_user_test.cpp`, unit): the argv, the allow-list, the spec and its
  refusals, the channel's lines, the login files, the seed and take-away rules, the runtime's rewrite and its
  refusals, the switch and back plans and their refusals, the sudo rule, ais.json's field, the table's column.
- `models/AIUser.tla` with four reversed witnesses (the owner before the ACL, no busy check, the server's copy always
  written over a renewal, back taking the folders before the driver) and the trace check of `ai_user_walk`, which runs
  the code's plans and seed decisions (`tlc_ai_user_*`, in the pull request's models jobs).
- `server_bench_ai_user` (`tests/server/ai_user_bench.cpp`, label `bench`): real sudo, a real AI user, a fake harness:
  the runtime published, the driver run as the user with the allow-listed environment alone, the login seeded, a
  renewal back in the store, the file taken away at the end, and a SIGKILL of sudo's group leaving nothing of the
  user's running. No CI runner may make users, so it is in no CI tier: it runs on a bench where the users exist
  (mini-m5: `cmake -DNEXUS_AI_USER_BENCH=stella`, then `ctest -L bench -R ai_user`). It writes only under its own
  directory in `/private/tmp` and never touches the user itself. A missing user or sudo fails it.
- `ssh_call_unit_ai_call` and `ssh_call_unit_run_call` (`tests/server/ssh_call_test.cpp`, unit): every argv of an AI's
  plan (the key's name, the seat and key file, the login, `ForwardAgent` naming the call's own socket and nothing
  else, no `SSH_*` in any environment), the refused logins, the call's order through a fake world with a failure at
  each step, the receipts and the log line. `ssh_call_unit_policy_ssh_target`: the login path of `fleet.star`.
- `models/SshCall.tla` with the reversed witness `WSshCallEarlyEnd` (a call that ends without stopping its agent) and
  the trace check of `ssh_call_walk`, which runs `runSshCall` over a seeded walk (`tlc_ssh_call_*`), with its faulty
  walks (agent not stopped, folder left behind) rejected.
- `drivers/rpc/test_git_grant.py` `SshThroughServer` and `drivers/claude/test/unit/broker.test.ts`: both drivers send
  the call as one `ssh` line and read the receipt; only an AI the server named `"ssh"` to.
- `server_bench_ai_ssh` (`tests/server/ai_ssh_bench.cpp`, label `bench`): the real call on a real host
  (`cmake -DNEXUS_AI_SSH_BENCH=<ai>:<host>`, then `ctest -L bench -R ai_ssh`): logged in as the AI, the forwarded agent
  holding one key, a copy there and back, a refused login. It needs the seat's `ID_<NAME>` and the login's
  `authorized_keys`, so it is in no CI tier; a missing one fails it.
