# The driver protocol, version 1

People create tab sessions from the window with Command-N. The server treats the retired driver message `session-open` as an unknown kind and skips it.

nexus-server reaches each AI through a driver: a small program that sits between the server and one AI harness
(Claude, Codex and others). The server starts one driver process per session (a conversation with an AI, which
the server identifies by an id of its own) and talks to it over the driver's standard input and output. This page
is the whole contract a driver must keep. The reference code is `src/driver/protocol.h`;
`src/driver/scripted.cpp` is a driver that plays a script (`tests/driver/fake_driver.cpp` runs it as `nexus-fake-driver`; the Mock provider, `nexus server mock-driver`, plays its built-in script).

## Starting and ending

The server starts the driver with these arguments:

| argument | meaning |
|---|---|
| `--cwd <dir>` | the directory the harness works in; always given |
| `--resume <session id>` | resume this harness session (an id the driver reported in a `session` message); absent for a new session |
| `--limit cwd` | the AI is limited to its directory (`docs/accounts.md`, "limit"): the AI reads and writes only in `--cwd` (and what its harness needs to run); absent for an AI not limited. A driver that supports it lists `"limit"` in its hello's `features`; the server never relies on an unknown argument being refused, and ends a driver that does not list it. A driver that lists it but cannot enforce it here refuses to start with an `error` (code `other`), never runs unlimited |
| `--model <model>` | the session's model, given when it has one (absent: the harness's default). The harness starts on it, so a driver started again (a handover, a resume) changes no model after its start, which a harness may show in the conversation as the person's own switch. A later change comes as a `settings` line. A value the drivers file's line gives is replaced |
| `--effort <level>` | the session's effort, given when it has one, as `--model` |
| `--keep-out <dir>` | with `--limit cwd` only, once per directory of ais.json's `"limit_keeps_out"` (`docs/accounts.md`, "limit"): one more absolute directory the limited AI is kept out of, on top of the ones the driver always keeps out. It only adds. A driver refuses it without `--limit cwd`, and refuses a directory that is not absolute, is `/` or holds a wildcard character (`*`, `?`, `[`, `]`: Claude's sandbox reads its paths as patterns, so the Claude driver also refuses to start in a working directory or with a HOME holding one); an older driver refuses the argument it does not know, so it never runs weaker |
| `--memory-dir <dir>` | every driver, always given: the AI's own memory directory, the same on every account and in every directory it works in (`docs/accounts.md`, "Where an AI's memory lives"). The Claude driver gives it to Claude as its auto-memory directory; the RPC driver (Codex, Grok, Antigravity, Muse) gives its `MEMORY.md` in the startup text, at most 16 KiB (`docs/accounts.md`, "Memory on Codex, Grok, Antigravity and Muse"). Each lets the AI read and write it and nothing around it, makes nexus's own place for it (`~/.nexus/server/ais/<AI>/memory`) when missing, and refuses to start when a directory ais.json names is not there; a check reports it at the `definition` step and makes nothing. An older driver refuses the argument it does not know |
| `--no-memory` | every driver, in place of `--memory-dir`, for an AI whose memory is off (ais.json's `"memory": false`; `docs/one-home.md`, "No memory"; `docs/accounts.md`, "Memory off"): no memory directory is made, read, given or granted, and the harness's own memory is turned off where it has a switch. A driver refuses it beside `--memory-dir` |
| `--read-dir <dir>` | once per directory: one the AI reads and never writes, on every harness: an old home of a limited AI (`docs/one-home.md`, "Moving an AI in: old homes") or one of its `startup.readable_dirs` (nova-config; `docs/accounts.md`, "Writable project directories"). The RPC driver refuses one that is not an existing absolute directory or overlaps the home or a protected directory |
| `--max-subagents <n>` | every driver, always given: how many sub-agents the AI runs at once, 1 to 1024 (ais.json's `"max_subagents"`, 1024 unless it says; `docs/accounts.md`, "How many sub-agents an AI runs"). Each driver hands it to its harness by the harness's own setting, and reads it out in `nexus_health`: Claude `CLAUDE_CODE_MAX_CONCURRENT_SUBAGENTS=<n>` in its environment; Codex `-c agents.max_concurrent_threads_per_session=<n>` (the sub-agents, the root's own thread not counted); Grok `GROK_MAX_CONCURRENT_SUBAGENTS=<n>` in its environment; Muse `-c agents.execution_capacity=<min(n+1,64)>` (its capacity counts the root's own slot, clamped to Muse 1.4.25's hard 64-slot ceiling: up to 63 sub-agents + 1 root). Antigravity has no such setting: its driver takes the value, sets nothing and says so. The cases are `tests/driver/subagent_limit_cases.json`, answered by every driver. A driver refuses a value that is not a whole number from 1 to 1024 |
| `--no-sandbox` | the AI is ais.json's admin (`docs/accounts.md`, "admin"): the driver runs the harness and every tool it serves with no sandbox at all, under the login's own access. Never given with `--limit cwd`; a driver refuses it beside `--limit`, `--keep-out` or a grant, and an older driver refuses the argument it does not know, so nothing runs unsandboxed by accident |
| `--check` | the server's health check of the AI, given last and only to check: the driver does what its start does that reaches no model, no network service and nothing shared, writes `ready` or one `error` saying which step failed, and exits ([below](#checking-that-a-driver-can-start---check)). Never with `--resume`, `--model` or `--effort`; an older server never passes it |

When started through the [AI launcher](policy.md#ai-identity-at-startup), the driver also receives
`--startup-context-fd N`. It reads the UTF-8 standing instructions from this inherited descriptor, closes it,
and supplies them to every harness creation, including resume and recovery from a missing session ID.
A driver that cannot apply the context must refuse startup. The person's protocol messages retain their original text.

The optional `roadmap` field on the server's feature message names the absolute path to its packaged
`nexus-roadmap` helper. The Claude and RPC drivers expose `nexus_roadmap` to new and resumed
sessions when this field is present. Its `example` action returns starter S-expression data.
For `render` or `check`, pass the source text in `data`, the existing Markdown in `page`,
and any evidence files as a map of filenames to contents in `evidence`. The optional `source`
is the relative link from the page to the data. Omit `page` on the first render to get a starter
page. Check reports the changed areas on drift. The MCP call operates on supplied text. The AI
uses its existing project tools and permissions to read and save files.

The optional `cairn` and `cairnStore` fields supply the packaged helper and the private directory
for this nexus session. Drivers use this pair when exposing `nexus_cairn` over MCP. Use
`append` with a stable `entry` ID and `text`, `receipt` with the ID to recover the exact
text, `index` for recent IDs, and `search` with a keyword `query`; it also exposes `open`, `stats`,
`check`, `verify`, `document-search`, `self-talk`, `version`, and `import` (with optional `coverage`,
`exclude`, `exempt`, `files`, `frontmatter`, and `links`). An identical append
can be retried. Different text under the same ID returns a conflict. Search and index take
an optional `limit` (1–100, default 20). Resuming a nexus session reopens its store.

For an AI whose ais.json names `cairns` ([one-home.md](one-home.md), "Cairns come home"), `cairnStore` is that
directory, the AI's own nova-cairn store, and two more optional fields come with it: `cairnSession`, the
nova-cairn session this nexus session writes (`nexus-<session id>`, letters, digits, `.`, `_` and `-`, at most 128),
and `cairnPrevious`, the absolute directory of the session's old per-session store, read and never written. A
receipt or an index falls back to it, search covers the whole own store and it, and the `import` action copies its
notes into the session once, leaving and naming any whose ID is already there. A driver refuses `cairnSession`
without `cairn`, and `cairnPrevious` without `cairnSession`. An older driver skips both and writes the old store.
The server chooses the directory from the numeric nexus session ID for every driver launch.

The server advertises its bundled toolkit and sandbox using absolute `toolkit` and `sandbox` paths. Both drivers publish `nexus_tools`. Its help with no topic lists every family's verbs and the nexus_* tool that runs each; a topic it lacks is refused with the topics it has. Its catalog compares each upstream verb with its nexus entry point. Its help, schema and fleet show actions read bundled data. Its sandbox diagnostics run the installed sandbox with a fixed operation. See [the verb matrix](nova-tools.md).

The server advertises `nova`, the absolute path of its `nexus-nova` helper (`tools/nova`), and both drivers then publish the nova-tools commands as tools: `nexus_fleet` runs nova-fleet (`action` a verb or play, `args` the rest of its command line; every host change is a play), `nexus_go_cache_clean` runs nova-go-cache-clean, and with `sandbox` also advertised, `nexus_sandbox` runs that packaged nova-sandbox (`run` with `read`, `write`, `netDeny`, `netAllow`, `gpu`, `env`, `argv`, and an unbounded `timeoutSeconds` with default 10800 s, alongside `check`, `probe`, and `help`). Every AI may call every one. Through nexus_fleet every AI may run the calls that only read: `plays`, `show [<play|file>]`, `check [--runners <https URL>]`, `rented [--json]` and `help [<topic>]`; a play, `up`, `commit-guard`, or any other arguments (`--check`, `--diff`, `--inventory`, ansible-playbook's after `--`) need ais.json's admin mark or the exact `<ai> fleet.run` line in `<server-dir>/tool-grants`. The driver, never the AI, gives the helper the mark (`--admin`, for a driver started with `--no-sandbox`) and the server's `fleetStore` and `toolPrincipal`, whose parent holds the grants. The helper finds nova-fleet and nova-go-cache-clean beside itself (a pinned build staged with the server), else in the login's `~/.local/bin`, else on the PATH, never the nexus stand-ins, and gives the command only its own environment (HOME, PATH without the stand-ins, the locale, the ssh agent and `NOVA_*`). The result is `Exit N` and the command's output, an error when N is not 0, with the command's own messages and exit codes; a call the helper cannot run is one `nexus-nova:` line and exit 2. The output streams back as it comes, an MCP progress notification per line when the call carries a `progressToken`, and the result keeps the last 128 KiB. A call may run for three hours, as `nexus_reserve`'s run.

The optional `toolPrincipal` is the AI name resolved by the server for this session. The reserve helper checks the operator's `<server-dir>/tool-grants` on each `set`. Put one exact `<ai> reserve.set` pair on a line in this owner-only regular file (mode 0600). A new install grants nobody this capability. Removing a line revokes it for running sessions. Catalog discovery grants no authority. Every helper refuses a call that needs a capability the AI lacks in one line, the same for each (`tools/capabilities` `Refusal`): the capability, that the person or the AI marked admin in ais.json grants it, the exact `<ai> <capability>` line and the `tool-grants` file it goes in, and how to ask for it (`nexus_bus_send` to the admin AI, or the person in the AI's tab). Every other capability refusal ends with the same words, the way out: a repository or host credentials.json grants no access to (`credentials.star`, the change to `nexus-config/credentials.json` that grants it), a `nexus_registry` write (its `registry.<kind>.<op>` line), a grant taken away while a `nexus_config` call waited, and a secret of an account the AI is not linked to (the link in ais.json and the reload). The words are defined once, with a case for each site, in `tests/policy/refusal_cases.json`, and each site's code answers its cases (`tools/capabilities` `WayOut`, `credentials.star` `_way_out`, `src/accounts/way_out.h`).

The optional `sprint` and `sprintServices` fields bind `nexus_sprint` to the server's sprint, with `toolPrincipal`: the
absolute path of `nexus-sprint` (`tools/sprint`) and of the server's `services.json`. The helper runs `nova-sprint <verb>
<args> --as <toolPrincipal>` on the host the way the enabled service that runs `nova-sprint run` does (its nova-secrets
exec prefix, its environment and its directory), so the AI's sandbox holds no bus or store credential. It refuses an
`--as` of the AI's own in any spelling, a bare `--`, nova-sprint's internal modes and the service verbs (run, worker,
dash); any other verb of one to three lowercase words goes to nova-sprint, which refuses one it does not know, so a
verb nova-sprint adds needs no change in nexus. The driver adds to the helper's context `--admin` for ais.json's admin
(a driver started with `--no-sandbox`) and the AI's own directory (its `--cwd`): a host file an argument names (a
brief, a policy file, a dump, a backup directory, a local stream repository, or any argument starting with `/`, `~` or
`file:`) must be inside that directory, its links resolved and a relative path taken from it, unless the AI is the
admin. It returns nova-sprint's output with its exit status. It runs only the verb the AI asked for and never acts as
the AI without the AI asking: no sprint hook, no seat, no role (`models/SprintHook.tla`, `OnlyTheAIHooks`). The
hook the AI made is kept across a new bus hook: nova-sprint binds a sprint hook to the bus session it was made on, and
the server keeps the AI's bus hook, so each time a hook the server started claims the AI's name (nova-bus's `HOOK OK`:
a server restart, or a hook that ended and was started again) the server runs `nexus-sprint rehook <ai>
<services.json>`, which reads the AI's row (`show <ai>`) and, only when the AI hooked and has not unhooked since (a role
and a session), hooks it in again in that role; a row the AI unhooked or never hooked is left alone, and what it did is
in the server log (`models/SprintHook.tla`, `HookSurvivesRestart`). When nova-sprint refuses with "hook in first" for
this AI (it unhooked, or its new bus hook has not yet claimed its name, or the rehook was refused), the refusal is
returned with the call that fixes it, `nexus_sprint {"action":"hook","args":["--role","<role>"]}` with the role
nova-sprint has for the row, for the AI to make if it means to act; an unhook stays until the AI's own hook. A coordinator's verb refused that way for a worker's row is refused in words that name no worker's hook (its
`nova-sprint help` says `who: coordinator`); the work board's verbs (`work add`, `work done` and the rest) need no
sprint hook and take no file; and `identity` with no flags is read from `show`'s snapshot, which needs none.
`show` with no record (the current epoch's counts: streams, rows, cards and judgements by state) and `queue` (counts by
state and stream and the first 40 producers, whenever it has more than 40) return a summary of at most 16 KB unless the
call says `full: true`; the verbs run as
nova-sprint has them either way. nova-sprint runs with `NOVA_SPRINT_BUS_OWNER=nexus-server` beside `NOVA_SPRINT_AS`. nova-secrets
exec's own first line (`SECRETS EXEC STARTING ...`) is taken off the output and put on the helper's standard error,
and the driver writes it to the server log, never to the AI (`nexus_secrets exec` keeps reporting its own start and exit
lines to the AI, as that tool documents). nova-sprint's UNSEEN line (open judgements older than the policy's
`judgement_unseen`) keeps its count, but its fix, to run the bus hook under the harness's wake tool, is replaced by one
an AI in nexus can act on (`tools/sprint/unseen.go`): the server keeps its bus hook and shows it each NEEDS YOU as a
turn, so the judgements wait for its answer, listed by `nexus_sprint next` and answered by `nexus_sprint judge`.

The optional `reserve` and `reserveContext` fields bind `nexus_reserve` to one nexus
server and session. The tool coordinates cooperating jobs on that host. Call `acquire`
before starting work through the usual project tools. A `held` result includes the lease
token and expiry time. A `busy` result means retry later. Pass `exclusive: true` for a
benchmark that needs the whole pool. Repeating an acquire returns the current hold.
Use `renew` or `release` with `lease` set to `your_lease.lease` from the answer. These are the nexus server's own reservations: `nova-reserve` in a shell keeps the machine's separate pool, and the two do not exclude each other. A lease defaults to 15 minutes
and accepts 1–120 minutes per grant or renewal. An expired lease stops counting automatically,
even after a server restart. Jobs that outlive a lease must renew it while running.

`status` shows capacity, available slots and the caller's own lease. The server chooses
the owner. All sessions share one pool per nexus server directory. It starts with one slot.
An operator can set a different capacity by writing an integer (1–1024) to
`<server-dir>/reserve/capacity`. Lowering capacity preserves current reservations and
limits new grants. Only work that participates in the pool is coordinated.

The account the harness uses is chosen by the environment the server starts the driver with, never by the protocol.
The driver's standard error is free text for logs; the server shows none of it as conversation.

When its standard input ends, a driver stops the harness (and any turn it is running) and exits promptly, without
owing a `done` for an open turn. How the server ends a driver is the server's own business: it closes the driver's
standard input first, and ends a driver that does not exit.

## Checking that a driver can start (`--check`)

The server checks each configured AI without a session: it starts the AI's line from the drivers file exactly as a
session start does (the `--account` value bound to the AI's account, `--cwd` the instance's directory, `--limit cwd`
and each `--keep-out` when the AI is limited; never `--resume`, `--model` or `--effort`), appends `--check`, and gives
the driver `/dev/null` as its standard input. A driver that supports it lists `"check"` in its hello's `features`; the
hello is still the first line. A driver started through the AI launcher has the launcher do the same: with `--check`
among the arguments it resolves the AI's definition and home as a start does, publishes nothing, and starts the driver.

With `--check` the driver does everything its start does that reaches no model, no network service and nothing
shared, and stops at the first step that fails (a driver takes them in the order its start does):

| step (`check`) | what is checked |
|---|---|
| `arguments` | the arguments parse and are valid, as at a start |
| `definition` | the AI's definition: the launcher resolves it, and the driver reads and validates the startup context descriptor (`--startup-context-fd` or `--primary-context-fd`) exactly as at a start |
| `home` | the launcher can list the AI's home checkout |
| `cwd` | `--cwd` exists and can be listed |
| `limit` | with `--limit cwd`, the limit can be enforced on this machine (else the refusal a start gives) |
| `account` | the account's login is present, found the way a start finds it, with nothing refreshed and no service asked |
| `harness` | the harness program exists, is executable and starts: the driver runs it with no model (`<program> --version`, standard input closed, output discarded, a 10 second deadline), and it fails when the program cannot be spawned, is ended by a signal, exits other than 0, or misses the deadline. The Claude driver runs only the person's own Claude, the one `--claude` names, else (a drivers file from before setup wrote it) the server's configured `claude` or the one on the PATH or where its installers put it (it installs none): it fails this step when no Claude is named or found, when `--claude` is not absolute, when a verified account's `--auth-claude` names another Claude, and, reading the version `--claude <path> --version` prints, when it prints none or one older than 2.1.322, the version its walls were measured on; a start refuses the same, in the same words. For a verified account it then runs the credential helper's OAuth settings read on that Claude (`<--verified-helper> settings --claude <--auth-claude>`, the same 10 second deadline: the CLI's file read, no provider asked, no credential read; docs/secrets.md, "Renewing a Claude login") and fails this step when the helper exits 17 (`path` the Claude, `status` 17: nexus could not renew the login on it) or cannot run, is ended, exits otherwise or misses the deadline (`path` the helper), so a harness update to a Claude nexus cannot renew on is sent back (docs/harness-updates.md) |
| `commit` | the AI can commit in its own checkout, where the harness says how: when `--cwd` holds a `.git` directory, the Codex driver runs `codex sandbox` under the same permission profile as the AI's conversations to make and remove `.git/nexus-check.lock` (git takes `.git/index.lock` to commit); refused, the AI could not commit |
| `tools` | every tool the driver can list, with every binding on, has a schema every harness takes: arguments that are an object, and every `pattern` (and `patternProperties` key) one Go's regexp compiles, with no lookaround, atomic group, backreference or possessive quantifier. A harness builds its toolbox as a session opens, and one tool it refuses ends every session before its first turn (2026-12-01: Antigravity refused nexus_sprint's lookahead). The tools are listed in the driver's own process, nothing called or reached (rpc `nexus_rpc/tool_check.py`, Claude `drivers/claude/src/tool-check.ts`); `nexus-server install`'s canary runs this check from the new build (docs/builds.md, "The canary"). The full conformance is CI's (docs/ci-tiers.md, "Tool schemas") |
| `session` | only with `--check-provider`, where the harness starts a session with no model turn (Muse: `initialize`, `account/read`, then `session/start` in the account's room, as a turn starts it), that session started and left; a refusal is named in the harness's own words. The server passes `--check-provider` once per event that could change the answer, never on its recheck's clock (src/server/ai_readiness.h). This step alone lets the harness write its own state in the account's directory, as a turn's start does; no prompt is sent |

On success the driver writes `{"kind":"ready"}` and exits 0. A check runs without a model turn, a listener or input from stdin. Codex’s commit check creates and removes a temporary lock file. With `--check-provider`, the session check may also write the harness’s own state.

A failure is one `error` line, then exit 1: code `no-credential` for a missing login (with `"account"`, the account's
name), else `other`. Its `cause` says plainly what failed and its `fix` the one action that fixes it. A check's error
also carries fields saying what failed, which a reader that does not know them skips:

| field | meaning |
|---|---|
| `check` | the step that failed, one of the steps above |
| `path` | the path the step was about, where there is one: the directory, the harness program, the home |
| `errno` | the operating system's error for `path`, by its symbolic name (`"EPERM"`, `"EACCES"`, `"ENOENT"`); `"ETIMEDOUT"` for a harness past its deadline |
| `signal` | the number of the signal that ended the harness |
| `status` | the harness's exit status, when not 0 |

On macOS an `EPERM` from listing a directory (most often under `/Volumes`) is macOS privacy refusing the process; the
cause says so (`macOS privacy refused listing the working directory /Volumes/work/ai (Operation not permitted)`), and
the server adds where in System Settings to allow it.

```
< {"kind":"hello","protocol":1,"harness":"codex","features":["native-bus","limit","check"]}
< {"kind":"ready"}

< {"kind":"hello","protocol":1,"harness":"grok","features":["native-bus","limit","check"]}
< {"kind":"error","code":"other","cause":"The Grok program /opt/grok was ended by signal 9 when asked for its version.","fix":"Install a working Grok at /opt/grok, or correct --binary in this AI's line in the server's drivers file.","check":"harness","path":"/opt/grok","signal":9}
```

## Lines

- Each message is one JSON object on one line, UTF-8, ended by a newline (`\n`), in both directions. A line may end in
  CR LF; the CR is dropped. A line may not start with a byte-order mark.
- A driver flushes its output after every line, so each message reaches the server as it is written.
- A line is at most 1,048,576 bytes (1 MiB), not counting its newline (a CR before the newline counts). That holds any
  prompt a person types or pastes, while a driver's replies come in small pieces. A reader refuses a longer line as
  soon as it passes the limit, drops the rest of it up to its newline, and goes on with the next line; it never holds
  more than the limit of one line. A writer never writes one: a prompt too long is refused before it is sent.
- Every object has a `"kind"`, a non-empty string. The other fields depend on the kind (below).
- A field this version does not define is ignored. An object whose kind this version does not define is skipped. This
  is how later versions add to the protocol.
- An optional field may be absent or `null`; the two mean the same.
- Of duplicate keys in one object, the last wins (a later `null` makes the field absent).
- A malformed line is refused with its cause, and reading goes on with the next line: one that is not UTF-8 (including
  an encoded surrogate, an overlong form, or a `\u` escape of a lone surrogate such as `"\ud83d"`), not JSON, nested
  more than 1024 arrays and objects deep, not a single object, without a `"kind"`, or of a known kind with a required
  field missing or of the wrong type or value. The server refuses a driver's line and goes on, or not, as it
  chooses. A driver that refuses a line from the server ends (sequence rule 4).
- A **whole number** is a JSON number whose value, read as a double, has no fraction: `1`, `1.0` and `1e0` are all 1;
  `1.5` is refused. A **turn** is a whole number from 1 to 2^53 - 1, the largest a double holds exactly; so is a token
  count, from 0.
- Strings hold whole Unicode characters. A `text` delta never splits a character between two messages.

## Native peer messaging

A driver advertises `native-bus` in its hello and enables delivery when the server echoes that feature.
The `nexus_bus_send` MCP tool accepts `to`, a one-line `subject` (no control character: C0, DEL, C1, U+2028 or U+2029;
the driver and the server each refuse any other), a `body` and an optional `reply_to`. What the recipient is given of
the message is in docs/accounts.md, "What an AI is given of a message".
`to` is an AI of this nexus, by its name or as `nexus/<name>`, or an AI outside nexus in the sending AI's message
bus roster, which the server sends on the message bus as the sending AI and answers with the same `bus-result`
(docs/accounts.md, "AIs outside nexus"); a driver sends both the same way and never holds the bus password.
`reply_to` is a nexus id (`nx-<session>-<nonce>`) or a nova-bus id (`1796003830024-0`). A reply to a
nova-bus id goes back over the nova-bus with `--re` when the AI holds a bus sender grant, so it
threads where it came from; without one it is sent natively with the id at the head of the body.
The driver writes `bus-send` with those fields, the last `turn` the server sent it and a random
32-character lowercase hex `nonce`, and, for a timed message, `at` (a UTC time) or `in` (a duration): the server
holds it as a wake, to the sending AI or one other nexus AI, and delivers it as a turn at that time, never into an open
turn; its receipt says `Scheduled nw-<epoch>-<n> for <time>` ([Notes](notes.md)). With it, an optional `key` (a slug)
replaces a pending wake of the same AI and key; a `key` without `at`, `in` or `every` is refused. A server that
repeats timed messages lists `"repeat-wakes"` in its `server` features; to it alone a driver may add `every` (a
duration, 5m to 30d, with a `key`): a timer, first at `at` or `in` if given, else one `every` from now, then at each
whole `every` after its first time, the times missed while the AI was busy or the server down coming as one delivery
([Notes](notes.md), "Timers"). Its receipt says `Scheduled timer nw-<epoch>-<n> first at <time>, then every <d>`. A
driver refuses `every` without `key` before sending, and refuses `every` to a server without `repeat-wakes`, in words
that say to update nexus, since such a server would take the first time as a one-time wake. A driver sends `every` only to a server that
names the feature, so `kProtocolVersion` is unchanged. That turn may be done: a harness can begin a turn of its own with
no nexus turn open (Claude does, to deliver a background agent's result), and its sends are the
session's. The server takes a `bus-send` naming its open turn, or, with the driver idle, the last
turn it sent; it refuses one while a stop is written, while the driver starts or is being ended, and
for any other turn. The driver refuses locally after it ends, from a harness it has replaced, before
any turn, and while the open turn is being stopped. The server derives the sender from the driver
session. It answers with `bus-result` carrying the same nonce, a `receipt` on success or an `error` on
refusal. Retrying the same delivery with the original nonce returns the same receipt. A reply must
name a receipt held by the replying conversation and address the original sender. nexus delivers it to that sender’s original conversation. The server records the message and receipt together before it confirms delivery. The native path uses the existing driver connection and the nexus store. It requires no Redis instance, listener registration or separately installed hook.

## The ledger and presence (`ledger`)

A server that keeps each AI's ledger and presence (docs/coming-back.md) lists `"ledger"` in its `server`
features. A driver that sees it, with `native-bus` echoed, offers the AI two tools, `nexus_own` and `nexus_duty`, and writes each call as a
`ledger` line: `turn` (the last turn the server sent it, as `bus-send`), a random 32-character lowercase hex
`nonce`, `action` (`declare`, `release` or `list` for `nexus_own`; `duty` for `nexus_duty`) and, each
only when given, `id`, `what`, `until`, `how_to_stop`, `state` and `note` (strings). The server takes it as it
takes a `bus-send` (the same turns, the same refusals) and answers at once with `bus-result` carrying the same
nonce: the answer as `receipt`, or the refusal as `error`, in words. A driver of a server without the feature
answers the tool itself, saying the server keeps no ledger, and writes nothing.

```
> {"kind":"server","features":["native-bus","ledger"]}
< {"kind":"ledger","turn":3,"nonce":"0f3c…","action":"declare","what":"benchmark on macbook","until":"+2h","how_to_stop":"ssh macbook pkill -f bench"}
> {"kind":"bus-result","nonce":"0f3c…","receipt":"Declared own-1: benchmark on macbook. …"}
```

The server writes no line of its own for the ledger: the return summary an AI is owed after an interruption goes at
the head of the next turn's `send` prompt, never on a turn with `wake`, and only in a conversation the AI has
replied in (docs/coming-back.md).

## The house

Several tools ride the server's house path so an AI can inspect the build and versions running it, say when something grates, answer the questions nexus asks on a schedule, adjust client UI config, or speak through a bot account ([house.md](house.md)): `nexus_source`, `nexus_version`, `nexus_rough_edge`, `nexus_asked`, `nexus_ui`, and `nexus_discord` (`nexus_mail` and `nexus_bsky` use their own sibling `mail` and `bsky` message kinds below). Version stays 1: an older server never names any of this, and a driver offers each tool only once the `server` line names it.

The `server` line may carry, beside `features`:

| field | meaning |
|---|---|
| `source` | the absolute path of the running build's source folder (`source/` inside the build's folder: the tracked files of the checkout it was built from, and `NEXUS-SOURCE`); absent when the server runs from a build tree |
| `build` | the running build's hash; only with `source` |
| `version` | the nexus version, as `"0.2.17"`; carried in `server` only alongside `source` (while the `"version"` feature enables `nexus_version` unconditionally) |

A `source` that is not an absolute path, or a `build` or `version` that is not a string or comes without a `source`,
is a bad line: the driver refuses it (`protocol`) and exits, as for any other bad path in the line.

- **`nexus_source`** is offered when `source` is given, and is served by the driver itself, from that folder: the
  driver runs outside the AI's wall, so the wall needs no change and the reading costs the server nothing. Its actions
  are `about` (the build, the version, and from `<source>/NEXUS-SOURCE`, whose lines are `commit <sha>`,
  `changes none|uncommitted`, `version <x>` and `files <n>`, the commit, whether the checkout had changes, how many
  files, and "Start at docs/the-code-that-runs-you.md"), `list` (`path`; directories end in `/`), `read` (`path`,
  `offset` from 1, `limit` of at most 2000 lines, 400 when left out; numbered lines, and when cut, which lines were
  shown and the offset to read on from) and `grep` (`pattern`, a regular expression, and `path`, a file or directory
  to search under; at most 200 matches as `path:line: text`, each line cut at 300 characters; files over 4 MiB and
  binary files, a NUL in their first 8 KiB, are skipped and counted). Paths are relative to the repository root, empty
  for the root. A path that is absolute, holds `..`, or resolves (following links) outside the source folder is refused
  in one line saying why; so is a pattern the regular expression engine refuses, with the engine's message. No answer
  is longer than 1 MiB. Both drivers give the same answer to the same call, word for word, apart from that engine's
  message (`tests/driver/tool_cases.json`, `source`).
- **`nexus_rough_edge`** (`report`, the default: `did`, `happened`, `expected`, each at most 4096 bytes, and
  `how_often`, one of `once`, `sometimes`, `often`, `always`; or `mine`) and **`nexus_asked`** (`show`; or `answer`:
  `round`, matching `^[0-9]{4}-[0-9]{2}-[0-9]{2}(-[0-9]+)?$`, and at least one of `good`, `comfortable` and `love`,
  each at most 16384 bytes) are offered when `features` names `"house"`. The driver checks those sizes and the round
  itself, so the AI is told at once and nothing is sent. Each call writes one `house` line:

  | field | meaning |
  |---|---|
  | `turn` | the last turn the server sent, as for `bus-send` (above): a call from a turn the harness began itself is the session's |
  | `nonce` | 32 lowercase hex characters, random |
  | `action` | `edge` (report), `edges` (mine), `asked` (show), `answer`, `ui`, `version` (`nexus_version`) or `discord` (`nexus_discord`) |
  | `did`, `happened`, `expected`, `often` | with `edge`: the report's words; `often` is `how_often`, left out when the AI gave none (the server reads `once`) |
  | `round`, `good`, `comfortable`, `love` | with `answer`: the round and the answers given; an answer not given is left out |

  The server answers each `house` line with one `bus-result` carrying the same nonce: `receipt`, the text the AI is
  shown (an edge's receipt, the edges, the open round, an answer's receipt, `version`, or `discord` results), or
  `error`, shown as the tool's error.
  The driver waits for it as for a `bus-send` (30 seconds; `nexus_discord` allows the server's outbound call plus
  its cap), and refuses locally after it ends, from a harness it has replaced, before any turn, while the open turn
  is being stopped, and on a server that did not name the needed feature (`"house"`, `"ui"`, `"version"` or
  `"discord"`). The server adds who the AI is, its harness, the build and the time; the driver never writes them.
- **`nexus_version`** takes no arguments and sends a `house` line with `action: "version"` when `features` names
  `"version"` (enabled unconditionally by `nexus-server`, even without `source`).
- **`nexus_discord`** runs `action: "discord"` with `verb` one of `guilds`, `channels`, `read`, `send`, `reply` or
  `react` when `features` names `"discord"` (caps: `text` at most 2000 characters, `emoji` at most 128 bytes,
  `limit` 1..50 defaulting to 20; cross-AI credential or bot selectors refused). See [house.md](house.md).

## Pasted images

A prompt can name images the person pasted: the window uploads each before it sends the prompt, and the prompt holds
its path relative to `--cwd`, `incoming/<24 lowercase hex digits>/<name>` (docs/policy.md). The protocol carries the
path alone, never the bytes. A driver whose harness takes images reads each such path the prompt (or a steer) names,
from inside the real `--cwd` only (not through a symlink, a regular file of one name), and gives each that is a PNG,
JPEG, GIF or WebP by its magic bytes to the harness as an image with the prompt, keeping the path in the prompt's text.

A large image is never refused for its size (Glenn, 2026-12-09: "I need to be able to paste large images!"). One past
the limits is scaled down, in memory, to fit every limit that applies, and the scaled copy is given; the file stays
the original, and the prompt's text tells the AI it saw a scaled copy, of what size. The limits: 2000 pixels a side
(the API's limit for each image once a request holds more than 20 images, which a long conversation reaches; Claude
Code scales its own pastes to it), 3.75 MiB an image (5 MB of base64), and a prompt's images together within 16 MiB,
each image's share of it its budget, so a prompt of 20 images stays well inside the API's 32 MB a request. A PNG,
GIF or WebP is scaled to a PNG at 2000 a side; one still too large is tried as a JPEG at that side, then smaller until
it fits; a JPEG stays a JPEG. The scaling is the machine's own image tool's: sips on macOS, else ImageMagick (`magick`
or `convert`); the Claude driver also scales a PNG in TypeScript alone, and the rpc drivers use Pillow when it is
installed. The tool reads a copy in a folder of the driver's own, never the AI's file.

One the driver does not give (damaged, one no tool on the machine can read or scale, past the 32 MiB a paste may be,
past the 20 a prompt gives, or a harness that takes none) it names in the prompt's text with the reason, and tells
the person with an `error` without a `turn` (code `other`), which the server shows as a notice (`image_not_seen`).
The reference drivers are `drivers/claude/src/images.ts` (with `png.ts`) and `drivers/rpc/nexus_rpc/image_fit.py`
(read by `backends.py`). Nothing in the protocol changes, and the version stays 1.

Muse receives the same MSP image parts on `turn/start` and `turn/steer`. Each part carries `mediaType`,
`base64Data`, `width` and `height`. Its session tools speak MCP instead. An image in a tool result stays in
`content` as an image block with `mimeType` and `data`. The answer limit applies to the surrounding text,
and a reconnect notice follows the blocks. The driver never interprets a path in tool output as a paste.

## Server to driver

| kind | fields | meaning |
|---|---|---|
| `send` | `turn` (required), `prompt` (string, required), `wake` or `goalCommand` (`true`, optional), `peer` (`true`, optional) | a prompt; opens turn `turn`. `wake` when the turn opens for the driver's own `wake` (below, "Waking the AI"): its prompt is the wake's. `peer` when the turn opens for another AI's message (peer talk, docs/peer-talk.md, as the server decides it), which may end with no text; a field an older driver skips |
| `stop` | `turn` (required) | stop turn `turn`, if it is the open turn |
| `settings` | `model` (non-empty string, optional), `effort` (non-empty string, optional); at least one | the model and effort for the turns that follow |
| `server` | `features` (array of strings, required), `source`, `build`, `version` (strings, optional: above, "The house") | what this server takes beyond version 1, written once, right after the driver's `hello` and before any `send`: `"secrets"` means it takes `ask-secret` (docs/secrets.md); `"house"` means it takes `house` (above, "The house"); `"ui"` means it takes `house` with action `"ui"` (nexus_ui, docs/ui-configuration.md); `"version"` means it takes `house` with action `"version"` (nexus_version, [house.md](house.md)); `"discord"` means it takes `house` with action `"discord"` (nexus_discord); `"mail"` means it takes `mail` (nexus_mail); `"bsky"` means it takes `bsky` (nexus_bsky). A driver that does not know the kind skips it (rule 8) and never asks. |
| `steer` | `turn` (required), `id` (whole number from 1, required), `text` (string, required), `goalCommand` (`true`, optional) | a message from the person into the open turn `turn`, taken in after the tool calls running, before the next model call; written only to a driver whose hello names `"steer"` (below, "Steering a turn") |
| `follow-up` | `turn` (required), `id` (whole number from 1, required), `text` (string, required) | a message from the person into the open turn `turn`, taken in only when the turn would otherwise settle; written only to a driver whose hello names `"follow-up"` (below) |
| `secret` | `ask` (whole number from 1, required), `outcome` (required: `"stored"` or `"refused"`), `reason` (non-empty string, required with `refused`: `"busy"`, `"no-client"`, `"cancelled"`, `"timeout"` or `"malformed"`; servers before the one-chance rule also sent `"unwritable"`, and `"unconfirmed"` with `stored`, and a driver still reads them) | the one answer to the driver's `ask-secret` numbered `ask`; never the value. `stored` is written only once the value is in its file and the file is durable: a value whose file cannot be written yet is held by the server and written again until it is (docs/secrets.md, "One chance"), so the answer may come long after the paste. `malformed` means what was pasted was not one token (the person is told why); the AI may ask again. |

The server marks a Codex native goal command with `goalCommand: true` after its command policy accepts the person's
`/goal`. Unmarked sends and steers remain ordinary input even when they contain those same words. The driver reports
the resulting thread state in a `goal` line. A Codex turn started by the goal uses the same numbered output stream
as other work. A subsequent native turn wakes the server through the existing driver protocol. A held command
retains its marker on both ordinary delivery and take-queue steering. The server joins only adjacent ordinary prompts.

`settings` came into version 1 after it was first written. A driver that does not know it skips it, as any unknown kind
(sequence rule 8), so the version stays 1; a server that needs to know whether a driver honours it asks of the driver's
harness, not of the version. Its values are the harness's own names (for Claude a model id or alias, and an effort of
`low`, `medium`, `high`, `xhigh` or `max`). A field left out stays as it was. It may come at any time after the driver
starts, a turn open or not, and applies from the next `send` on: a turn never changes model or effort halfway. A value
the harness does not take is answered by an `error` without a turn (code `other` for a value it does not have,
`harness` when the harness refuses it), and the setting stays as it was.

The server numbers turns from 1 for each session, strictly increasing and never reused, across restarts of the driver: a
driver that has just started may see its first `send` with any turn number. A driver checks the order: each `send`'s
turn must be greater than the last turn that driver process saw.

The server writes each prompt to a driver at most once and never sends it again. If a driver exits while a turn is
open, the server ends that turn itself and marks it as cut short: whether the harness took the prompt, or finished its
reply, is unknown, and the person decides whether to send it again. Nothing of this is a transcript item: the server logs the
cut and its cause (Glenn, 2026-11-29: "Hide these. they don't really add value to me. they are just noise.").

## Driver to server

| kind | fields | meaning |
|---|---|---|
| `hello` | `protocol` (whole number, required: 1), `harness` (non-empty string, required, as `"claude"`), `features` (array of strings, optional) | the first line, always. `features` lists what the driver supports beyond version 1: `"limit"` means it keeps the AI to its directory under `--limit cwd`. The server ends a driver started with `--limit cwd` whose hello does not list `"limit"`, before any `send`, and tells the session why. `"steer"`, `"follow-up"` and `"settled"` are steering (below); a driver that names `"steer"` or `"follow-up"` names `"settled"` too, and the server ends one that does not. A feature the server does not know is skipped |
| `credential` | `billing` (required: `"subscription"`, `"api-key"` or `"none"`), `plan` (string, optional: the plan's name as the harness reports it) | which credential the harness is using |
| `session` | `id` (required: 1 to 256 bytes of printable ASCII, no spaces, not starting with `-`) | the harness's session id: what the server passes as `--resume` when it starts the driver again |
| `text` | `turn`, `delta` (string, required) | a piece of the turn's current text block, appended to it |
| `text-end` | `turn` | the turn's current text block is complete |
| `tool` | `turn`, `name` (non-empty string, required), `summary` (string, required) | the AI started using a tool; the summary says what it does, in one line |
| `done` | `turn`, `outcome` (required: `"ok"`, `"stopped"` or `"error"`), `session_cost_usd` (finite number, zero or more, optional), `usage` (object, optional) | the turn has ended |
| `error` | `cause` (non-empty string, required), `fix` (non-empty string, required: what a person does about it), `turn` (optional), `code` (string, optional), `resets_at` (whole number from 1, optional) | something went wrong |
| `queue` | `turn` (required), `steer` (array of ids, required), `follow_up` (array of ids, required) | the driver's whole queue for turn `turn`: the ids of the steers and of the follow-ups it took and has not yet given its harness, oldest first; written after every change of either list, never a diff (below) |
| `settled` | `turn` (required), `aborted` (`true` or `false`, required) | turn `turn` has no automatic work left; written once, just before its `done`, by a driver whose hello names `"settled"`; `aborted` when a stop ended it (below) |
| `goal` | `state` (required: `"set"`, `"cleared"` or `"refused"`), `text` (string, required with `set`: the goal as the harness holds it), `cause` (string, optional: the harness's own words with `refused`) | what the harness said of its own goal, at any time, in a turn or not: set, cleared (by its clear command, or met), or not taken. The server shows a native goal only from `set` and stops showing it only on `cleared` (docs/goals.md, "Per harness"). The Codex driver reads the current thread’s native objective and publishes changes from goal RPC responses and notifications. Only an active objective gives `set`. The Claude driver writes it from Claude Code's answer to its `/goal` command (`local_command_output` "Goal set: ...", "Goal cleared: ...", "No goal set"; `active_goal` null when met), and `refused` when Claude answers anything else, or ends the turn that carried the command without answering it. The rpc driver writes it for Grok from `_x.ai/session_notification` `goal_updated`: `set` with the objective when status is `active` or `user_paused`, and `cleared` when status is `cleared` or `complete`. Status `budget_limited`, a status answer, and the typed prompt write no line. A server that does not know the kind skips it. |
| `wake` | `prompt` (non-empty string, required) | the harness has work for the AI with no turn open: sub-agents that outlived the last turn have finished. The server opens the next turn for it (below, "Waking the AI") |
| `ask-secret` | `ask` (whole number from 1, required: the driver's own number, unique within its process), `account` (non-empty string, required), `what` (non-empty string, required: a file the account's provider documents, as `"oauth-token"`), `why` (string, required: one line, no control characters, at most 200 bytes) | ask the person, in nexus's window, for a secret for the account (docs/secrets.md); written only after a `server` line naming `"secrets"`, while a turn is open, with no other ask of the driver's unanswered. Both drivers write it from the AI's `nexus_ask_secret` tool: the Claude driver's and the rpc driver's for every other harness (`drivers/rpc/nexus_rpc/secret_tool.py`, `models/RpcAskSecret.tla`). The server answers with one `secret` line; an ask it cannot take (an account not set up, a file not documented, a `why` past its limit) is refused as a malformed line: no request is made and, as for any line the server refuses, the driver is ended. |
| `house` | `turn` (required), `nonce` (32 lowercase hex characters, required), `action` (required: `"edge"`, `"edges"`, `"asked"`, `"answer"`, `"ui"`, `"version"` or `"discord"`), `did`, `happened`, `expected`, `often`, `round`, `good`, `comfortable`, `love`, `verb`, `key`, `value`, `who`, `guild_id`, `channel_id`, `message_id`, `text`, `emoji` (strings, optional), `limit` (integer, optional) | a call of `nexus_rough_edge` or `nexus_asked` (above, "The house"), written only after a `server` line naming `"house"`; or, with action `"ui"` and `verb`, `key`, `value` and `who`, a call of `nexus_ui` (docs/ui-configuration.md), written only after a `server` line naming `"ui"`; or, with action `"version"`, `nexus_version` (when `"version"` is named); or, with action `"discord"` and `verb` (`guilds`, `channels`, `read`, `send`, `reply`, `react`), a server-brokered `nexus_discord` call (when `"discord"` is named). The server answers with one `bus-result` with the same nonce. |
| `mail` | `turn` (required), `nonce` (32 lowercase hex characters, required), `action` (required: `"list"`, `"read"`, `"send"` or `"reply"`), `folder`, `uid`, `subject`, `body` (strings, optional), `to` (array of email strings, optional), `limit` (whole number, optional) | a server-brokered `nexus_mail` call over the calling AI's own Mox mailbox (`src/server/mail_call.cpp`), written only after a `server` line naming `"mail"`. Cross-AI credential or mailbox naming is refused; the server resolves credentials from `nexus-config/credentials.json` and answers with one `bus-result` with the same nonce. |
| `bsky` | `turn` (required), `nonce` (32 lowercase hex characters, required), `action` (required: `"timeline"`, `"notifications"`, `"post"`, `"reply"` or `"follow"`), `text`, `uri`, `cid`, `actor` (strings, optional), `limit` (whole number, optional) | a server-brokered `nexus_bsky` AT Protocol call over the calling AI's own Bluesky handle (`src/server/bsky_call.cpp`), written only after a `server` line naming `"bsky"`. Cross-AI credential naming is refused; the server resolves credentials from `nexus-config/credentials.json` and answers with one `bus-result` with the same nonce. |
| `compaction` | `phase` (required: `"start"` or `"end"`; any other phase reads as an unknown kind and is skipped), `ok` (`true` or `false`, required with `end`) | the harness started or ended compacting the AI's context, in a turn or with none open (below, "Compaction") |
| `name` | `text` (string, required; empty: the harness holds no name for the session now) | the harness's own name for its session, when it changed: in a turn or with none open; it names no turn (below, "The session's name") |

`turn` is required wherever the table names it without saying optional.

A tool's `name` and `summary` hold no control characters (U+0000 to U+001F, U+007F to U+009F, which take in tab, CR,
LF and U+0085) and no line or paragraph separator (U+2028, U+2029). A `tool` is written when the tool starts.

`session_cost_usd` is the harness's own running estimate of what the whole session has cost so far, in US dollars,
not the cost of this turn; a harness that gives none leaves it out. `usage` holds token counts the harness reported
with the turn's result, each an optional whole number: `input_tokens`, `output_tokens`, `cache_read_tokens`,
`cache_write_tokens`. `input_tokens` is the input not read from or written to a cache, as Claude counts it; a driver
whose harness counts the cached input inside its input subtracts it. Each driver reports what its harness gives and
nothing else: Claude its result's usage and cost; Codex the sum of the turn's `thread/tokenUsage/updated` `last`
counts on its own thread, and no cost; Muse the sum of the turn's `session/tokenUsage` (its `promptTokens` less the
cache reads and writes), and as the session's cost its cumulative `cost.usd` when `partial` is false; Antigravity its
prompt result's `usage`, Grok its prompt result's `_meta.usage` (a turn Grok began itself, its `turn_completed`
usage), and either the cost of an ACP `usage_update` in USD when one carries it.

An error's `code` is one of these; an absent code, or one this version does not define, reads as `other`:

| code | meaning |
|---|---|
| `protocol` | a rule of this protocol was broken (by the server, when a driver says so) |
| `no-credential` | the harness has no credential it can use; the driver ends the open turn, if any, with this error (with the turn) and `done` outcome `error`, then exits |
| `session-not-found` | the harness does not know the `--resume` id, at start or once the first turn begins; a notice, after which the driver carries on in a new session (sequence rule 10) |
| `harness` | the harness itself failed |
| `unreachable` | the harness could not reach its provider, so its login could not be checked: a harness that answers "authentication required" with a network cause beside it (a DNS lookup that failed, a refused connection, Antigravity's "token may still be valid", or a sign-in host that does not answer the driver's own probe; drivers/rpc/nexus_rpc/reach.py, drivers/claude/src/reach.ts). Never a missing credential: the driver keeps the account's login and receipt and does not exit, and the server shows "can't reach" the provider (the health check, the log, a red cursor) and retries the turn as it does any harness failure (its recoveries, with their backoff), never "not signed in" |
| `rate-limit` | the provider throttled or was overloaded, after the harness's own retries. The server does not try the turn again and owes no recovery: one log line and a red cursor, and the AI waits for the person's next prompt. A driver writes it only when the harness said so (Claude's `rate_limit` or an overloaded error; HTTP 429, 503 or 529, Codex's rateLimitExceeded or serverOverloaded, Grok's RPC limit kinds or rate_limited prompt result, Muse's terminal modelError after its last turn/retryScheduled in that turn reported HTTP 429, 503 or 529 with no intervening item progress or token usage, or Antigravity's gateway throttle or capacity refusal excluding per-model quota). With `resets_at`, when the provider said to come back, in Unix seconds (Claude's rejected rate limit window's own reset time, never a guess): until then the server sends the account nothing the person did not ask for (a wake, a bus message, a goal reminder, a recovery), with no bubble and nothing in the transcript, and sends what it held once the time passes; the person's own prompt goes. |
| `usage-limit` | the account exhausted its included subscription usage. The server applies the session’s account-selection policy. With `resets_at`, when the harness said the usage comes back, in Unix seconds; a driver writes it only from the harness's own reset time, never a guess: the failure's own (Claude's rejected rate limit window, else the time Claude's rate_limit message names in words with its zone; Muse's `quota.resetsAtMs`), else the usage the turn read (Codex's used-up rate limit window, Muse's used-up usage window, Grok's used-up billing period's end), else one query of the harness's usage read (Muse `usage/read`, Codex `account/rateLimits/read`, Grok `_x.ai/billing`), made once while the account is out and not again until a turn of it is answered (v2 asks Grok again for a later refusal unless the last answer said the credits are used up until a time still ahead: `app/drivers/grok_billing.cpp`) (Glenn, 2026-12-01: "You can add a load if you have something you can QUERY to get it (once)"). Antigravity reports no quota over ACP; its account's limit comes as its own notice, "Individual quota reached. Please upgrade your subscription to increase your limits. Resets in 1h29m53s.", and the wait it names, read against the time now, is the reset time (none when it names none). Antigravity also reports “Your AI credits balance is too low to continue.” When the notice omits a reset, v2 keeps no reset time (it makes no Cloud Code quota query for the refusal; v1's `antigravity_reset_query`, `drivers/rpc/nexus_rpc/backends.py:668`, is not ported): the session is out with no reset, and the queue is held until the person's next prompt (which opens directly and is the check) or a change of account. Unlike v1, which retried such a failed prompt at once, v2 parks it for every harness: it waits, shown in the queue with the Out of credits bubble, and goes with the person's next prompt, which puts less load on the provider (`app/drivers/sessions.cpp`, `drain_queue_internal`'s `driver_down` gate, also on the poll path). Either notice comes as the turn's reply text, and is never text in the transcript: the whole notice, exactly, as one piece of reply (`backends.QUOTA_NOTICES`) ends the turn as this usage-limit, as Claude's refusal does. Reply text is the model's to write, so nothing else in it is ever a limit: a phrase such as "Out of credits.", or the notice with anything around it, is said as it is and marks no account out. Every driver answers the shared cases of `tests/driver/quota_cases.json`. When no account can take the work the AI is out of credits: the window shows one "Out of credits" bubble, with "Resets at" the time when there is one (docs/policy.md, "Out of credits"). |
| `account-verification` | the provider wants the account verified in a browser before it serves it: an account's state, like a missing login, never the harness failing. The server retries nothing (every turn fails the same way until the person verifies it), marks no account signed out or out of credits, and keeps the session red until a turn works; the person's next prompt goes as ever. A driver writes it only when the harness said so: Antigravity's reply notice "⚠ Verification Required" (agy 1.5.x), or a failure carrying Google's 403 PERMISSION_DENIED reason `VALIDATION_REQUIRED`. Before the error the driver writes the turn's text, which is the only place the person is told: why the AI does not answer, what to do, and Google's own "Verify your account" link (its `validation_url`, from the harness's words or from the account's Cloud Code answer, https and google.com only). That link carries a one-time sign-in token, so it is never in the error's cause or fix, which reach the server's log and `who`, nor on the driver's stderr (`backends.account_verification`, `tell_verification`; `drivers/rpc/test_antigravity_verify.py`, fixtures/antigravity-validation-required.json). |
| `model-limit` | Claude reported a Fable-specific limit on this turn. The server can offer the person a choice of account or model. |
| `other` | anything else |

Every message that belongs to a turn carries that turn's number, so the server can drop messages from a turn it no
longer waits for (after a restart of either side).

A turn may end cleanly with `done` (`outcome: "ok"`) without writing any `text` block (for example, on a wake or peer
bus turn where the AI has nothing to say, or after tool calls complete the work silently). On Antigravity, an ACP
`"model output must contain either output text or tool calls"` prompt error is translated to a clean `"ok"` completion
(preserving reported usage) when the turn is a wake or peer turn (the `send`'s `wake` or `peer`, else the prompt's own
first line; a return summary or a notice ahead of a peer message hid it from the words alone, rough edge 27) or has
already run a tool call, and remains a
`harness` error only on a direct human prompt that produced neither tool calls nor text. When the supervisor seals a
standalone, non-continued text block (`!cut && !continuing_`) whose gathered characters are solely ASCII whitespace
(`' '`, `'\t'`, `'\n'`, `'\r'`), it drops that empty block without emitting a transcript reply; cut or continuing
streaming pieces keep their whitespace verbatim so split replies never lose spaces.

## Steering a turn

A person may write into a turn while it runs, as in pi's RPC mode (pi.dev, MIT), whose steer, follow-up, queue
update and settled events these follow: a **steer** says "change course now", a **follow-up** says "and after that,
this". Each driver says in its hello which it can do with its own harness; the server writes a kind only to a driver
that named it, and never relies on a driver skipping it. A driver that names neither keeps working exactly as before:
the person's message waits as the next prompt.

- **Ids.** The server numbers each steer and follow-up it writes with an `id` of its own, from 1, strictly increasing
  within the driver's process (across turns). A queue names messages by these ids, never by their text, so that a
  queue line stays small.
- **Turn numbers.** A steer or follow-up carries the number of the open turn it goes into, and consumes no turn
  number: what the harness does with it is part of that turn, and every message it writes carries that turn's number.
- **When it goes in.** A steer goes in at the next tool-call boundary (the tool calls the model asked for are done,
  before its next call), or at the end of a model run: every steer pending goes in together. On Antigravity, where a
  steer into a sub-agent turn is a `session/prompt` of its own and sending a concurrent `session/prompt` while one is
  actively generating cancels the in-flight prompt, the driver serializes steers strictly FIFO one at a time, sending
  the next `session/prompt` only after the currently open prompt finishes its foreground model/tool step and parks
  waiting on background sub-agents (or after the turn completes). A follow-up goes in only
  at the end of a model run with no tool calls and no steer pending, one per model run, oldest first. Each goes to the
  harness at most once.
- **The queue.** The driver writes `queue` after every change of its queue, with both lists whole: when it takes a
  steer or follow-up, and when its harness takes one in. An id leaves the queue only when the harness takes it in, so
  the server knows from the reports which were taken in. Each list is oldest first, so its ids go up; at most 64 a
  list (a turn holds no more than 64 the harness has not taken in).
- **Settled.** The end of one model run is not the end of the turn while a retry, a compaction, a steer or a
  follow-up can follow it. A driver that names `"settled"` writes `settled` once a turn has nothing pending and nothing
  automatic left, and then the turn's `done`; nothing of the turn comes between them, and no `queue` after `settled`.
  A `stop` of the open turn settles it at once, `aborted`, with its queue left as it was: what that queue held was never
  given to the harness. A driver that names it writes `settled` before every `done`, steered or not.
- **`settled` and `done`.** `done` stays the last message of its turn and the one that closes it: sequence rule 3 is
  unchanged, and the server writes the next `send` only after the open turn's `done`. `settled` is the driver's
  statement that the turn's queue is final, so a server that reads `done` without `settled` from a driver that named
  it ends the driver.
- **Crossing the end.** The server writes a steer or follow-up only while the turn is open and it has read neither
  `settled` nor `done` for it, and not after a stop. One can still cross the turn's end on the way: a driver ignores a
  steer or follow-up for a turn that is not open, or that it has settled, and answers it with nothing, as it does a
  stray `stop`. At the turn's `done` the server takes every message it wrote into the turn that the driver never took
  in (never queued, or still in the last queue) and puts it first among the waiting prompts, in the order written:
  each is the next turn's prompt, so nothing the person wrote is lost while the driver lives. If the driver exits with
  the turn open, what it had not taken in is cut with the turn, said in the server log only (never in the conversation), and never
  written again.
- **No waiting limit.** Any number of prompts may wait for the AI, of any total size: a message the person writes is
  never refused for how many wait or how large they are together, only when it alone is past the text limit. The
  open turn holds at most 64 steers and follow-ups its harness has not taken in (the most a `queue` line names); one
  taken in makes room for the next, so a long turn takes any number. Past that a steer or follow-up waits for the next
  turn as a prompt, and what the server gives back at a turn's `done` goes first among the waiting prompts, whole.
- **Refused.** A steer or follow-up to a driver whose hello did not name the kind, for a turn the driver never opened
  (above the last `send`), or whose `id` is not above the last, is the server's bug: the driver refuses the line (rule
  4), carrying its `turn`. A `queue` or `settled` from a driver that did not name it, for a turn that is not open, a
  `queue` naming an id the server did not write into the turn as that kind or one the harness already took in, a
  second `settled`, anything of the turn but its `done` after `settled`, and a `done` before `settled` are the
  driver's: the server ends it.

The rpc driver (drivers/rpc) names `"steer"` and `"settled"` for Codex, Muse, Grok and Antigravity, and writes each
steer into the harness's running turn at once by the harness's own method, stopping nothing, so the harness's
sub-agents run on: Codex and Muse `turn/steer` naming the running turn; Grok `_x.ai/interject`, which needs no
feature flag; Antigravity a second `session/prompt` while one runs, which it answers in the running turn, its
sub-agent's tool call running on (drivers/rpc/fixtures, recorded on mini-m5). A steer the harness takes in leaves the
queue the driver reports. Antigravity runs the prompts written to it in order: it answers the prompt that runs when
another comes, and runs the new one at once, whose own answer comes, while a sub-agent runs, only when the sub-agent
ends. So the driver writes each steer into the turn for as long as any prompt of it is unanswered, after the turn's own
prompt is answered too, and a steer leaves the queue when every prompt ahead of it is answered, which is when agy runs
it (2026-12-02: messages held 59 and 22 minutes behind running sub-agents; models/TurnStop.tla Queues,
NotHeldBehindAgents). One it refuses (Codex "no active turn to steer", Muse `already_terminal`: its turn had just
ended) stays queued; the driver ends the turn only once the harness has answered every steer written into it, and the
server makes what the harness did not take in the next turn's prompt, started at once (models/TurnStop.tla Steer,
Accept, Refuse, DeliveredOnce, KeepsAgents). drivers/rpc/turn_walk.py binds the driver to it by a trace check
(models/TurnStopTrace.tla).

The Claude driver names `"steer"` and `"settled"`: it pushes each steer into the query at once, as a user message with
a uuid, once the turn's own prompt is in. Claude Code takes it in at the next tool boundary, folded into the running
turn ("The user sent a new message while you were working"), or, with none left, runs it right after the turn's
result as a second run of the same turn; it says which with a `command_lifecycle` `started` for that uuid, and the
driver then reports the queue without it. A result that leaves a steer read but not taken in does not close the turn:
the run Claude starts for it is part of the turn, and the turn's `done` follows that run's result. Nothing is stopped
for a steer, so background agents and shells run on (fixtures/claude-2.1.322-steer-fold.jsonl,
-steer-boundary.jsonl). At the `done` the queue is final: a steer the query never read is taken back and stays in the
queue, so the server gives it back; one it read is taken, since Claude runs it next even after an interrupt (its
receipt lists it as `still_queued`), as a turn of its own that wakes the AI. A stop still interrupts the turn, and
Claude Code ends its background agents on an interrupt (fixtures/claude-2.1.322-interrupt-agent.jsonl).

These came into version 1 as kinds an older reader skips (rule 8), offered only to a driver that names them, so the
version stays 1: an older driver never names them and is never written them, and an older server skips the `queue`
and `settled` of a newer driver, whose `done` still closes each turn. `models/Steering.tla` is the model, bound to the
server's supervisor and to the driver's side (`src/driver/steering.h`, which the fake driver plays) by
`tests/driver/steering_walk.cpp`.

## Waking the AI

Nothing depends on an AI or a person remembering to wait or check back: the system wakes them (Glenn, 2026-11-29:
"yes this is very good because nobody has to remember", "Everybody should have this."). A sub-agent the AI starts
keeps running after the AI's turn ends, the AI shows working while one runs (`child-agents`, above), and when they
finish their results reach the AI as a new turn of their own.

- **The host stays up.** A driver whose harness runs sub-agents keeps the harness's process after a turn that ends
  with one still running, reads it between turns (approving the sub-agents' tool calls as in a turn, and counting
  them), and runs the next turn on it. Only a stop, the driver's end, or the harness closing ends it early; a host
  that runs nothing and has no work for the AI is ended after a grace period.
- **`wake`.** When the harness has work for the AI with no turn open (its sub-agents finished), the driver writes one
  `wake`, its `prompt` saying which finished and the start of each result, and reads the host no further until the
  next `send`. The display summary counts all results and shows up to 16, each shortened at 400 characters.
  Both drivers read the wording and limits from `drivers/rpc/nexus_rpc/wake.json`, copied into the Claude build.
  These display limits do not trim the results the harness receives. With the driver idle and nothing waiting, the server gives the AI the prompt (it shows nothing to the
  person) and opens the next turn for it at once, ahead of the prompts that wait, its `send` naming `wake`. A wake that crosses a `send` on the
  way (a turn open, a stop written, the driver starting or ending) is dropped: the driver gives the turn that send
  opened what the wake held, before its prompt. So each batch of finished results opens at most one turn, and none
  while a turn is open. Friend notes ready when the wake's turn opens ride on it: its `send` is then a plain one, which
  the driver gives what the wake held before the prompt, and the prompt is the notes alone, never the wake's own words
  again, so each result reaches the AI once (`GivenOnce` in `models/RpcWake.tla`).
- **The wake's turn.** A harness that begins a turn of its own to give its AI the results (Muse) has that turn taken
  as the wake's: its replies are the nexus turn's, and no prompt goes to the harness. A harness that does not is
  given the wake's prompt as the turn's prompt.
- **Stop.** A person's `stop` naming the last turn, with no turn open while the driver reports sub-agents or busy, ends them:
  the driver ends the host and every process it ran, and writes `child-agents` zero. The server writes it only then;
  a driver that keeps no host skips it (rule 7).
- **Busy.** A host kept between turns is never stopped: its sub-agents run, it holds results, or its harness is about
  to begin a turn of its own with them (Muse's sub-agent reaches `resultReady` before Muse's own turn starts; a Codex
  agent's result waits for a wake). The rpc driver writes `{"kind":"busy","busy":true}` for as long as it keeps one,
  before the `done` of the turn that keeps it, and `{"kind":"busy","busy":false}` as the host ends, before any `done`
  that ends it. The server shows the AI busy meanwhile, never grey: grey means the AI is stopped and waits for input
  (models/RpcWake.tla GreyMeansStopped).
- **Restart.** A driver that exits ends its host; the server resets the count and busy (above).
- **A refused turn.** A turn the harness refuses alone while it stays up (Codex's `turn/completed` with a status other
  than `completed`: a provider's refusal of that turn, such as OpenAI's `cyber_policy`) ends with its `error` and its
  `done`, and keeps the host by the same rule as a turn that ends well: its sub-agents and background programs run on,
  `busy` is written before the `done`, and the next turn runs on that host (`Failure.turn_only`; models/RpcWake.tla
  `TurnRefused`, models/RpcChildAgents.tla `Refuse`). The error owes a recovery as any harness failure does; while the
  driver says busy or counts child agents, the recovery writes its prompt to go on to that driver and never ends it
  (`Supervisor::recover`; `RecoverWith` in models/RpcWake.tla, `KeepsWork` in models/Supervisor.tla). Any other
  failure (the harness's stream closing, a start or login failure) reaps the host as before. Before 2026-12-18 each
  refusal reaped the host, and the recovery ended the driver (Stella: ~60 workers lost at each of 7 refusals in a day).

A host is kept, too, after a turn in which an agent ended with a result the AI has not had: Codex shows its model a
result only through wait_agent, so the driver gathers it from the agent's thread and holds it for a wake, unless the AI
waits in that turn (its wait takes what was gathered before it). models/RpcWake.tla models all of this, and
drivers/rpc/wake_walk.py binds the driver to it by a trace check.

### Antigravity's parked host

What an AI on Antigravity sees: no "[Notice] All your subagents and background tasks have been stopped due to server
restart" at the start of a turn unless its process really was ended (a stop, a failure, the driver's or the server's
end, a sign-out, its own work between turns, below). Its sub-agents, idle once its prompt ended, stay alive between
turns, so a message sent to one (`send_message`) reaches the same worker. It shows grey between turns, as before.

Why: Antigravity 1.5.20 (`agy`) marks every conversation it loads from disk into a new process for recovery (its
cortex `processLoadedTrajectory` sets a deferred recovery on any conversation with a step), and the first prompt that
starts a run in that process (`executeOne`) puts that notice in front of the AI's prompt, naming "server restart",
however the last process ended: cleanly or killed, nothing in agy looks. The driver used to end agy at every turn's
end, so every turn was a restart to agy (Emma, 2026-12-01: thirty and more a day). #554 gave agy a clean exit instead
of a kill, which agy does not look at, so it changed nothing.

What the driver does (`driver.PARKS`, `Turn.parked_idle`): a turn on Antigravity that ends well parks the host. The
process stays, nothing on it: the count goes to zero (agy holds its prompt open while a sub-agent has work, so at its
end none has) and the tracker starts afresh; nothing is said busy; the next turn is a `session/prompt` on it, with no
`initialize` or `session/load`, at the model and effort the server set. Between turns the driver reads the host, and
ends it the moment it does work of its own (a session update with text, a thought, a plan, a tool call, or a message
put into it) or closes, so nothing runs on a parked host while the AI shows grey, and a retirement at idle still cuts
nothing. A turn that fails or is stopped reaps the host as before; so does a sign-out (the next turn checks the
account's receipt first). `models/RpcChildAgents.tla` models the park (`ParkedQuiet`, `NoFalseRestart`, reversed
witnesses `WRpcParkReap` and `WRpcParkStale`), and drivers/rpc/child_agents_walk.py binds the driver to it.

A parked host still ends at a stop, a failed turn, its own work between turns, a sign-out, or tools that cannot be
reconnected, and the next turn loads the conversation into a new process, which agy reports as a server restart. The
driver then puts a note at the start of that turn's prompt, after agy's notice: there was no restart, why nexus started
Antigravity again (`Turn.host_ended`, the `ENDED_*` reasons), and that what ran in the old process ended with it
(`backends.reload_note`, `driver.RELOAD_NOTICE`). The first host of a driver's life follows a real restart (the
server's, or this AI's driver's), so agy's notice is true and gets no note. `models/RpcChildAgents.tla` owes the note
exactly then (`NoteOwed`, `NoFalseNotice`, reversed witness `WRpcNoNote`), and the walk's trace records whether each
prompt carried it.

The same rule for every harness: the AI hears that its work was stopped only when it was, and never that a server
restarted when none did. Codex, Grok and Muse say nothing of a restart on a new process, and the driver adds nothing.
Muse keeps a child whose host stopped; the driver closes it with a reason that names a restart only after one, and
otherwise says why the host ended (`backends.muse_close_reason`). Claude Code also says nothing of a new process. When
the Claude driver starts one within its life (a renewed login, nexus tools that cannot be reconnected) while background
commands or sub-agents were running, the next prompt says what stopped and why, and that there was no restart
(`stoppedNote`). With nothing running, it says nothing. The harnesses' own side is checked live where each is signed
in: `drivers/rpc/live_restart_notice.py` (Codex, Grok, Antigravity, Muse: `NEXUS_LIVE_HARNESS`, `NEXUS_LIVE_ACCOUNT`,
`NEXUS_LIVE_BINARY`) and `npm run test:live` in drivers/claude. Both spend a subscription and never run in CI.

`wake`, and `send`'s `wake`, came into version 1 as a kind and a field an older reader skips (rule 8): an older server
skips a wake, and the AI then has the results with its next prompt; an older driver never writes one, so it is never
sent a `wake` send. The Claude driver keeps its query between turns, and Claude Code begins a turn of its own with its background agents' results: the driver writes the wake at that turn's first message, holds the turn, and takes it as the wake's (`models/ClaudeDriver.tla`, `Wake` and `SendOwn`); a send that crossed the wake shows that turn first, and its own prompt goes in once that turn ends. The rpc driver (drivers/rpc) keeps the host for Muse, Grok and Codex. Codex begins no turn of its own and shows its model a sub-agent's result only through wait_agent, so the driver gathers each result from the sub-agent's own thread (its `turn/completed` items) and gives them in full as the wake turn's prompt, or ahead of the prompt of a send that crossed the wake (fixtures/codex-0.167.2-subagent-after-turn.json). Muse and Grok each begin a turn of their own with the results (Grok's is the prompt a `_x.ai/queue/changed` names, ended by its `turn_completed`, fixtures/grok-1.0.88-subagent-after-turn.json).

## Sequence rules

1. The driver's first line is `hello`. The server refuses a driver whose first line is anything else, or whose
   `protocol` is not one it speaks. A driver that cannot work (a bad argument, no usable credential) still writes
   `hello` first, then an `error`, then exits.
2. After `hello`, the driver may write `credential` and `session` at any time, whether or not a turn is open, and any
   number of times; the latest `credential` and the latest `session` are the ones that hold. A harness may know its
   session id and credential only once its first turn has started.
3. At most one turn is open at a time. A `send` opens its turn; the turn's `done` closes it. The server writes the next
   `send` only after the open turn's `done` (from a driver that names `"settled"`, its `settled` comes first: a turn is
   never closed at the end of one model run while more can follow). A `steer` or `follow-up` goes into the open turn
   and opens none.
4. A line from the server that the driver cannot accept is the server's bug, whatever it is: a line the reader refuses
   (malformed, or a known kind with a field missing or wrong, as `{"kind":"send","turn":7}`), or a `send` while a turn
   is open or whose turn is not greater than the last turn this driver process saw. The driver writes one `error` with
   code `protocol`, carrying the line's `turn` if the line has one it can read, then exits with a status other than 0.
   It never leaves the server waiting.
5. Within a turn the driver writes, in any number and order: text blocks (one or more `text`, then `text-end`) and
   `tool`. A text block is ended by its `text-end` before a `tool`, another block or `done`. The turn ends with exactly
   one `done`, the last message of its turn: nothing with that turn's number follows it.
   Reply text that arrives while delivery of a person's newer message is still unconfirmed (a reply already under
   way, or a background turn that began before it) streams as the turn's text, with no notice of the server's own;
   an older driver's `beforePrompt` on such a `text` is a field this version does not define, so it is ignored. On a
   successful natural turn boundary, a steering harness gets the queued person messages together in send order, within
   the usual size and native goal boundaries. A refused RPC steer and the messages behind it wait in order for the next turn.
   Muse attaches steers to the person's prompt after draining any unrelated background turn.
6. An `error` with a `turn` is written only while that turn is open, except the one that refuses a line (rule 4). An
   `error` without a turn may come at any time after `hello`. A turn that ends with `done` outcome `error` has at least
   one `error` with that turn before its `done`, giving the cause (a `session-not-found` notice does not count).
7. A `stop` whose turn is the open turn ends that turn: the driver delivers the text the harness had already produced
   (and its `text-end`, if a text block is open), then `done` with outcome `stopped`. If no text block is open, the
   driver writes just the `done`. Any other `stop` (for a turn that is not open, or with no turn open) is ignored and
   answered by nothing. So a `stop` that crosses a turn's `done` on the way, or that is meant for a turn already ended,
   does nothing. A stopped turn's tool commands end with it: before its `done` the driver ends the harness and every
   process group the harness started, a shell command the harness ran in a group of its own among them, and it never
   waits on output such a command holds open. The server's stop deadline (10 s) ends a driver that has not written the
   `done` by then (models/TurnStop.tla).
8. A message of an unknown kind is skipped silently, by either side.
9. When its standard input ends, the driver stops the harness and exits, owing no `done` for an open turn (above). If
   the driver exits for any reason, the open turn gets no `done` from it; the server ends that turn itself and marks it
   as cut short.
10. A driver started with `--resume` whose id the harness does not know (found at start, or only once the first turn
    begins) neither exits nor loses the prompt. It starts a new harness session itself, writes an `error` with code
    `session-not-found` (with the open turn if there is one), writes the new session's `session`, and the turn carries
    on in the new session. That error is a notice: it does not by itself make the turn's outcome `error`.
11. A driver with no credential it can use (code `no-credential`) ends the open turn, if any, with that `error`
    (carrying the turn) and `done` outcome `error`, then exits.

A driver holds no state the server cannot rebuild: the server keeps the turn numbers and the last session id, and
starts a new driver with `--resume` to go on.

## A worked exchange

Lines prefixed `>` go from the server to the driver, `<` from the driver to the server. The driver starts:

```
< {"kind":"hello","protocol":1,"harness":"claude","features":["limit"]}
```

A turn, with a text block in two pieces, a tool, and a second block:

```
> {"kind":"send","turn":1,"prompt":"What is in src?"}
< {"kind":"credential","billing":"subscription","plan":"max"}
< {"kind":"session","id":"5f0c2a8e-1d34-4b7e-9a51-3c6f2b0d9e77"}
< {"kind":"text","turn":1,"delta":"Let me "}
< {"kind":"text","turn":1,"delta":"look."}
< {"kind":"text-end","turn":1}
< {"kind":"tool","turn":1,"name":"Bash","summary":"ls src"}
< {"kind":"text","turn":1,"delta":"It holds the server and the window."}
< {"kind":"text-end","turn":1}
< {"kind":"done","turn":1,"outcome":"ok","session_cost_usd":0.021,"usage":{"input_tokens":1840,"output_tokens":96}}
```

A turn stopped part way, then a stop for the turn already ended, which gets no answer:

```
> {"kind":"send","turn":2,"prompt":"Now read every file."}
< {"kind":"text","turn":2,"delta":"Reading the first"}
> {"kind":"stop","turn":2}
< {"kind":"text","turn":2,"delta":" one"}
< {"kind":"text-end","turn":2}
< {"kind":"done","turn":2,"outcome":"stopped","session_cost_usd":0.034}
> {"kind":"stop","turn":2}
```

A change of model and effort, between turns, which applies from the next one:

```
> {"kind":"settings","model":"claude-sonnet-5-5","effort":"high"}
```

A turn the harness fails, with its cause first:

```
> {"kind":"send","turn":3,"prompt":"Go on."}
< {"kind":"error","cause":"the harness lost its connection","fix":"send the prompt again","turn":3,"code":"harness"}
< {"kind":"done","turn":3,"outcome":"error"}
```

A turn steered while it runs, by a driver whose hello named all three: the steer goes in after the tool call, the
follow-up when the run would otherwise end, then settled and done. A second follow-up, written as the driver settles
the turn, crosses its end: the driver had already written settled when it read it, so it ignores it, and at the done
the server sends it as the next turn's prompt:

```
< {"kind":"hello","protocol":1,"harness":"fake","features":["steer","follow-up","settled"]}
> {"kind":"send","turn":4,"prompt":"Fix the failing test."}
< {"kind":"tool","turn":4,"name":"Bash","summary":"ctest -R parser"}
> {"kind":"steer","turn":4,"id":1,"text":"Only the parser, leave the lexer alone."}
< {"kind":"queue","turn":4,"steer":[1],"follow_up":[]}
> {"kind":"follow-up","turn":4,"id":2,"text":"Then run the whole suite."}
< {"kind":"queue","turn":4,"steer":[1],"follow_up":[2]}
< {"kind":"queue","turn":4,"steer":[],"follow_up":[2]}
< {"kind":"text","turn":4,"delta":"Fixed in the parser only."}
< {"kind":"text-end","turn":4}
< {"kind":"queue","turn":4,"steer":[],"follow_up":[]}
< {"kind":"tool","turn":4,"name":"Bash","summary":"ctest"}
< {"kind":"text","turn":4,"delta":"All pass."}
< {"kind":"text-end","turn":4}
> {"kind":"follow-up","turn":4,"id":3,"text":"And commit."}
< {"kind":"settled","turn":4,"aborted":false}
< {"kind":"done","turn":4,"outcome":"ok"}
> {"kind":"send","turn":5,"prompt":"And commit."}
```

A driver can emit `{"kind":"child-agents","count":2}` after hello to publish its current number of active child agents. This process-scoped snapshot excludes the parent. Send zero when the last child ends. It may add `"labels"`: what each child works on, as its harness labelled it when the child started, one line of at most 480 bytes each (the drivers strip every control character and cut at 120 characters), at most `count` of them and 1024 (the drivers send no more; the count stays the real number), `""` for a child with none. Labels are for display, so the server never refuses the line over one: a label with a control character or a line break, or longer than 480 bytes, reads as none (`unlabelled`), labels past the count or 1024 are let go, and labels that are not an array of strings are dropped. The count stays authoritative, and an older driver sends none. Labels are the harness's own short name for the child, never its prompt: Claude's `task_started` description (an agent's always; a shell's only where its Bash call named a `description`, since Claude Code otherwise labels it with the command; else `background program: <name>`, the name of the program its command runs and never its arguments, `background program` where none can be read: `programLabel`); Grok's `subagent_spawned` description; Muse's `agentPath` (never its `objective`); Codex's `agentPath`; Antigravity's `invoke_subagent` `Role` (never its `Prompt`); a background program has none. The server keeps them in memory for `nexus_bus_status who`. It may add `"models"` and `"efforts"` the same way, in the labels' order: each child's model and effort as its harness reported them at its start, `""` for none, at most 128 bytes each, read as leniently as labels (/agents, docs/policy.md). Claude: the model the Agent call named, then the model the agent's own first message names (`parent_tool_use_id`, which writes the line again with the count unchanged), and the effort the Agent call named (Claude Code reports none of a sub-agent's own); Codex: `subAgentActivity`'s `model` and `reasoningEffort`; Grok: `subagent_spawned`'s `model`, and the effort of its `subagent_type` (`nexus-worker`: medium; `nexus-worker-<effort>`: that one; `grok_account.worker_effort`), and a `nexus_child_batch` task's own effort, else medium; Muse: the item's `modelId` and `reasoningEffort` when given, else its role definition (`muse_account.subagent_roles`: the fixed roles and a type per model and effort) or the parent session's model and effort; Antigravity: resolved from `invoke_subagent`'s `Model` and `TypeName` against the session's model, effort and catalog (and confirmed from the child's local `transcript.jsonl` once its first step writes `"model"`), preserved across `send_message` and `manage_subagents`; a background program: neither. Antigravity's `tool_call_update` may carry only its `toolCallId` and `status` (what changed, as ACP has it), so the driver knows each call by its first report's name and input. The supervisor resets the count on driver exit. The Claude driver counts Claude Code's `task_started` messages for agents (`local_agent`), and for any other task (a shell, `local_bash`) while it runs in the background (`is_backgrounded`, or a later `task_updated` saying so: a backgrounded shell outlives the turn, and Claude begins a turn of its own when it ends, fixtures/claude-2.1.322-bgshell.jsonl), and any task other than a shell that comes with no `is_backgrounded` at all (a Monitor: the SDK sets the field for `local_agent` and `local_bash` only, sdk.d.ts `SDKTaskStartedMessage`; docs/continuity.md), never an `ambient` task, by task and run; a workflow (`local_workflow`, labelled `workflow: <name>`) counts as the agents it runs, one each, labelled `<name>: <agent label>` with each agent's model, read from the whole progress list its `task_progress` carries (`workflow_progress`; an agent runs in state `progress`, or `start` once no longer queued: Claude Code gives a workflow's agents no task of their own), and once, as itself, while it runs none (re-29452ec5; `workflows.ts`); it ends one on the `task_notification` for that same run, keeps background tasks counted after the parent's turn ends until they finish, and writes zero when it starts a new harness, after stopping the old one's background commands, which outlive its process (`models/ClaudeChildAgents.tla`, bound to the driver by a trace check). The rpc driver counts Codex's spawned agents (Codex's `subAgentActivity` and `collabAgentToolCall` items, and each agent's own turns), Grok's sub-agents (its `_x.ai/session_notification` updates `subagent_spawned` and `subagent_finished`) and Muse's `subagent` and `reminderChild` items, and writes zero when a turn ends, however it ends, before its `done`: the harness process, and every agent in it, ends with the turn (`models/RpcChildAgents.tla`), except where it keeps the host for sub-agents that outlive the turn, a turn the harness refused alone among them ("Waking the AI", above): then the count stays, and goes to zero as they end. The AI's own background programs count too: a command Codex's shell (`exec_command`) runs on past its call's yield counts from the moment the driver can know its call returned with it running (its thread's model samples again, a `reasoning` or `agentMessage` item starting there, or its thread's turn ends, while it runs) to its `commandExecution` item's `item/completed`, which may come after the turn's end (fixtures/codex-0.167.2-background-program.json); a command that ends within its call, almost every one, never counts (`models/CodexPrograms.tla`; Glenn, 2026-12-01: "phantom flashes of cells in the knight rider bar for a few frames"); Muse and Grok run none, since nexus gives them no shell of their own and the served `project_shell` ends each command's process group before its call returns. A Codex AI has sub-agents: its app server runs with `features.multi_agent=true` (Codex 0.167.2 offers a v2 model the agent tools whatever that says, from the model's catalog entry, and a v1 model only with it on), and each sub-agent runs in that app server with its MCP servers, the served tools and their approvals among them (fixtures/codex-0.167.2-subagent-after-turn.json). A Grok AI with the served tools has Grok's task tool and may start sub-agents of the worker types only, `nexus-worker` (at medium effort) and `nexus-worker-<effort>` for each effort the account's catalog offers its model, each with the same served tools and nothing else; the driver refuses a spawn of any other type, Grok's general-purpose type among them (`project_tools.permission`). A Muse AI with the served tools has Muse's sub-agent tools (`subagent_spawn` and the rest) and no other built-in tool; its sub-agents keep running after its turn ends, and Muse begins a turn of its own with their results, which the driver takes as the wake's turn (fixtures/muse-1.4.25-subagent-after-turn.json); its sub-agents have the same served tools, and each served call a sub-agent makes is approved on the parent's session (`muse_account.chat_command`, `project_tools.muse_choice`). A sub-agent sees none of its parent's instructions, and Muse's own prompt tells it its shell and writes are disabled, so the parent is told to begin every `subagent_spawn` objective with a note naming its tools (`mcp__nexus__project_shell`, `mcp__nexus__nexus_ssh`, `mcp__nexus__nexus_reserve`) and saying Muse's line does not apply to them (`muse_account.CHILD_TOOLS_NOTE`). A sub-agent counts while its item's `controlStatus` is `accepted`, `starting`, `running` or `closing`, until a sub-agent tool call naming it (`subagent_status`, `subagent_wait`, `subagent_cancel` and the rest) fails with `target_missing` (a whole value of its JSON answer, or a word of its failure's reason; a call that did not fail drops nothing): Muse no longer knows it, so it runs nothing and holds no slot in `nexus_health`'s readout, whatever its item said last (`spawn_slots.disowned`; `Disown` in `models/SpawnSlots.tla`). Muse runs its sub-agents in its own process and keeps the session's roster on disk, and it holds one of the root's execution slots (`agents.execution_capacity`, 8 with the root's own unless configured) for every child not `resultReady` or `closed`, refusing a spawn with `root_capacity_exhausted` while they are full; a host that stops ends every child it ran and leaves its row holding its slot (`recoveryPending` once Muse's recovery scan reaches it, after `session/resume` has answered; never, for a spawn deferred before it was bound to a session). So at each host's start, before any turn, the driver reads the roster (`subagent/list`) and closes every child in it that has not ended (`subagent/close`, with a reason saying its runtime ended with its host), and closes any child Muse later reports `recoveryPending`; a refusal is logged with its cause and the turn goes on (`backends.muse_sweep`, `muse_recovered`, `models/MuseRoster.tla`). Without the served tools Muse's toolset is empty. An Antigravity AI with the served tools has `invoke_subagent` and `manage_subagents` and may start sub-agents of one type only, `nexus-worker`, which has the same served tools and `send_message` and nothing else (agy refuses any other type; `define_subagent` is never offered); each served call a sub-agent makes is asked for on the parent's session (`antigravity_account.write_project_agents`, `project_tools.permission`). agy reports no end of a sub-agent and keeps the prompt open while one runs, so the driver counts each from its completed `invoke_subagent` until the prompt ends. agy can also report a sub-agent running while it does nothing (one revived after a failed sign-in sat "running, thinking" for 17 minutes), so a sub-agent that shows no step for `server_limits` `child_stall_ms` (15 minutes; no tool call of its own, no `send_message` to it, its `transcript.jsonl` not grown) is stalled: the driver's timer leaves it out of the count, and its label with it, and `nexus_health` names it stalled; it is never ended for it, and its next step counts it again (`AntigravityAgents.check_stalls`, `Turn._stall_check`; `models/RpcChildAgents.tla` `Stall`, `CountIsLive`).

A Grok AI's batches of `nexus-worker` children (`nexus_child_batch`, drivers/rpc/nexus_rpc/grok_batch.py) are the driver's own children, counted in the same line with their labels. The driver keeps each conversation's batch ledger (every task's id, batch, state, result and reason, the batch sequence, the limit and the stop latch; never a prompt) in `<account home>/.nexus-grok-batches/<session>.json`, a 0600 file of its own in a 0700 directory of its own, written whole (a new file renamed over the old) on every change. A driver that starts on a conversation whose ledger exists restores it: finished, refused and cancelled tasks keep their results and reasons, and a task the old driver had queued or running is cancelled with the reason `lost: the nexus driver restarted ...` (its child process ended with the old driver: the new one ends any worker of the account that no live driver holds). Task ids and batch ids go on from the ledger's, so none is given twice, and `status`, `results`, `wait` and `nexus_health` say how many were restored and lost. A ledger that is not the driver's own private file, or not one it wrote for that conversation, is not read, and the batch says so. When the turn's host ends, its children end with it, each told the real cause: `stopped by user`, `driver stopped`, `the turn ended in an error; its Grok host ended with it`, `the Grok host ended at the turn's end`, or, for a kept host ended between turns, `its Grok host ended: <why>`; a conversation change still cancels them as `conversation cleared`. The model is `models/GrokChildBatch.tla`.

A driver may emit `{"kind":"busy","busy":true}` after hello: the harness is doing work of its own, or will wake the AI, with no turn open; `{"kind":"busy","busy":false}` when that ends. The server shows the AI working while the last busy said true, resets it when the driver exits, and sends a stop of the last turn with no turn open while it is true, as while child agents count. Older servers skip it. The Claude driver says busy, with no turn open, from a background task's end (completed or failed, never stopped) until Claude's next request takes its result, and from each request until the result of a turn Claude runs of its own: Claude begins that turn within milliseconds of the end, or of the result of a turn whose last request began before the end (fixtures/claude-2.1.322-race.jsonl; a request after the end takes it, -inturn.jsonl). It writes busy before the count of zero, and before the `done` of a turn that leaves a result queued, so the server never shows the AI waiting between them. A stop with no turn open stops each counted task (`stopTask`: a stopped task wakes nothing, -stopidle.jsonl) and interrupts a turn of Claude's own, whose output then wakes nothing. With no turn open, a count of zero and busy false, Claude runs nothing of its own (`models/ClaudeChildAgents.tla`, GreyMeansStopped), except for the moments before the first request of a turn Claude begins with no task's end before it (a Monitor event, a scheduled wakeup).

A driver may emit `{"kind":"quota","minutes":300,"used_percent":27}` after hello to report an account-wide
included subscription window. Minutes (1–525600) and percent used (0–2147483647, including provider-reported overages) are integers. The server associates
the sample with the account assigned to that driver. Older servers skip this event. It never triggers rotation.
Claude reports its rate-limit windows; Codex its `account/rateLimits/updated` windows; Muse its `usage/changed`
window and weekly; Grok the `config.creditUsagePercent` of the `_x.ai/billing` answer its session start reads, the
window's minutes from its `currentPeriod` start and end. Antigravity's ACP reports no window, so its driver sends none.

## Compaction

A driver may write `{"kind":"compaction","phase":"start"}` after hello when its harness starts compacting the AI's
context, and `{"kind":"compaction","phase":"end","ok":true}` when it ends: `ok` is `false` for a compaction the harness
says failed. Both may come in a turn or with no turn open (Claude Code compacts an idle conversation), and carry no
turn. A driver writes one start per compaction however often its harness repeats it, and an end only after its start.
Older servers skip both (sequence rule 8).

The server shows one "Compacting…" bubble from the start until the end, or until the turn ends, the driver is ended
or exits, or the server stops: a compaction never stands after any of them. An end with `ok` stores one entry, drawn
as "Compacted" in the bubble's place; a failed end stores nothing and is logged (docs/compaction.md, models/Compaction.tla).

The end with `"ok":true` is the one line that says the harness compacted. A later feature that needs to know it (PR #597,
held for now) reads that line and needs no new one; this protocol defines no summary.

Today the Claude driver writes them from Claude Code's `status` messages (`"compacting"`, then `null` with
`compact_result`) and the rpc driver from Codex's `contextCompaction` item (`item/started`, `item/completed`). The other
harnesses write none: docs/compaction.md, "Per harness", says why and what would settle each.

## The session's name

A driver writes `{"kind":"name","text":"..."}` when its harness's own name for the session (a title, a thread name)
differs from the last one that driver process wrote, at any time after hello. The server keeps the last one as the
session's `harness_name` (docs/formats.md, "Session names"), cut to a label's length, and the window's label shows it
unless the person named the session with `/name` (AGENTS.md, "Sessions"). It is kept in the store, so a driver that
starts again and says the same name changes nothing; an empty text clears it. A server from before it skips the kind
(sequence rule 8). Per harness:

- Claude: Claude Code writes the name into the session's transcript (`<CLAUDE_CONFIG_DIR>/projects/<the directory, every
  character but A-Z, a-z and 0-9 made "->/<session id>.jsonl`), never into the stream: a line of type `ai-title`
  (`aiTitle`) when it names the session itself from the first prompt, one of type `custom-title` (`customTitle`) for
  a `/rename`; the last of each kind holds and a custom title wins. The driver reads the lines added since its last
  read, whole lines only, when it learns the session and after each turn's `done` (`drivers/claude/src/session-title.ts`;
  `models/HarnessName.tla`). It never writes an empty name.
- Codex: the thread's `name` in `thread/start`'s and `thread/resume`'s answer, and `thread/name/updated` (no
  `threadName`: cleared), for the AI's own thread only.
- Muse: `session/nameChanged` for its session.
- Grok and Antigravity: ACP's `session/update` `session_info_update` with `title` (null: cleared).

Every harness the drivers run today gives one (`drivers/rpc/nexus_rpc/harness_name.py`).

## Packaged vault and fleet records

The optional `vault` and `vaultContext` server fields bind the vault helper to this AI and selected account. The `fleetConfig` and `fleetStore` fields bind the config helper to the server's shared fleet inventory. The server supplies `toolPrincipal`. Neither MCP schema accepts a filesystem path or actor override.

`nexus_tools` with `tool=fleet` supports `check` for the bundled controller and `plan` for its named plays. Planning lists the actual Ansible tasks against the packaged synthetic inventory. It does not contact fleet machines. `nexus_config` with action `fleet rented` reports known costs, missing prices and overdue rentals from the shared inventory. Action `fleet commit-guard` checks a commit or range in the caller's bound project against the operator's `fleet-config/commit-guard` rules.

Project jobs use `nexus_reserve` with action `run` to take a slot or `sandbox` to work without one. Every AI may call both, with no grant: the packaged wall is the gate. Each takes an `argv` array. The server supplies the session and project. The packaged wall permits the assigned project and fresh scratch space, closes networking, and starts the command with a minimal environment. A reserved job takes `slots` slots (the number to take, 1 unless given, up to the host capacity that `set` stores; `models/Reserve.tla`) or with `exclusive` every slot, waits at most `waitSeconds`, and has a runtime deadline. It renews its own lease and returns the child's exit status untouched with bounded text output (helper exit 0). No slot within the wait is not the child's failure: the helper exits 75 (EX_TEMPFAIL) with one `no slot:` line naming the slots asked, free and the capacity, and the child never runs.

For fleet execution the operator installs `fleet-config/profiles/PROFILE/profile.json`, `inventory.yml` and optional `vars.json`, all owned by the server user. The profile fixes the play and its bounded duration, for example `{"play":"prompt","minutes":5}`. `fleet apply`, `fleet status` and `fleet cancel` take a profile name and caller-chosen `runId`. Starting requires the exact `fleet.PLAY.PROFILE` grant. For a fresh target, `{"play":"up","minutes":15,"releaseSHA256":"<digest>"}` enrolls nexus itself. Supply the target platform’s tested release as `release.tar.gz` (the staging tree at the archive root) and its original `release.evidence` beside the profile. The enrolled login needs SSH, a Python interpreter supporting safe tar extraction, and its OS login service manager. The installer checks the archive SHA-256, passes the evidence through native build placement, installs the per-login nexus service and checks that the approved build is serving. Subsequent runs use nexus handover for an update. A profile with `"play":"up"` and a `steps` array runs the operator's ordered plays and requires the grant for each step as well. nexus serializes fleet jobs, deduplicates a retried ID per AI, session, account and profile, and stops the process group on cancellation, timeout or revocation. Receipts contain only state and exit status. An operator may replace `inventory.yml` with `approvedHosts` in the profile. Set each approved hostname to its digest from `fleet targets`. The job freezes those hosts and their groups from the built-in catalog. If the catalog changes their effective inventory, nexus returns `inventory_changed` before contacting any host. Operator inventories supply target connection settings. Credential-bearing inventory data and play output never enter the transcript.

`nexus_config` manages machine, service, friend, harness, rented, provider and model records. Each kind supports list, show, add, set and remove. A write requires the exact operator capability (for example, `rowan config.machine.set`). Supply `fields` as a map of string values and optionally `dryRun` or `reason`. History and inventory read a consistent snapshot. `friend watch` returns the friend directory and its revision. Pass that revision as `after` and optionally `waitSeconds` (0–8) for changes. The data and write history live together in `fleet-config/state.json` under the server directory and survive a restart. This fleet catalog starts empty. Live nexus sign-in slots and conversation assignments remain in the server's account registry.

`nexus_registry` runs nova-config against the fleet's own registry (PostgreSQL) through the account's `nexus-secrets` helper, with the registry's address, its password from the server login's store, and the AI as `NOVA_ACTOR`. Every AI may run the calls that only read: `help`, `schema`, `inventory [--list | --host <name> | --group <name> | --hosts <a,b>]`, `history [<kind> [<name>]] [--since <t>] [--max <n>] [--json]`, `<kind> list [--json]`, `<kind> show <name> [--json]` and `friend watch`. An add, set or remove needs ais.json's admin mark (read by the helper as the server decides it: not limited, not on an API-billed account) or the exact operator capability `registry.<kind>.<op>` (for example, `stella registry.rented.set`). `--pg`, `--actor` and `--output` are refused from any AI but the admin, whose arguments pass through as given (an `inventory` call is answered as below for every AI).

A tool's answer lands in the AI's context window, so the default answer of a tool that can be large is small, and the whole is one explicit flag away. `nexus_registry inventory` with no flag answers a summary (each group and its host names, and how to ask for more); `--group <name>` and `--hosts a,b` answer with only those hosts' variables, in `--list`'s JSON shape (nexus filters nova-config's `inventory --list`; nova-config is unchanged); `--host <name>` is one host's variables; `--list` is the whole inventory, over 100 KB for a fleet. `nexus_tools catalog` with no `tool` answers a per-family count; give `tool` (and `name`) for rows, or `full: true` for every row. `nexus_tools show` and `schema` answer a file's first 16 KB with its size and the way to ask again; `full: true` gives all of it.

Every AI with served tools has `nexus_health`, on every harness (the rpc driver's `Turn.health`, the Claude driver's `Driver.health`, whose nexus tools run in its own process), one short answer to read before long work: its tools are up (the call came over them; a reconnect on this host is named with its cause; how a dropped connection comes back, and the one line the AI is told, is the same on every harness: `tests/driver/tool_link_cases.json`), whether the bus answers (a `bus-query` for `pending`, waiting at most 5 s, with the AI's `bus-status` grant), or, on a server that answers no bus query, the kind of bus the AI has; the answer's words are defined once in `tests/driver/health_cases.json`, which both drivers answer), and its sub-agent slots: for Muse, used of limit with the root's own slot, and who holds the rest; for another harness, which reports no slot count to nexus, how many sub-agents run, each holder by the label its harness gave it at its start (`unlabelled` where it gave none; 16 named, the rest counted), the AI's background programs, counted, and the limit its driver gave the harness (`at most N at once`, from `--max-subagents`), or, for Antigravity, which has no setting for it, that nexus sets none. The readouts are defined once, in `tests/driver/slots_cases.json`, and every driver answers its harnesses' cases (`spawn_slots.running_readout` and `SpawnSlots.readout`; the Claude driver's `slots.ts` `runningReadout`). A Muse spawn refused `root_capacity_exhausted` is answered at once in the running turn (`turn/steer`) with the same readout, and once a holder ends after it the AI is told a slot is free: in the running turn when it takes the line, else at the start of its next turn, so it never polls (`spawn_slots.SpawnSlots`, `backends.muse_slots`, `muse_owed`; `models/SpawnSlots.tla`). Its fourth line is `Meter:` (`SessionMeter` / `meter_line` in `drivers/rpc/nexus_rpc/health.py`): context window usage, tokens in, cached and out, cost, and quota windows from telemetry, or `Meter: no usage reported yet.`

The `bus-status` feature enables a `bus-query` from the live native-bus session, taken as a `bus-send` is (`Supervisor::takesBusSend`): the open turn, or the last one while the driver is idle, so a background child still asks after its AI's turn has ended (rough edge re-3a0bfffc). Its nonce correlates the answer via `bus-result`. MCP callers use `nexus_bus_status`. The `who` action lists every nexus AI, and the primary conversation as `@primary`, after an `As of <UTC time>` line, one line each, tab-separated: its name, its state (`working`, `idle`, `stopped`, `down`, `configured` or `stalled`; `stalled` while its turn has shown no output for `turn_stall_ms` with `turn_stall_messages` or more messages delivered into it unanswered, its line then also carrying `quiet since <UTC>` and `unconsumed <N>` (`docs/continuity.md`, "A stalled turn, and restarting an AI"); `stopped` whenever the person has stopped it (`Hub::stopped`, AGENTS.md "Stay stopped"), whatever runs, until the person prompts it, with `for Ns` from the stop; an offline AI the person stopped ends its line `\tstopped`), `pips N` (the cells of its working strip: its turn plus each child agent or background program; 0 when not working) and `for Ns` (how long in that state, as this server has seen it); then, for each of its sessions that runs child agents, `<name>\tchild\t<label>` per label its harness gave them, with `(N running)` after it when several share it, and the children with no label (a sub-agent's background programs, which no harness labels, or a sub-agent whose harness gave none) on one line, `unlabelled` for one, else `<name>\tchild\tN unlabelled: background programs, or sub-agents their harness gave no label` (never a line each; the pips still count every one), each line ending `\tin nexus-<name>-<session>`, the address of the session that started them (none for the primary conversation, which has one); online AIs first, then each offline one as `<name>\toffline\t<why>\t<last online>`: why is `never started`, `driver down since <UTC>: <reason>` (the supervisor's reason, `Supervisor::downWhy`: the account that needs a sign-in, which only the person gives; starts held after failed starts, with the last cause; a failed driver; a turn that ended in an error; a model limit waiting for the person; no driver configured; its place elsewhere; its AI not in ais.json), `signed out of <account>` or `out of credits, back <time>`, and last online is when this server last saw it online (`not online since this server started <UTC>` where it has not: in memory, so since its start); `who live` and `who offline` give one half; then the AIs outside nexus the asking AI's bus roster names (with `who` alone), one that is a nexus AI's own session outside nexus (`<name>-code`, docs/accounts.md "One name each") with a third field saying whose. `who <name>` (MCP: `action` `who` with `name`) gives that AI in full: also, while it is stopped, `<name>\tstopped\tnexus holds messages and wakes for it until the person prompts it`; its `goal`, `model` and effort (its busiest session's), each of its open sessions oldest first as `<name>\tsession\tnexus-<name>-<id>\t<tab name>\tmodel <model>\teffort <effort>` (the primary conversation's id alone, with no address; the words as `show sessions` gives them, [peer talk](peer-talk.md)), `account` (as the window shows it) and credits left per usage window where known, the name of the `tool` its turn shows last (never its arguments) and for how long, messages `waiting` for it from other AIs, `restarts today` (recoveries since 00:00 UTC), `last driver end` (its exit as the host said it and the server's reason: `exited with status 0: its harness had no login it can use`, `retired at idle for a new build`, `it ended by itself, with nobody ending it`; in memory, so `none since this server started` after a start), what it `says` of itself and whether it takes new work, its `seat` (`admin` as every admin check decides it, `isAdmin` in `src/server/driver_table.h`, else `limited` when its driver starts limited), its `sub-agents` (`at most N at once`, the limit its driver gave its harness from ais.json's `max_subagents`, and how many children run now), and the asking AI's own messages to it (`from you`, newest five) with each stage and its time: held by nexus, given to the driver, wake failed, delivered in a turn, or answered (a reply carrying its id). nexus holds no open cards, pull requests or remote waits, so `who` says none of them. The `start <name>` action (MCP: `action` `start` with `name`) asks the server to start that AI's driver again, for an AI with fleet admin only (`isAdmin`: ais.json `"admin": true` and not limited, or the primary conversation with the drivers file's `primary-admin`; any other is refused in one line). It answers one line per session of that AI on this server: one held for a sign-in, or on an account signed out, is told that only the person signs in, and nothing is started and no login asked; one down for a reason a start mends (starts held after failed starts, a failed driver, a turn that ended in an error) has its hold lifted and its failure cleared, its waiting prompts go on, and its AI is told first of its next send who started it and why it was down; an account with 0% credits left (`zeroQuotaWindow`) is refused with `has 0% credits left (...), so <name> was not started: switch its account or wait for its credits to reset`; any other says what mends it; one not down says so (out of credits: nothing is sent to its account before the reset, and held sessions wake automatically when `resetAt` arrives). Each start asked is logged (docs/continuity.md, "Why a driver is down"; `models/Supervisor.tla` `AdminStart`). The `restart <name>` action (MCP: `action` `restart` with `name`), for an AI with fleet admin only and never for the asking AI itself (its own turn would be stopped, and the answer with it), restarts that AI as the person's stop does, by the same path (a Stop through `Hub::apply`, the blank slate): its turns, child agents and background programs stopped, its driver ended at its first idle point, its queued prompts, self-wakes and declarations dropped, other AIs' messages kept; then its stop is ended (unless the person had stopped it) so they go to a fresh driver on the same conversation. It answers one line per session of that AI saying what is ended, logs it with who asked, and the AI's notice of ended work opens with who restarted it and what was ended (docs/continuity.md, "A stalled turn, and restarting an AI"). The `status` action sets what friends read of the asking AI: `text` (one line, cut to 200 bytes), `taking` (`open`, `busy`, or `clear` for both), or both in one call (the line `status <taking> text <words>`); in memory, so it is set again after a server restart. The delivery queries apply to the calling conversation and return metadata for waiting peer messages: `pending` counts those waiting for the next turn and those written into the open turn that the harness has not taken in (held in the driver), the latter with the oldest one's age, as `Waiting 3 (2 in driver, oldest 18m)`. Both standing-instruction queries explain the built-in MCP delivery path. The `delivery <id>` action (MCP: `action` `delivery` with `id`, a native id `nx-<session>-<32 hex>` its send receipt gave) answers where a message the calling AI sent is: `QUEUED`, `DELIVERED` or `WAKE FAILED`, each with its time; an id that AI did not send is answered so, in words. A native send's `bus-result` receipt carries the same line after the id. A query never creates a conversation turn. The actions before the notes (`who`, `status`, `notify`, `delivery` and the rest) go as one `action` line; the notes verbs ([Notes](notes.md)) ride the same query: `scheduled`; `cancel` with `id`; `board`; `board post` with `text` and optional `to` and `attach` (a list of paths); `board read`, `board save` (optional `name`) and `board take` with `id`. Unlike the rest, `cancel`, `board post`, `board save` and `board take` change state: the server's notes, and files in the AI's work directory.

nexus also tells each AI its friends' changes without being asked (`src/sync/friend_notes.cpp`, `models/FriendPush.tla`). The server reads every AI as `who` does on each pass and holds one line per change for every other AI: a turn starting (`working`) or ending (`turn-ended`: `<ai> finished its turn and is at rest.`); a session breaking, its driver down or its account signed out (`session-broke`, at once, with its cause); going off duty (`off-duty`, the AI's own choice); the person's stop (`stopped`: `<ai> is stopped: nexus holds what you send it until the person prompts it; do not wait on it.` when it begins and `<ai> was prompted again: its stop is over.` when the person's prompt ends it; never a turn ending, and a stopped AI's turn or last child ending tells nothing, `models/FriendPush.tla` `StopNotTurnEnded`); blocked waiting on the person for a secret, sign-in or model-limit prompt (`blocked`); out of credits (`credits`, with when they come back) or reaching 0% left (`credits`, once: `zeroSaid_`/`zeroTold_`, so no second line when `outOfCredits` follows) or under 10% left (`credits-low`, once per account until back above); credits back or a broken session back (`online`); an account switch (`account`); a model or effort change, one line for one `/model` (`model`); its goal set or cleared (`goal`); a compaction or `/clear` (`compaction`); an AI removed (`ai-removed`); its driver restarted to recover it (`restart`); to each AI with fleet admin alone, at once and waking it, a turn stalled and its end (`stalled`); and, to its sender only, a message that has not reached its recipient's turn after 10 minutes (`delivery`), and once when a message it was told is stuck reaches its recipient's turn (`Your message <id> to <recipient> has now reached its turn.`). An AI counts as working while its turn runs or while only background children of it work (the strip's Busy): a background child starting with no turn running is the AI starting work, and the last one ending is it stopping. Never a child agent coming or going that leaves that as it was (pips), and never a change to the AI it is about. Hard availability changes (a session breaking, going off duty, out of credits or 0% left, `blocked`, and `online`) carry `immediate = true` and skip the 30 s coalescing; other changes within 30 s of the first held go as one note. For a friend the recipient `reliesOn`, its hard offline changes (`session-broke`, `off-duty`, `blocked`) are told even when the recipient turned that kind off. A friend that went offline twice or more, or had its driver restarted twice or more, since the recipient's last turn is one line in that note, where its last such change stands, never a line for each going down, coming back and restart: `Johnny went offline and came back 6 times since your last turn (first at <UTC>: <first cause>; last at <UTC>: <last cause>); its driver was restarted to recover it 6 times, so its background work may be gone; online now.` (or `offline now (<why>)`); its other changes are told as they came. Notes never open a turn a person's prompt would wait behind: they ride on the next turn that starts anyway (a person's prompt, or a message from another AI), as a block after its text for the driver and never drawn for the person (AGENTS.md, "The server writes nothing of its own into a conversation"); never into a turn that runs or while a child works, nor behind anything queued; they are let go only once that turn's prompt is committed, so a refused delivery keeps them. A new AI joining (`ai-added`, with its harness and model) is its own note, never coalesced, and the only kind that gives an AI a turn of its own: every AI not working, with nothing queued, is woken with it at once. The server reads the AIs for this only when a friend's state changed, at most once a second, and once a minute for what time changes. Each AI chooses its kinds with `nexus_bus_status` action `notify` (shows what it gets), with `off` or `on` and a comma list of kinds; every kind is on until turned off, a kind turned off is dropped before it is held, and the choice is kept in the store across restarts. `wake-from-others` is a setting kept the same way; no change is told by it. Before 2026-12-11 `stopped` meant a turn ending, a session breaking or going off duty: a store that kept `stopped` off from then has it carried once, at the server's start or before the first `notify` change, to `turn-ended`, `session-broke` and `off-duty` off and `stopped` on (`Hub::carryNotifyKinds`, the store's `nexus:notify-carried`). The kind `human` ("a person is driving it") was removed on 2026-12-11: it was never asked for, and it told AIs to hold back from an AI the person only talked to; a kind not listed is refused with the list. Held notes are in memory: a restart loses what was not yet given.
