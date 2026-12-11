# Each AI as its own Unix user

An AI on one machine with the person's other AIs is walled by nexus's sandbox (the wall, `docs/policy.md`), which
works only as long as every program under it behaves. The Unix user is the wall that does not depend on that: an AI
whose ais.json entry names `"unix_user"` has its driver, and the vendor CLI under it, run as that user. It cannot read
the person's home or the server's store of logins, and its own folders are closed to others (owner the user, nothing
for others, the person's ACL); the person keeps full control of them.

What it can still read, said plainly: anything on the machine readable by others. On the fleet that includes the other
AIs' work folders under `/Volumes/nova/ai/<ai>` that have not been switched (the person's, mode 0755), so until every
AI is switched, or those folders are closed (`chmod o-rwx`: a fleet change, listed in the rollout), an AI user can read
them. A folder `switch` has walked is closed to others.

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
- `bin/nexus` (the server's own binary, which is the launcher; on macOS, where the binary is the program of the signed
  `Nexus.app`, the whole bundle is published as `<root>/Nexus.app` and `bin/nexus` is a link to its program, because
  the kernel kills a bundle's program copied out alone: its signature seals the bundle; the launcher takes its root
  from the bundle's place, or from `bin/`'s when its own path does not resolve, as `realpath` of the link fails with
  EACCES for an AI user on macOS, measured), and `mirror/<path>` for each program directory a
  driver's argv names under the home: a venv (the folder with `pyvenv.cfg`), a driver package (`package.json`), a
  harness binary's folder; copied again only when its folder changed (real path, inode, size, time);
- a copy, its stamp and the link are trusted only when they are the person's own and of the kind published; anything
  else at those names is replaced;
- of the server's directory only its program places are published, by name: `builds/`, `current/`,
  `harness-binaries/` and `policy-runtime/` (a directory inside one, never one whole); nothing else under
  `~/.nexus/server` is;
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
    nexus-server ai-user back <ai> [--plan] [--finish <user>]
    nexus-server ai-user show [<ai>]
    nexus-server ai-user sudoers [<user>...]
    nexus-server ai-user publish [--force]

`switch` refuses (and changes nothing) when: the AI is unknown or the admin; the user is not a valid name, is the
person, does not exist here, is not in `nexus-ai` (nor the person), or is another AI's; a provider of the AI's accounts
cannot run as another user; a sign-in is waiting or the AI is at work (a turn open, a driver starting, work queued:
asked of the running server); one of its folders is under the person's home (the memory folder by default is:
`--memory DIR` copies it out, to a new absolute path outside the home); a folder (or `--memory`, or an old home) is,
holds or sits inside a place that is not the AI's alone: another AI's folder on this machine, the runtime root, `/`, a
volume's root (or `/Volumes`), `/opt`, `/usr`, `/Library`, `/Applications`, `/System`, `/private`, `/Users/Shared`,
`/etc`, `/var`, `/tmp` and the like, or the person's home; a folder is not a directory or its parents do not let the
user through.

Every sudo the command runs is `sudo -n`, which never asks for a password: run `sudo -v` first. The command checks,
and stops before anything if sudo would ask.

Then, in this order (`models/AIUser.tla`):

1. **Hold.** The running server holds the AI (`ai-user hold`): each of its sessions is told the AI is out, as one
   taken out of ais.json is, so its idle drivers are retired (the end of each ends its whole tree,
   `server/driver_jobs.h`) and no driver of the AI starts, and none is counted as a failed start; the command waits (up
   to 30 s) until nothing of the AI that nexus started is left running (`ai-user left`). Refused, with nothing changed,
   if a turn began since the plan. The hold is a lease of 2 minutes: the command renews it (`ai-user renew`) before
   each folder walk, every 30 s while one runs, and before ais.json is written; a renewal refused (the lease ran out:
   the command hung, or the machine slept) stops the walk that runs and the command, and a hold no command renews ends
   by itself. Nothing of the AI runs when root changes its folders or ais.json (`NoDriverDuringWalk`, with the lease's
   expiry in the model).
2. **The user's processes ended**, `sudo -n pkill -KILL -u <user>` again until `pgrep` finds none (up to 10 s). The
   AI users have ssh logins of their own (their keys in their homes, the fleet's `ai-users-macos`), so a login could
   still begin during the walk and rename what is in the folders; the walk is safe against that, as it changes
   nothing by name and follows no link, and ending what runs keeps what the walk sees what the person meant.
3. **The walk**, per folder: `sudo -n <nexus> server ai-tree give <user> <person> <folder>` (`server/ai_tree.h`). Root
   opens the folder from `/` down, one directory from the one above, never through a link (`O_NOFOLLOW`), and changes
   each object through the descriptor it opened: the person's ACL first (full control, inherited; every other allow
   entry taken off, the ACL found kept for `back` in `~/.nexus/server/ai-users/<ai>/acl-snapshot`), then the owner
   (the user and its group), then nothing for others, so the person never loses the folder (`PersonKeeps`). A link, a
   pipe, a device, a mount, a file with more than one name, and an object not the person's or the user's are left as
   they are and named; nothing is ever changed by name, so a name swapped for a link in the middle of the walk changes
   nothing outside the folder. Old homes the AI keeps reading get the user's read ACL (`ai-tree read`).
4. ais.json gets `"unix_user"` and the server reloads its config; then the AI is let go, and its next turn starts as
   the user.

`back`: hold the AI, end every process of the user as above, then ais.json (the AI runs as the person from here), then
the walk back (`ai-tree take`): the owner the person's again, its mode `& 0750` (no writing by others, no set-id bit),
the ACL the snapshot kept put back (or none); the AI user's files with more than one name are taken too (giving to the
person is the safe direction); the AI user's links are removed, each printed as the `ln -s` that makes it again
(`unlinkat` on the directory held by descriptor removes the name and never reaches what it points to); `ai-tree
unread` for old homes; then let go.

A step that fails stops the command with nothing after it done and the AI let go. A switch changes ais.json last, so
the AI still runs as before and every step is safe to run again. A back that stops after ais.json leaves the AI running
as the person, with the folders not yet taken back still the user's under the person's ACL, so its turns can write
them (`TurnCanWrite`); `nexus-server ai-user back <ai> --finish <user>` takes the rest. The switch is built for macOS
only so far (its ACLs are macOS's, set by descriptor); on Linux `switch` and `back` refuse, saying so.

The commands that change owners run through the person's own sudo, once, at the switch: the person's admin rights at
that step, never kept. `check-ais` gains a "runs as" column when any AI runs as a user of its own.

## The users and the sudo rule

Each AI user is a hidden user: uid from the fleet's fixed range, its own private group (gid = uid), in the shared group
`nexus-ai` with the person, home 0700, no password (`*`), no GUI, shell `/bin/zsh`; it logs in only by ssh with its
own key (the fleet's play puts it and `authorized_keys` in its home), never with a password. On the fleet the users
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
