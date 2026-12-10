# nexus 2: the application and scripting layers, bottom up

Status: **proposed, to be settled with Glenn.** Drafted 2026-12-04 on `v2`, beside the settled core list in
[nexus-2.md](nexus-2.md). Each layer stands only on the layers below it (and on core's layer 6, the interface); each
is secured before the next starts, by the same bar as core: a TLA+ model bound to the code by trace checks in CI,
reversed witnesses, a layout model where it does index arithmetic, tests on a real store including every refusal, a
second reader's probes, then locked with Glenn. Line estimates are non-blank lines of the layer's own code at 2.0. Terminology (Glenn, 2026-12-06): *"I would like to say that the application layer is the engine. The scripting layer is the game. The core is the kernel."*

Scope (Glenn, 2026-12-04): "We do our whole security roadmap, in v2." / "nexus becomes secure. v2." / "plus the whole
integration of nova-tools/nova-sprint, reimplemented from scratch inside application layer and scripting layer (with
as much in scripting layer as we can get away with)". Also in 2.0: per-AI Unix users, each AI launched as its user,
the wall blocking an AI's own ssh and shell, and an MCP ssh tool that logs in as the calling AI with its own key.

## Application layer — the engine (C++ on Prax)

| # | layer | owns | lines |
|---|---|---|---|
| A1 | Application runtime | `application.dylib` for both sides (`app server`, `app window`); core interface client (hello, ready, heartbeat, handover, channels, process requests); the manifest (interface major.minor, Core/Engine/Interface versions for `nexus_version`, record versions read); `build_unit_app_inputs` | 1,500 |
| A2 | Store | journal, snapshot, versioned records with history, additive-only record changes, **transactions over several records**, watches; reads 1.0 stores (`0xA9`–`0xAE`, `credits` book, `ui-layer.json`); replaces PostgreSQL and Redis | 4,500 |
| A3 | Vault | the C++ vault reading today's vaults, post-quantum recipients only, one seat per AI, per-AI ssh, signing and service (`bsky`, `mail`, `discord`) credentials held strictly per AI, a seat mismatch fails loudly with the fix, secrets handed over by name only (no non-admin `secrets.exec`), key shapes redacted from tool results | 3,000 |
| A4 | AI users | admin or sandboxed, the user's choice per AI (defaults: the first AI admin, every other sandboxed); an admin runs as the person's login, nexus creates each sandboxed AI's user; one privileged verb adds a user and runs a program as it; the server launches each AI as its user | 1,500 |
| A5 | Wall | per-AI and per-child sandbox (Seatbelt, Landlock): own home and per-AI tmp (`--read-dir`/`--write-dir`/`--keep-out`/`--deny-write`, `wallFloor`, Linux `--dial-fd`), `codex_socket_root` in `~/.nexus/git`, no ssh program, keys, agent socket (`SSH_AUTH_SOCK` stripped) or credential helpers, no shell outside the wall; egress allow-list; primary push guard; no secret in env or argv | 3,000 |
| A6 | Jobs and timers | programs run in a wall as held processes (core layer 5) and tracked driver job trees (`ended-work`, `EndedWork.tla`), exit status, logs, cancel; repeating timers (`every` `5m`–`30d`) and ticks; housekeeping (`housekeep-run`, PID adoption, `openat`/`O_NOFOLLOW`, `mdworker` exclusion); the ledger of owned work; reserve slots (nova-reserve); one audit log | 2,000 |
| A7 | Broker and MCP host | the MCP server and tool registry (unbounded `timeoutSeconds`, `nexus_version`, `nexus_ui`, `nexus_health`); **`nexus_ssh` as the calling AI with its own key** (exec, put, get, long jobs in ledger), onward hops as itself; pure C++ (`X25519MLKEM768` TLS, zero Python) `nexus_bsky`, `nexus_mail` and `nexus_discord`; GitHub (`SEC-02` blocks) through one central login config; policy per AI and per child; every call audited | 3,500 |
| A8 | Drivers and sessions | the Claude driver and the Codex, Antigravity (`useG1Credits`, `--cli_dir_name=.`, 24h sweep), Grok and Muse drivers in C++, sessions, wake (`resetAt` auto-wakeup, `0%` `adminStart` guard), `SessionMeter`, `ended-work` delivery, separate `turnOpen`/children state, `/usage`/`/agents`/`/update`, AI memory, vendor CLIs kept up to date | 7,000 |
| A9 | Bus | named inboxes, durable delivery with receipts and send times, collaborator availability pushes (`blocked`, `0%`, `immediate` coalesce bypass, `reliesOn`, landed delivery, `LedgerView::unavailable` restore), wake through A8, a secret scan on every message; replaces nova-bus and hooks | 2,500 |
| A10 | Sync | records to the window over core's channels (`Nexus.schema` `kSchemaBuild`, `Hello.version`), original-resolution image `sync.blob` delivery to remote windows (`#1098`), `ui-layer.json` live sync, handover state (`resetAt`/availability/`ended-work`), the window's copy of the store | 12,000 |
| A11 | Window application | the Prax shell, tab strip and groups, AI and terminal tabs, inline image quoting, original-resolution `Copy Image` & rich/plain mixed clipboard copy (`#1098`), the view kit dashboards and new apps are drawn with, client lock | 30,000 |
| A12 | Work edges | git (clone, branch, push), the forge (PR, CI status, merge), a headless application server on each bench running dealt work, the plays runner | 3,000 |
| A13 | Starlark host | starlark-rust in both hosts; the capability API below; bounded steps and time; trace events for TLC; live reload, last good, under 100 ms save to screen | 3,000 |

## Scripting layer — the game (Starlark)

| # | layer | owns | lines |
|---|---|---|---|
| S1 | Prelude | the standard library, record schemas, each file's own tests run before it goes live, trace helpers, `nexus-config` values and pins | 800 |
| S2 | Policy | credentials (strict per-AI `bsky`, `mail`, `discord` rules alongside `ssh`/`github`), `wallFloor` and per-AI/child walls, `housekeeping` folders and rules, `fleet`/`ssh_target`/`account_command` policy, which hosts and logins each AI's `nexus_ssh` and GitHub calls may use (today's `src/policy`) | 1,200 |
| S3 | Views | tabs, groups, views, keys and dashboard widgets as descriptions A11 draws | 1,500 |
| S4 | Small tools | nova-cairn (incl. `import`/frontmatter/coverage), nova-roadmap (render, check), reserve policy, bus roles and availability routing (`FriendNotes`/`reliesOn`, `nexus_own` incl. `nexus_ssh` auto-declare/release), `SessionMeter` health formatting, quiet peer turns | 2,000 |
| S5 | Fleet records | nova-config: machines, services, AI friends, models as records with history; the inventory the plays read; rented machines with their return date | 1,500 |
| S6 | Fleet orchestration | nova-fleet's verbs: checks, plays through A12's runner or `nexus_ssh` exec, teardown, spend report | 2,500 |
| S7 | Card machine | nova-sprint's cards: needs, deal, take, finish, read, judge, hold, drop, replace, rows and widths, epochs; each transition one store transaction | 4,000 |
| S8 | Sprint run | the run tick (deal, read, land), role-preserving `rehook`, streams, gates, the merge queue and promotion, the sprint policy (today `default.star`), the worker playbook | 3,500 |
| S9 | Sprint surface | the verbs as MCP tools, `next` and `check`, the dashboard tab | 2,000 |

## What the scripting layer needs from the application layer

| capability | from | for |
|---|---|---|
| records with schemas, transactions over several records with retry on conflict, watches | A2 | the card machine, fleet records, cairn, every live edit |
| secrets by name, handed into a job or broker call, never as bytes | A3 | plays, forge calls, workers |
| the caller's identity (which AI, which child) | A4 | policy, audit, sprint rows |
| jobs (a program in a wall, its exit and logs, cancel), timers and ticks | A5, A6 | the run tick, checks, reserve, plays |
| `nexus_ssh` exec, put, get and jobs as an AI; GitHub calls | A7 | fleet orchestration, workers |
| send, subscribe, receipts | A9 | deals, nudges, bus routing |
| view descriptions and dashboard widgets | A11 | views, the dashboard |
| git, forge, bench workers, the plays runner | A12 | landing, workers, fleet |
| trace events, step and time bounds; a long operation is a job, never a blocking call | A13 | TLC trace checks, safety |

## Where nova-tools and nova-sprint land

Biased to Starlark: C++ only where a capability runs programs, holds secrets, or must be fast and walled.

| today | Starlark | C++ underneath |
|---|---|---|
| nova-cairn, nova-roadmap | S4, all of it | A2 records, A12 reads files from a work tree |
| nova-reserve | S4 policy | A6 slots |
| nova-bus | S4 roles and routing | A9 delivery; hooks dropped (A8 wakes) |
| nova-config | S5, all of it | A2 records with history |
| nova-fleet | S6 verbs and checks | A7 exec, A12 plays runner |
| nova-sandbox, nova-secrets | S2 policy only | A5 wall, A3 vault |
| nova-worker | S8 playbook | A12 headless bench server |
| nova-sprint | S7 to S9: cards, run, landing, policy, verbs, dashboard | A2 transactions, A6 ticks, A12 git and forge |
| housekeeping (`housekeep-run`) | S2 policy (`housekeeping.star`) and folders | A6 timer/low-space runner, PID adoption, `openat`/`O_NOFOLLOW`, `mdworker` exclusion |
| services (run, dashboard, workers) | | A6 jobs and timers; PostgreSQL and Redis gone |

## Layer by layer

**A1 Runtime.** What core supervises: one library, two processes, speaking core's interface and nothing else. Carries `Hello.version` and the Core + Interface + Engine build versions so `nexus_version` works even when `source/` is absent.

**A2 Store.** The sprint lives on PostgreSQL transactions today, so transactions over several records come here,
before anything that needs them; with them PostgreSQL and Redis leave the fleet's critical path. Modelled as
`Store.tla` and `CardMachine.tla` are in nova-sprint today. Reads 1.0 stores as-is including post-`bb73e4f9` tags
`0xA9` (`kSessionNames`), `0xAA` (`kTurnMail`), `0xAB` (`kSessionClean`), `0xAC` (`kSessionArchived`) and `0xAE` (`kEndedWork`), plus `~/.nexus/server/credits` (`CreditsBook`) and `~/.nexus/client/ui-layer.json`.

**A3 Vault.** Security rows `secrets/pq-rekey`, `secrets/no-env-print` (redaction), `identity/id-keys`,
`identity/id-studio-seat` land here. Per-AI ssh, signing and service credentials (`BSKY_*`, `MOX_*`, `DISCORD_*`) are minted or held strictly per AI in the vault seat (`nexus-server`), handed into A7 brokered calls with zero secret bytes visible to AIs or children, and non-admin `secrets.exec` is refused (`v2-secrets-exec-scope`).

**A4 AI users.** Admin or sandboxed is the user's choice for each AI, made at setup and changeable later (Glenn,
2026-12-07: "Make sure in documentation new users can choose if they want their AI to be admin, or if they want to
sandbox."). An admin AI has the human user's own credentials, by design ("The admin AI has the same credentials as
the human user. Otherwise how can the AI admin?"): it runs as the person's login, unwalled and audited
(`identity2/id-main-seat`). A sandboxed AI runs as its own non-admin Unix user that nexus creates, inside the A5 wall,
its secrets held by the A3 vault and reaching the outside only through the A7 broker. The defaults ("admin is default
for first AI who installs nexus. sandbox for the rest is default"): the AI that installs nexus is admin, every AI
added after it is sandboxed. Any mix is valid: one admin and the rest sandboxed, all sandboxed, or more than one
admin. Migration from 1.x keeps each AI's kind as ais.json's `"admin"` says, whatever its place in the file.
The user-facing description is [setup.md](../setup.md), "Admin or sandboxed". Creating a user and running as one needs privilege: one verb of the
one program, allowed by a sudoers (Linux) or authorization (macOS) rule naming only that verb. Core holds the process
the verb becomes, so core needs no change. Windows is later.

**A5 Wall.** `fleet-workers/fw-wall`, `fw-env`, `fw-egress`, `identity/id-children`, `practice/push-guard`. The AI's
shell has no `ssh` (`ssh`/`scp`/`sftp` stand-ins naming `nexus_ssh`, unconditional `SSH_AUTH_SOCK`/`SSH_AGENT_PID` strip, push guard on primary and every driver) and nothing to authenticate with: ssh is A7's. Enforces `wallFloor` (`SEC-09`: case-folding, symlink canonicalization against `home` and `realHome`, denying `~/.config/nova-bus` and write access to `~/.nexus/server/builds`), per-AI `TMPDIR`, `--read-dir`/`--write-dir`/`--keep-out`/`--deny-write`, Linux Landlock `--dial-fd` socket tunnelling, and Codex `GitGrant` sockets under `~/.nexus/git` (`codex_socket_root`, avoiding macOS Seatbelt's `/private/var/tmp/**` deny glob).

**A6 Jobs.** Today's services become jobs and timers of the application server (the sprint's run, dashboard and
workers), alongside repeating `every` timers (`5m`–`30d`, `RepeatWakes.tla`) and server housekeeping (`housekeep-run` on timer and low disk, cross-swap PID adoption via `housekeeping.status`, descriptor-anchored `openat`/`O_NOFOLLOW` cleanup (`SEC-06`), PID start-time checks (`BUG-10`), and macOS Spotlight `/Metadata.framework/Versions/A/Support/mdworker` exclusion). Tracks spawned driver job trees feeding Core layer 5 (`Held processes`) so unconfirmed background exits become durable `ended-work` notices (`EndedWork.tla`, up to 16 lines, sparing `setsid` daemons and nexus itself). `fleet-workers/fw-audit` starts here: one audit log every layer above writes.

**A7 Broker.** The MCP ssh tool: the broker logs in to the AI's own login on a fleet host with that AI's key from A3,
holding it in the broker only; onward hops go as the same AI (the fleet's sshd allows forwarding only for AI logins,
`identity2/id-no-forwarding`, a fleet item). Keys load by access domain, taken from the calling session's workspace org and never from an argument: a robotgamedevelopers workspace loads only the AI's robot key, a mas-bandwidth one its robot and mas keys (mas may read robot, never the reverse), anything unknown or mixed is robot; each call logs its domain and the key names. Also `identity2/id-remote-exec`, `github/nexus-own-login`, `fleet-workers/fw-no-keys`. Runs `nexus_bsky`, `nexus_mail` (IMAP/SMTP) and `nexus_discord` (REST v10, `/users/@me` `bot: true`, no redirects, `allowed_mentions.parse=[]`, untrusted-data framing) in **pure C++** over TLS with `X25519MLKEM768` (never `python3` subprocesses, satisfying `no Node/TypeScript/Python` and `pqc/pq-tls`), using strictly per-AI credentials scoped in A3 and `S2` (cross-AI refusal, non-admin `secrets.exec` refused). Tracks `nexus_ssh` long jobs in `nexus_own` ledger, handles unbounded `timeoutSeconds`, `nexus_version`, `nexus_health` and `nexus_ui`, enforces GitHub `SEC-02` URL/percent-encoding/`--attach`/`-w`/`-e`/`GH_BROWSER` blocks, and checks `cairn` paths (`OpenRoot`/`Lstat`, `SEC-01`).

**A8 Drivers.** The Node and Python drivers rewritten in C++ (already in nexus 2), keeping every v1.0.35 capability (and the v1.0.36–v1.0.52 contracts below) across Claude, Codex, Antigravity, Grok and Muse: `--read-dir`/`--write-dir`/`--keep-out`, `SessionMeter` feeding `nexus_health`'s 4th line (`Meter:`), `Drivers::adminStart` `0%` credits refusal, `resetAt` auto-wakeup (`heldWake_` + `limitWake_`, `OutOfCredits.tla` `LiftCreditHold`, `CreditsBook`), separate `turnOpen` vs `children` working state, durable `ended-work` delivery/ack, Antigravity isolated `"useG1Credits": true` + `--gemini-dir <home>/.gemini --cli_dir_name=.` + `accountHasFallbackCredits` + 24h model/effort cache, and `/usage` (`usage_lookup.h`), `/agents` and `/update` (`harness_update.cpp`). An AI is woken by its driver, so nova-bus hooks are dropped.

**A9 Bus.** nova-bus in C++ over A2, with A8 for wake; `secrets/scanner` runs on every message. Keeps `FriendNotes` collaborator availability pushes (`blocked`/`NoteKind::Blocked`, direct `0%` alerts, `immediate` 0 ms coalesce bypass on hard state changes, `reliesOn` mute override, `delivery` landed-after-stuck), `LedgerView::unavailable` restore on driver restart, and per-session wakes (`notes-per-session`).

**A10 Sync, A11 Window application.** Today's sync and window code behind the interface (`Nexus.schema` `kSchemaBuild` `0x39584af31757bb13`, `Hello.version` negotiation, `sync.blob` original-resolution image byte transfer so remote windows hold exact pixels for `#1098`, `nexus_ui`/`ui-layer.json` live sync, `resetAt`/availability/`ended-work` handover state); the client lock stays (`practice/nexus-lock`). A11 gives the view kit that S3 and the dashboard describe into, plus quoting displayed reply images by double-click, original-resolution right-click `Copy Image`, and mixed `paragraph–image–paragraph` rich/plain clipboard copy (`#1098`), so a new app or dashboard is mostly Starlark.

**A12 Work edges.** What must be C++ because it runs programs and holds credentials: git, the forge, the bench's
headless server running a dealt card in a wall (`fleet-workers/fw-user`, `fw-isolation`), and the plays runner
(Ansible as an external program, if Glenn keeps it; nexus-2.md open question 9). Our own pinned tools by exact path
(`fleet-workers/fw-tools-pinned`). On machines serving both orgs, jobs run as per-domain CI, cache and worker users, and clones go through the domain's git cache (home lab, per fleet machine, S3 bundles on AWS spot); the servers, users and caches are fleet work, owned elsewhere.

**A13 Starlark host.** Everything above is reached through this one API; the `What Starlark can reach` limit in
nexus-2.md holds: no file system, network, processes or secret bytes directly, only these named, walled, audited calls.

**S1 to S4.** The small, pure parts first: config, policy (`credentials_services.star` strict per-AI isolation, `wallFloor`, `housekeeping.star`, `github.star` `SEC-02`, `ssh_target`, `fleet`, `account_command`), views, then tools that are only data (`cairn` notes become records including `import`/frontmatter/coverage; roadmap is a data transform over files A12 reads from a work tree; `FriendNotes`/`reliesOn`, `nexus_own` incl. `nexus_ssh` ledger tracking, and `SessionMeter` health formatting).

**S5, S6 Fleet.** nova-config and nova-fleet from scratch: records here, programs run through A12 and A7.

**S7 to S9 Sprint.** nova-sprint from scratch, keeping what v1 taught (including role-preserving `nexus-sprint rehook` across restarts, `t-fa-hook-kept`), not ported line by line. Every state machine
(card states, judgements, hooks and rows, the run, landing and the merge queue, setup) gets its TLA+ module first,
and the Starlark emits trace events through A13 that TLC checks per PR, as `CardMachineTrace.tla` does today.

## v1.0.36 to v1.0.52: what the point releases established, by layer

v2 keeps every behaviour the v1.0.x point releases shipped. Live v1 behaviour wins over older text here; where an
owner ruling is involved, the newest wins. Person-visible rules are in the UI spec (rulings R237–R267); this section
states the server, driver, store and MCP contracts and says where v2 stands. "Covered" names the v2 code that already
does it; a roadmap id means it is still to build. Every fix is mapped, one row each, in `docs/v2-v1-parity.md`.

**A2 Store and A10 Sync.**
- The credits book applies on a cold start (including after `/clear`) and when a swap adopts a session, also for a
  session with no earlier slot or whose snapshot lacked the entry (v1.0.44, PR #1126, `3255fe7d`). Covered:
  `app/drivers/sessions.cpp` (`apply_credits_book_if_idle`), `app/sync/session_cursor.h` (`credits_book`).
- Passive waits (self-wakes, `nexus_own` entries, file and `nexus_ssh` jobs, `/goal`) are tracked apart from turn
  activity and yield to Out of credits (v1.0.44, `453d6804`; UI R261). Covered: `app/sync/session_cursor.cpp`,
  `app/drivers/sessions.cpp`, `app/sync/models/AppSyncCursor.tla` `PassiveWaitYieldsToOutOfCredits`.
- Up to 1024 child labels and the true child count past that (v1.0.44, `78d29433`; UI R260). Covered:
  `app/drivers/protocol.h`, `app/sync/session_cursor.h` (`kMaxChildLabels = 1024`).

**A3 Vault and A7 Broker.**
- `nexus_ssh` `run` with `vaultJob` and `secret` (no `command`) starts an operator-installed process on any registered
  fleet member: the job record (`vault-jobs/<AI>/<account>/<job>.json`, mode 0600, `"fleet": true`, one key, absolute
  argv) and the grant `secrets.exec.<job>` fix the program, the active session supplies the AI and account, and the
  single named value travels in SSH's private input (on the server machine, a private local pipe). The job keeps its ID
  and exit status; its stdout and stderr are discarded before any job file exists; records sit under `fleet-jobs/` in
  the account's namespace. Every AI and child chooses any registered fleet machine per call (v1.0.45, PR #1129,
  `c5d97f19`, `777f0431`). Roadmap: `t-v2-fleet-vault-job`.
- Saving a vault value named `API_KEY` or `*_API_KEY` trims surrounding ASCII whitespace; other names keep their bytes
  (v1.0.48, PR #1132; UI R266). Roadmap: `t-v2-api-key-trim`.
- `nexus_session_open` is retired: no driver lists it, the broker does not serve it, and the server skips the old
  `session-open` driver message as an unknown kind (v1.0.52, PR #1136; UI R267). v2 still serves it
  (`app/broker/mcp_server.cpp`, `app/drivers/adapters.cpp` `encode_session_open`, `app/window/chrome.h`). Roadmap:
  `t-v2-retire-session-open`.

**A5 Wall and A6 Jobs.**
- The driver launcher raises the inherited soft open-file limit to 262144, bounded by the hard limit and on macOS by
  `kern.maxfilesperproc`, never lowering a higher one; regular and private `nexus_ssh` fleet jobs raise theirs the same
  way on the remote host (v1.0.49, PR #1133, `a44ac764`, `169ded26`). v2 `core/platform/posix.cpp` only clamps a
  given `max_open_files`. Roadmap: `t-v2-fd-budget`.
- macOS: the client keeps a persistent local signing identity ("Nexus Local Signer"), and an upgrade from an ad-hoc or
  differently signed client resets the four per-folder TCC services (Downloads, Desktop, Documents, removable volumes;
  never full disk) and the LaunchAgent names `AssociatedBundleIdentifiers` (v1.0.36, PR #1106, `67b684a1`). Covered in
  part: `core/cmake/macos_signing.cmake`. Roadmap: `t-v2-macos-tcc-reset`.

**A8 Drivers.**
- Stock `max_subagents` is 1024 (1 to 1024); Muse gets `agents.execution_capacity = min(n + 1, 64)` (v1.0.44,
  `d25197c2`). Covered: `app/drivers/wall_spec.{h,cpp}` (`kDefaultMaxSubagents`, `muse_execution_capacity`).
- `/agents` model and effort for Antigravity and Muse children, kept across `send_message`, `manage_subagents` and
  parked hosts (v1.0.44, `78d29433`, `3255fe7d`; UI R260). Covered: `app/drivers/adapters.cpp`
  (`park_antigravity_turn`, Muse role defaults, `invoke_subagent` `TypeName`).
- Antigravity's account sentences ("Individual quota reached. ...", "Your AI credits balance is too low to continue.")
  are a usage limit, never reply text: they go through `usage-limit` and the reset lookup, text before them is kept, and
  a split sentence is buffered (v1.0.46, PR #1130; UI R264). Codex's "application network permission was revoked" turn
  failure is kept as its own cause (`provider_access_denied`) with the fix "Check the provider's access for this account
  before continuing.", credentials and the recovery budget untouched (v1.0.49, PR #1133). Roadmap:
  `t-v2-provider-notices`.
- Turn boundaries (v1.0.47, PR #1131; UI R265): `text` may carry `beforePrompt` (Codex marks notifications buffered
  before its `turn/steer`); the server puts one delivery notice before reply text that arrives while the person's newer
  message is unconfirmed; at a successful natural boundary a steering harness gets every queued person message at once,
  in order, within the size and native-goal limits; the RPC drivers wait for a steer's acceptance before offering the
  next, and a refused steer and those after it wait in order; Muse drains an unrelated background turn and opens the
  person's input first. The state survives a swap (`swap_record`). Roadmap: `t-v2-turn-boundary-order`.
- Codex accounts may set `max_concurrent_turns` (2 to 1024) in `accounts.json`: every Nexus-managed Codex root and its
  children on that credential share one arrival-ordered queue on the Nexus server, slots are reserved before the app
  server starts and the admitted child allowance is passed to Codex, a new root waits when fewer than two slots are
  free, and an orphaned app server keeps its reservation until it exits; unset, nothing changes (v1.0.51, PR #1135).
  Roadmap: `t-v2-codex-account-budget`.
- v1.0.36–v1.0.43 driver fixes (Codex generated images staged under `<cwd>/incoming/generated/` as inline Markdown;
  Antigravity steer FIFO, parent-tool hold, sub-agent tracking, silent turns, overage credits, step `text-end`; Muse
  role defaults and sub-agent settling; Out of credits cleared on live progress) are rulings R244, R247, R249–R253,
  R255, R256, R259. Covered: `app/drivers/codex_images.cpp`, `app/drivers/adapters.{h,cpp}`,
  `app/drivers/wall_spec.cpp`, `app/drivers/sessions.cpp`.

**A9 Bus.**
- `nexus_bus_status` `show sessions` lists open tabs 32 a page (ID, AI, tab name, address), all AIs or one by `name`,
  paged with `after`; `nexus-<ai>-<id>` reaches one tab and `nexus-<ai>-*` every open tab of that AI; a stale or
  wrong-owner address is refused and never opens a tab; a message sent to a tab address carries
  "Reply address: nexus-<sender>-<id>" and a reply with its ID returns to the sending tab; an ordinary AI name still
  goes to the continuing conversation, its envelope byte-for-byte as before (v1.0.50, PR #1134). v2's bus has per-session
  addresses of its own (`app/bus/addressing.cpp`: `<ai>.<id>`, `<ai>-<slug>`) but not these forms, the wildcard or the
  listing. Roadmap: `t-v2-tab-addressing`.

## One thing, not repeated (audit, 2026-12-04)

Glenn, 2026-12-04: "What else should be one thing, and not repeated?" and "I have no problem if we defer the cleanup of
UI repeats to v2, as long as we capture them now and put in roadmap." Each repeat found in 1.x is a roadmap row
`v2-one-*` (task `t-v2-one-*`, its sites and config shape in the note), owned by the layer that makes it one thing:

- **Core layer 1 (platform):** one Apple notification centre and one click queue (`apple-notify`); beside it, CMake
  configure presets for CI (`presets`).
- **A8:** the driver twins end with the drivers in C++: result cap, house, memory, account, nova, tool check (`driver-twins`).
- **A11:** one anchored list menu with one gesture in two modes (`list-menu`); named surface styles in the view kit
  (`surfaces`); one client home load for every platform (`client-home`); one offscreen window test rig (`window-rig`).
- **A13:** one walk harness and trace writer, the shape Starlark trace events take (`walk-harness`).
- **S3:** one slash-command table read by both policies and switched on by op in C++ (`commands`); every person-facing
  sentence in `ui_text` (`ui-text`); every key through the bindings table (`bindings`); the menus' rows and the surface
  names are declared here.

The modals become one modal function with each modal a Starlark declaration (in progress on 1.x, 2026-12-04).

## For Glenn

1. **The two lists**, to settle as core's was.
2. **Core layer 4 and `pqc/pq-mosh`.** The security roadmap asks the link to move to AES-256 and a hybrid ML-KEM key
   exchange; the settled core list has AES-128-OCB. Recommendation: AES-256 under the same vendored OCB (BearSSL's
   `aes_ct64` takes 256-bit keys), the key carried by the ssh bootstrap, which runs `mlkem768x25519` once the fleet's
   ssh is post-quantum. It changes a settled core layer, so it is yours.
