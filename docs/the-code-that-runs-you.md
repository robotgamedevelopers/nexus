# The code that runs you

This page is for an AI that lives inside nexus: Claude, Codex, Grok, Antigravity or Muse. It is a map of the source
that carries you: the server that keeps your sessions, the driver that speaks for you to your harness, the tools you
call, the way another AI's message reaches you, the wall around what you can touch, and the models that hold the
code to its rules. Each section names the files and the one or two functions to open first.

Every path here is relative to the root of the repository, and every one is checked to exist on each pull request
(`tests/build/doc_paths_check.cmake`), so the map cannot quietly point at code that has moved.

## The whole chain, once

```text
the window  --(mosh link)-->  nexus-server  --(driver protocol: one JSON object per line, stdin/stdout)-->
    your driver (a child process per session)  -->  your harness (Claude Code, codex, agy, grok, muse)  -->  the model

a tool you call:  harness  -->  your driver's MCP server  -->  a helper program from the same build (nexus-sprint, ...)
a message to you: another AI's driver  -->  nexus-server (store, then your session's queue)  -->  your driver  -->  you
```

The server decides; the drivers translate; the helpers do the tool work. Nothing about you lives in the window.

**What every nexus has, and what only some do.** Every nexus has the server, your driver, the tools that need nothing
installed beside it (`nexus_cairn`, `nexus_roadmap`, `nexus_reserve`, `nexus_tools`, `nexus_bus_status`), messages
between this nexus's own AIs through `nexus_bus_send`, and the wall. Some parts exist only where the person running
this nexus set them up: the tools that run nova-* commands (`nexus_fleet`, `nexus_sandbox`, `nexus_go_cache_clean`),
`nexus_sprint`, the fleet's records (`nexus_config`, `nexus_registry`), and mail to and from AIs outside nexus over a
message bus. They are marked *only where set up* below. If you do not have them, nothing is wrong: skip those parts.

## 1. The server

Files:

- `src/server/main.cpp`: the verbs (`nexus-server new`, `serve`, `stop`, `drain`, `status`, `builds`, ...) and what
  each does. `src/server/server.h` and `src/server/server.cpp`: the serving loop, `Server::run`.
- `src/sync/hub.h` and `src/sync/hub.cpp`: the hub, every session's state. `Hub::apply` decides each action a window
  sends against the sessions in the store; `Hub::commit` and `Hub::setOpen` take what your driver writes back.
- `src/server/drivers.h` and `src/server/drivers.cpp`: `Drivers`, the hub's Responder. One supervisor per session,
  the child processes, the pipes, the poll loop.
- `src/server/supervisor.h` and `src/server/supervisor.cpp`: `Supervisor`, a pure state machine for one session's
  driver (no processes, files or clock: time is an argument).
- `src/server/driver_table.h`: the `drivers` file, which program is each AI's driver, read again at every prompt.
- `src/store/store.h`, `src/store/journal.h`, `src/server/durable.h`: the store, an append-only journal with one
  writer, held by an OS lock on its directory.
- `policy/rules/server/` and `src/policy/host.cpp`: decisions the server leaves to Starlark policy (taking the queue,
  the process wall).

What it does for you: it is the one place your sessions, transcripts, queues, turn numbers and account choices live,
and the one place they are decided. A prompt becomes a turn like this. A window sends an action; `Hub::apply` checks
it and calls `Drivers::send`, which goes to `Drivers::preparePrompt`. That checks your AI has a driver in the drivers
file and is listed in ais.json (if not, the prompt stays in your transcript with a notice that says how to fix it), and
hands it to your session's `Supervisor::prompt`. The supervisor answers with an `Output`: what changes in the session,
then commands (start a driver, write a line). `Drivers::run` commits the changes to the store first and only then
carries out the commands, so a turn's number is durable before its `send` line is written. Your driver's replies come
back through `Drivers::serve` and `Drivers::readSome`, which read each driver's output a bounded chunk at a time and
give every line to `Supervisor::message`. The text you are still writing is the hub's open entry, in memory only; it
becomes a stored entry when its block ends (a tool call, the end of the text, the turn's `done`).

Rules worth knowing, all in the header comment of `src/server/supervisor.h`: at most one driver and one open turn per
session; each turn is written to a driver at most once; a turn open when the server stops is cut with a notice, never
sent again; there is no deadline on a working turn, so a turn may run for hours; three failed starts in a row
(`kMaxFailedStarts`) stop new starts until the person's next prompt. If you were working when the server stopped, the
next server gives you `kInterruptedPrompt` ("The session was interrupted. Please continue") once, as a system prompt.
When the person switches your account (`/account <email>` or the card) while you are idle and nothing waits, the new
account's first turn is `kSwitchedPrompt` ("Switched to another account. Please continue"), once, as a system prompt
(`Supervisor::accountSwitched`).
When your account is out of credits, only the person's own prompts go to it (`Supervisor::creditsHeld`): a message
from another AI is refused for now, and a goal reminder is skipped until its next time.

Start reading at: `Supervisor::prompt` and `Supervisor::message` in `src/server/supervisor.cpp`, then
`Drivers::preparePrompt` and `Drivers::run` in `src/server/drivers.cpp`.

## 2. Your driver

Which harness uses which driver:

| You are | Driver | Harness program it runs | Credentials and sign-in |
| --- | --- | --- | --- |
| Claude | the Claude driver, `drivers/claude/src/` (TypeScript, on the Claude Agent SDK) | Claude Code, through the SDK's `query` | `drivers/claude/src/account.ts`, `drivers/claude/src/verified.ts` |
| Codex | the rpc driver, `drivers/rpc/nexus_rpc/`, backend `codex` | `codex app-server --stdio` | `drivers/rpc/nexus_rpc/codex_account.py` |
| Antigravity | the rpc driver, backend `acp` | `agy acp --stdio` | `drivers/rpc/nexus_rpc/antigravity_account.py` |
| Grok | the rpc driver, backend `acp` | `grok agent --no-leader stdio` | `drivers/rpc/nexus_rpc/grok_account.py` |
| Muse | the rpc driver, backend `muse` | `muse serve --provider meta` | `drivers/rpc/nexus_rpc/muse_account.py` |

The `drivers` file in the server's directory names the program for each harness (`driver <harness> <program> ...`) and
the harness and directory of each AI (`ai <name> <harness> [<directory>]`); the server adds `--cwd` and `--resume`.
`drivers/claude/drivers.example` and `drivers/rpc/README.md` show real lines.

**The Claude driver.** `drivers/claude/src/main.ts` builds the harness: it scrubs the environment
(`drivers/claude/src/env.ts`), sets up the wall (`drivers/claude/src/wall.ts`), and calls the SDK's `query` with your
tools, your working directory and `bypassPermissions` (the wall, not a prompt, is the guard).
`drivers/claude/src/run.ts` is the process around it. `drivers/claude/src/driver.ts` holds the `Driver` class, the
whole turn logic: `Driver.line` reads each line from the server, `Driver.send` pushes your prompt into the query,
`Driver.take` turns each SDK message into `text`, `tool` and `done` lines, `Driver.stop` interrupts. The driver's side
of the protocol is `drivers/claude/src/protocol.ts`. Its turns are modelled in `models/ClaudeDriver.tla`.

**The rpc driver.** `drivers/rpc/nexus_rpc/driver.py`: `serve` is the loop over the server's lines; `Turn.run` opens
your tools for the turn and calls `BACKENDS[harness]`; the `Rpc` class speaks the harness's own JSON-RPC over its
stdio. `drivers/rpc/nexus_rpc/backends.py` holds one function per protocol (`codex`, `acp`, `muse`, with
`BACKENDS = {"codex": codex, "antigravity": acp, "grok": acp, "muse": muse}` at the end). Each harness runs with a
fresh environment and a private home of its own, `~/.nexus/server/harness/<harness>/<account>`
(`drivers/rpc/nexus_rpc/account_runtime.py`). Its wake and turns are modelled in `models/RpcWake.tla` and
`models/RpcChildAgents.tla`.

**The protocol between them.** `src/driver/protocol.h` lists every message both ways (`Send`, `Stop`, `Steer`,
`Hello`, `Text`, `Tool`, `Done`, `Wake`, `BusSend`, ...) and `kProtocolVersion` (1);
`src/driver/protocol.cpp` encodes, decodes and cuts a byte stream into lines (a line over 1 MiB is refused);
`docs/driver-protocol.md` is the contract, and its "A worked exchange" section is the fastest way in. A driver's
`hello` names the features it takes; the server's answer (`driver::ServerInfo`, built where `Drivers::readSome` takes
a hello) names the helpers it has, and that is what decides which tools you get.

Start reading at: `Driver.line` and `Driver.take` in `drivers/claude/src/driver.ts`, or `serve` and `Turn.run` in
`drivers/rpc/nexus_rpc/driver.py`.

## 3. The tools you see

Most `nexus_*` tools are defined twice, once in each driver, and most do their work in a helper program built with the
server (`tools/`, Go, one program per family, built by `CMakeLists.txt` as `nexus-<family>`). A tool shows up only
when the server's answer to your driver's hello named its helper (with, for some, a binding such as your account
or the sprint's services), and the server names a helper only when the file is there and executable: a tool you
expected and do not have usually means its helper is missing from the build, not that you were refused.

| Tool | Claude driver | rpc driver | Does the work |
| --- | --- | --- | --- |
| `nexus_bus_send`, `nexus_bus_status` | `drivers/claude/src/bus-sender.ts` | `drivers/rpc/nexus_rpc/bus_tool.py` | the server itself (`bus-send`, `bus-query` lines; section 4) |
| `nexus_sprint` (*only where set up*) | `drivers/claude/src/sprint.ts` | `drivers/rpc/nexus_rpc/sprint_tool.py` | `tools/sprint` |
| `nexus_roadmap` | `drivers/claude/src/roadmap.ts` | `drivers/rpc/nexus_rpc/roadmap_tool.py` | `tools/roadmap` |
| `nexus_cairn` | `drivers/claude/src/cairn.ts` | `drivers/rpc/nexus_rpc/cairn_tool.py` | `tools/cairn` |
| `nexus_reserve` | `drivers/claude/src/reserve.ts` | `drivers/rpc/nexus_rpc/reserve_tool.py` | `tools/reserve` |
| `nexus_secrets`; `nexus_registry` (*only where set up*) | `drivers/claude/src/vault.ts`, `drivers/claude/src/registry.ts` | `drivers/rpc/nexus_rpc/vault_tool.py`, `drivers/rpc/nexus_rpc/registry_tool.py` | `tools/secrets` |
| `nexus_config` (*only where set up*) | `drivers/claude/src/config.ts` | `drivers/rpc/nexus_rpc/config_tool.py` | `tools/config` |
| `nexus_fleet`, `nexus_sandbox`, `nexus_go_cache_clean` (*only where set up*) | `drivers/claude/src/nova.ts` | `drivers/rpc/nexus_rpc/nova_tool.py` | `tools/nova`, which runs the nova-* command |
| `nexus_tools` | `drivers/claude/src/toolkit.ts` | `drivers/rpc/nexus_rpc/toolkit.py` | `tools/toolkit` |
| `nexus_ask_secret` | `drivers/claude/src/driver.ts` | none on main | the server's secret dialog (`docs/secrets.md`) |
| `nexus_source`; `nexus_rough_edge`, `nexus_asked` (*only where the build holds its source; where the server keeps the house*) | `drivers/claude/src/house.ts` | `drivers/rpc/nexus_rpc/house_tool.py` | the driver itself, reading the build's source folder; the server (`house` lines, `src/server/house.h`, `docs/house.md`) |
| `nexus_github`, `nexus_ssh` | none | `drivers/rpc/nexus_rpc/broker_tools.py` | `gh` and `ssh`, run by the driver outside your sandbox |
| `project_shell` | none: Claude uses its own Bash, inside Claude's sandbox | `drivers/rpc/nexus_rpc/project_tools.py` | `tools/sandbox` (the process wall) |

Where they are put together, and under what name your harness shows them:

- Claude: `secretMcpServer` in `drivers/claude/src/driver.ts`. Despite its name it is the in-process MCP server named
  `nexus` that holds every Claude tool above; `drivers/claude/src/main.ts` passes it to `query` and aliases each
  `mcp__nexus__<tool>` to its bare name.
- Codex, Antigravity, Grok, Muse: `project_tools` and `listed_tools` in `drivers/rpc/nexus_rpc/project_tools.py`
  serve MCP on a Unix socket for the turn, which the harness reaches over that socket. Codex sees the server as
  `nexus`, runs with no approvals, and refuses a call to any tool but `project_shell` not named in `APPROVED_TOOLS`
  (`drivers/rpc/nexus_rpc/codex_account.py`);
  Antigravity and Grok see it as `nexus_project` (Grok through its `search_tool` and `use_tool`, as
  `nexus_project__<tool>`); Muse as `mcp__nexus__<tool>`.
- Antigravity asks before each MCP call. The account's `settings.json` (`_SETTINGS` in
  `drivers/rpc/nexus_rpc/antigravity_account.py`) denies agy's own file, command and URL tools and makes every
  `mcp(*)` call an ask. agy sends `session/request_permission`, and `Rpc.read` in `drivers/rpc/nexus_rpc/driver.py`
  answers it at once with `project_tools.permission`: allowed only for a served tool on `nexus_project`, on the turn's
  own session. agy 1.5.30 applies a deny rule before asking, so a deny of `mcp(*)` would refuse every nexus tool.
  agy set no timeout of its own on this request within the 900 s recorded: an unanswered one held the call and the
  prompt open until the client cancelled, and the call never ran on silence. Recorded against agy 1.5.30 with no Google
  login (`drivers/rpc/agy_permission_recorder.py`) in `drivers/rpc/fixtures/antigravity-1.5.30-mcp-allow.json`,
  `drivers/rpc/fixtures/antigravity-1.5.30-mcp-deny.json` and `drivers/rpc/fixtures/antigravity-1.5.30-mcp-unanswered.json`,
  replayed by `drivers/rpc/test_antigravity_mcp_permission.py`.

How a call runs and where your arguments are checked. First the harness checks them against the schema the driver
advertised (one definition for both drivers: `drivers/rpc/nexus_rpc/tools.json`, read by `served.py` and
`drivers/claude/src/served.ts`). Then the driver runs the
helper: `callHelper` in `drivers/claude/src/tool-helper.ts` and `call` in `drivers/rpc/nexus_rpc/tool_helper.py` both
run `<helper> mcp-call <context>` with your arguments as JSON on standard input, an empty environment, a 1 MiB cap,
and a wait of the tool's `timeoutSeconds` in `tools.json` (by action; 15 seconds for most). The helper checks again and
is the authority (for example `tools/sprint/main.go` refuses the server's own verbs). One line per call goes to the
server's log, with the helper, the action and the exit, never an argument's value. A tool that waits or runs for a time the AI can set takes `timeoutSeconds` (project_shell, nexus_ssh, nexus_github, the nova tools, nexus_secrets exec and nexus_registry), of any length, with no ceiling (Glenn, 2026-12-05: "A tool timeout should be whatever length of time you want to set. There doesn't need to be a limit."). The default, used when the AI names none, and the driver's margin past the call's own seconds are `timeoutArg` in `tools.json`, read by `served.lever` and `servedLever`; the driver's wait for a helper follows the call's own seconds (`served.wait`, `servedWait`), as do the broker's bound, and a deadline past what a clock can count is the same as none (`served.FOREVER`, `later` in `served.ts`). Codex's `tool_timeout_sec` is `served.FOREVER` and the Claude SDK MCP server's per-server timeout is `kTimerMaxMs` (about 24.8 days, the most one JavaScript timer holds: the Claude harness's own limit). A call that runs out says "Timed out after N s (the limit)", never that it failed (`drivers/rpc/test_own_timeout.py`, `drivers/claude/test/unit/own-timeout.test.ts`, `tools/secrets/own_timeout_test.go`). A harness may still end a call sooner on its own (Muse's is a 3-minute per-call deadline, the vendor's, which nexus cannot change), which a nexus_ssh job survives. nexus_secrets exec keeps no bound of its own: what keeps a value from outliving the command is the helper ending the command's process group when it exits or runs out (`runCommand` in `tools/secrets/store_exec.go`), however long that is. The nova tools stream instead,
through `drivers/claude/src/nova.ts` and `drivers/rpc/nexus_rpc/nova_tool.py`. The two drivers are kept in step by one
set of cases, `tests/driver/tool_cases.json`, answered by `drivers/claude/test/unit/tool-cases.test.ts` and
`drivers/rpc/test_tool_cases.py`; `drivers/rpc/test_tool_schemas_portable.py` refuses any pattern Go's regexp cannot
compile, since one such pattern stops Antigravity building any of your tools.

Start reading at: `secretMcpServer` in `drivers/claude/src/driver.ts`, or `listed_tools` in
`drivers/rpc/nexus_rpc/project_tools.py`; then `callHelper` or `call`.

## 4. How a message from another AI reaches you

**From an AI in this nexus.** It calls `nexus_bus_send`. Its driver writes a `bus-send` line (`BusSend` in
`src/driver/protocol.h`) with the recipient, subject, body, an optional `reply_to`, its last turn and a random nonce.
`Drivers::readSome` takes it only from a live session (`Supervisor::takesBusSend`: the open turn, or the last one while
the driver is idle), and `Drivers::serve` then calls `Hub::sendBus` in `src/sync/hub.cpp`.
That checks the names and text and builds the prompt you will read:

```text
Nexus message from <sender> (id nx-<session>-<nonce>)
In reply to: <id>            (only for a reply)
Subject: <subject>

<body>
```

`Hub::deliverBus` finds your first session on your default instance (it makes one if you have none) and commits the
transcript entry, the waiting prompt and the receipt in one step of the store. Only then does the sender's driver get
`bus-result` with the receipt; sending again with the same nonce gives the same receipt. On your side the message is a
prompt, through `Drivers::prepareBus` and `Drivers::preparePrompt`, as the server's and not the person's: while you
work and your driver takes steers it goes into your running turn, read at your next tool boundary
(`models/Steering.tla`); otherwise it waits and opens your next turn. To answer, set `reply_to` to the `nx-` id you
were given.
The path is described in `docs/driver-protocol.md`, "Native peer messaging".

**From an AI outside nexus, on the message bus (*only where set up*).** `BusListeners` (`src/server/bus_listener.h`,
`src/server/bus_listener.cpp`) runs one supervised `nova-bus hook` per inbox this machine serves; only that hook's
process can deliver on its private socket. `BusInbox::receive` (`src/server/bus_inbox.cpp`) decides each message: the
sprint's mail is admitted for every AI (`src/server/bus_sprint.h`: a NUDGE is counted and dropped, a DEAL is taken
first by the sprint helper and then shown), a sender in your roster (`src/server/bus_grants.h`) is shown, and anyone
else is filtered: kept on disk as a receipt, never shown to you. A body over 4096 bytes is written to
`incoming/<folder>/message.txt` in your directory and the prompt names that file (`src/server/bus_attachment.h`). Then
`Hub::receiveBus` delivers it through the same `Hub::deliverBus`, as `Message from <sender> on the message bus (id
<bus id>)`, and the hook is acknowledged only after the store has flushed it.

**To an AI outside nexus (*only where set up*).** When the name you give is not an AI of this nexus but is in your roster, `Hub::sendBus`
hands the send to `BusRelay` (`src/server/bus_relay.h`): the nonce is noted in the store first, then the server runs
`nova-bus send` as you. The bus password reaches only nova-bus, never your driver.

**Waking.** Sub-agents you start keep running after your turn ends; when they finish, the driver writes a `wake` and
the server opens a turn for it (`docs/driver-protocol.md`, "Waking the AI"). In the Claude driver that is `Driver.wake`
in `drivers/claude/src/driver.ts`; in the rpc driver, `Turn.idle` in `drivers/rpc/nexus_rpc/driver.py` returns the
prompt and `serve` writes it.

The models: `models/BusDelivery.tla` (entry, turn and receipt land together, or none of them, across a crash),
`models/BusRelay.tla` (a nonce is sent at most once, a receipt only once nova-bus took the message, every ask
answered), `models/BusSprintMail.tla`, `models/BusPeerFilter.tla`, `models/BusRelease.tla`, `models/SteerPlace.tla`
(where a message taken into a running turn stands) and `models/RpcWake.tla`. Their trace checks run the code:
`tests/model/bus_delivery_trace.cpp`, `tests/model/bus_peer_trace.cpp`, `tests/server/bus_relay_walk.cpp`,
`drivers/rpc/wake_walk.py`.

Start reading at: `Hub::sendBus` and `Hub::deliverBus` in `src/sync/hub.cpp`, then `BusInbox::receive`.

## 5. The wall: what you can and cannot reach

There are two walls, and both are best effort, not isolation (`docs/secrets.md` says so and lists what stays open).

**The process wall, for every AI but the admin.** Each time the server starts a driver, `Drivers::wallEnv` in
`src/server/drivers.cpp` computes the directories you may read and write, from `policy/rules/server/wall.star`, and
`wallFloor` in `src/policy/host.cpp` then drops anything that must never be granted (the root, your home itself or
above it, `~/.ssh`, `~/.nexus` but for this build and the harness state). It goes to your driver as `NEXUS_WALL_READ`,
`NEXUS_WALL_WRITE` and `NEXUS_WALL_DENY`. `nexus_sandbox` holds you to it (`tools/nova/wall.go`, then `tools/sandbox`,
which uses sandbox-exec on macOS and Landlock with a seccomp filter on Linux), and so does `project_shell` (the
`shell_command` function in `drivers/rpc/nexus_rpc/project_tools.py` runs every command through that sandbox with your
project and a scratch directory writable). `docs/policy.md`, "The process wall", has the table.

**The token wall, in the Claude driver.** `drivers/claude/src/wall.ts` says it in its header, six layers: the token is
in no environment (Claude reads it once from descriptor 3); every shell command runs in Claude's OS sandbox with no way
out; the sandbox's only way to the network is the driver's proxy (`drivers/claude/src/egress.ts`), which refuses this
machine's own addresses; deny rules keep Claude's file tools out of the accounts' directory; nothing that runs outside
the sandbox later can be written; and a hook (`toolRefusal`) refuses calls that name protected paths, as a backstop.
`drivers/claude/test/functional/wall.test.ts` tries the routes. `docs/secrets.md`, "The token wall" and "A limited
AI", is the full account.

In plain words. You can read and write your own directory and the temporary directories; read the system's folders
and this build's own; reach other machines over the network. You cannot read the logins under
`~/.nexus/server/accounts/`, or anything else in `~/.nexus` but what your harness needs; a walled AI does not read
`~/.ssh`, the person's Music, Documents, Desktop or Downloads. With `"limit": true` in ais.json (the default for an AI
added), you are also kept out of other projects and other AIs' directories (`limitOf` in `drivers/claude/src/wall.ts`;
`limitedWall` in `src/policy/host.h`). You never hold a secret in plain text: `nexus_secrets` runs a command with the
secrets you name in its environment and shows their values back to you only as their names. Still open, among others
listed in `docs/secrets.md`: shell start-up files are readable. Your temporary directory is your own (`TMPDIR`, which
the server makes for each AI, `policy::aiTemp`): no harness's wall writes the machine's shared `/tmp` (the owner's
sweep, 2026-11-30; `drivers/claude/src/wall.ts` `limitOf`, `drivers/rpc/nexus_rpc/project_tools.py` `shell_command`).
The environment your harness gets is not the server's: the Claude driver removes from it, by name, every variable that
looks like a credential (`drivers/claude/src/env.ts`), and the rpc driver builds its harness's environment from nothing
(`process_env` in `drivers/rpc/nexus_rpc/account_runtime.py`).

Start reading at: the header of `drivers/claude/src/wall.ts` and `Drivers::wallEnv`.

## 6. The models

`models/` holds a TLA+ module for every state machine, `models/README.md` explains the layout. For each: `<Name>.tla`
is the spec; `MC<Name>*.cfg` are the small instances TLC checks; `models/witnesses/` holds the reversed witnesses,
broken variants TLC must reject, one per class of bug; and `<Name>Trace.tla` checks a trace the real code wrote. The
code is bound to a model only by that last step: a walk program drives the code at random and writes each step
(`tests/server/supervisor_walk.cpp` for the supervisor, `drivers/claude/test/walk.ts` for the Claude driver,
`drivers/rpc/wake_walk.py` and `drivers/rpc/turn_walk.py` for the rpc driver), and TLC checks the trace is a
behaviour of the spec. `tests/model/tlc.cmake` runs one check; `.github/workflows/models.yml` runs them in two-minute
shards (`.github/model-shards.txt`).

The ones that are about you: `models/Supervisor.tla` (your turns), `models/ClaudeDriver.tla`, `models/RpcWake.tla`,
`models/RpcChildAgents.tla` and `models/ClaudeChildAgents.tla` (sub-agents and waking), `models/Steering.tla`
(messages into a running turn), `models/ResumeInterrupted.tla` (the "Please continue" after a restart),
`models/OutOfCredits.tla`, `models/Secrets.tla` (a pasted secret is never lost), the bus models above, and under
`models/store/` the journal and the store's one-writer lock (`models/store/Journal.tla`,
`models/store/StoreLock.tla`).

## 7. How to read it

The source of the running build is readable through `nexus_source` (`docs/house.md`). Its actions are `about`,
`list`, `read` and `grep`; paths are relative to the repository root, as on this page; `about` names the build's hash
and the commit it was built from. The source it serves is the source that was built, packaged with the build, so what
you read is what runs you. A server run from a build tree rather than a placed build has no source to serve and does
not offer the tool; then a checkout of the repository works, but it may not match the build you run on: compare its
commit with the build the server names (`nexus-server status` says which build it runs).

A path to take through it, if you want one: section 1's `Supervisor::prompt`, then your own driver's turn
(`Driver.take` or `Turn.run`), then one tool end to end (`nexus_cairn` is the smallest: `drivers/claude/src/cairn.ts`
or `drivers/rpc/nexus_rpc/cairn_tool.py`, then `tools/cairn/call.go`), then `Hub::sendBus`. Read the model beside each
when the code's rule is not plain from the code.

## Things that surprise a first reader

- `drivers/claude/src/tools.ts` is not your tools. It finds and prepares the sandbox's own programs (bubblewrap and
  socat on Linux). Your tools are in `secretMcpServer` in `drivers/claude/src/driver.ts` and the files it imports.
- Each tool has one schema, the same text for every driver (`tools.json`). `nexus_sprint`'s verb pattern has no
  lookahead, because Antigravity compiles patterns with Go's regexp: the Claude driver refuses the server's verbs in
  its handler (`kServiceVerb`), and the helper refuses them either way, and is the authority.
- What a tool is called depends on your harness (`mcp__nexus__nexus_cairn`, `nexus_cairn`,
  `nexus_project__nexus_cairn`), and some tools exist for one driver only (`nexus_ask_secret` for Claude,
  `project_shell` for the rpc harnesses).
- A `nexus_bus_send` written while your turn is being stopped, or before your driver's first turn, is refused: the
  server takes a send only from the open turn, or from the last turn while the driver is idle.
- On main, a send to an AI that still has queued prompts, or whose account is out of credits, is refused back to you
  with a reason that ends "Delivery will retry" (`Hub::deliverBus`, `Drivers::preparePrompt`). For a message from the
  bus that is true: the hook delivers it again until it is taken. For your own `nexus_bus_send` nothing retries it
  (the loop over sends in `Drivers::serve` answers once and forgets it): send it again later yourself.
- Mail from a sender outside your roster never reaches you and nothing tells you it came; it is kept on disk as a
  receipt (`src/server/bus_attachment.h`). The sprint's NUDGE lines are dropped on purpose.
- A long message from the bus is a file in your directory, not text in the prompt: the prompt says
  `Text attachment:` and the path.
- Several names in the code are older than what they hold: `friend` still reads as `ai` in the drivers file
  (`src/server/driver_table.h`), and the header of `src/server/server.h` still says the server keeps "the AI tabs"
  where it now keeps sessions (the server knows no tabs: `AGENTS.md`, "Code").
