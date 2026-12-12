# Nova-tools in nexus

Reference: [nova-tools at 07c6fed583](https://github.com/mas-bandwidth/nova-tools/tree/07c6fed583b731a8b2c285d771136d761da68002); the fleet plays at [082ba5ca77](https://github.com/mas-bandwidth/nova-tools/tree/082ba5ca77892e7298dd001b6a1ca1bb1fccbfa5) (tools/fleet/stage.py, held by tools/fleet/check_pin.py).

The MCP catalog and this page use the same manifest. Available means the operation is exposed. Adapted means nexus supplies its own session, storage or delivery semantics. Partial means only the described subset works. Pending verbs have no qualified nexus equivalent.

Shared infrastructure changes require a capability granted to the specific AI by the operator. Discovery and upstream manuals do not confer permissions. See [the driver protocol](driver-protocol.md).

To compare the packaged catalog with upstream, build the eight pinned commands (nova-fleet at the fleet pin), then run `python3 tools/toolkit/check_ports.py --bin-dir /path/to/binaries [--fleet-bin-dir /path/to/nova-fleet-dir]`. The check compares manuals, verbs, all shipped fleet resources and the config schema.

## Adding a nova-* command as a nexus MCP tool

Inside nexus the nexus MCP tools replace the nova-* commands, the same for every harness. Each command moves in one PR with these parts:

1. The helper: `tools/<name>`, a Go program built beside nexus-server that answers `mcp-call <context>` with a JSON request on standard input, calling the pinned nova-tools code rather than rewriting it, and keeping its exit codes and messages. Run a nova-* command only through the one indirection, `novaCommand` (tools/secrets/registry.go), and reach a helper only through the shared callers below: never a path written into a tool. nexus is becoming one executable (Glenn: "nexus is the app. It's the OS"), and its own verbs will replace the helpers and the nova-* programs there alone.
2. The tool: `drivers/rpc/nexus_rpc/<name>_tool.py` (Codex, Antigravity, Grok, Muse) and `drivers/claude/src/<name>.ts` (Claude), each a schema and a call through the shared helper caller (`tool_helper.py`, `tool-helper.ts`), which logs one line per call to the server log: `nexus-mcp: <helper> <action> exit <code>`, never an argument's value.
3. The binding: the server passes the helper's path to the driver in its server message (`src/server/drivers.cpp`, `src/driver/protocol.cpp`).
4. The steering: a row in `policy/nova_steer.py`. Every session's instructions then carry the command's tool, and the command run in a session's shell answers with one line naming the tool and exits 2. Verbs without a row still run the real command.
5. The record: its rows in `tools/toolkit/assets/ports.json`, then `python3 tools/toolkit/check_ports.py --write-page` for this page.
6. The tests: a unit test per tool with a fake runner (argument mapping, error pass-through, and for secrets that no value reaches the AI or the log), red when planted; no real time, sockets, network or outside services.

### After the thin wrapper: native, in server Starlark

Glenn, 2026-11-29: nexus re-implements what AIs use of nova-tools and nova-sprint, so no nova-* program is needed, and it does so the way the client does its UI: "We must stay true to this design philosophy we have developed in the nexus client w. starlark." A tool's behaviour (argument checks, refusals and their words, what to run, how the answer reads) is server Starlark under `policy/rules/server/`. It goes through the same engine, bundle, `nexus-policy apply` (validated, atomic, rolled back by applying again) and reload as the client's UI, so changing a tool needs no new nexus binary and no restart. The C++ server gives that Starlark only small, generic primitives. Not a new Go program, and no more tool logic in a helper.

- Only what AIs use, with the same behaviour and errors. The same test cases run against the thin wrapper and the Starlark version before each switch, and TLA+ covers anything with state.
- Do first what removes the most dependencies. Each switch is reported so it can be deployed.
- Starlark stays pure, as the server's rules are today: no host callbacks, metered steps. A tool is a short exchange. The server sends the event `tool.call` (tool, arguments, AI, account, session directory). The module answers either `{"reply": text, "error": bool}`, or `{"run": [ops], "then": state}`, in which case the server runs the ops, each validated before the first runs, and sends `tool.step` with `then` and the ops' results, at most 16 times. The exchange is a state machine with a TLA+ model.
- A secret's value never enters Starlark. Starlark names secrets, the primitive injects them into the one process it starts, and the same primitive replaces each value in that process's output with its name before Starlark or the log sees it. That keeps the guarantee in the binary, where a module cannot undo it. The refusals, mapping and shaping are Starlark.

Primitives (`op` values a module returns), and what exists today:

| Primitive | What it does | Exists |
| --- | --- | --- |
| the exchange | a driver's tool call reaches the server, and its answer goes back by nonce, like `bus-send`/`bus-result` | the pattern only: `BusSend`/`BusResult` and `AskSecret` in src/driver/protocol.h; tool calls go from the driver straight to a helper today |
| server Starlark host, bundle, apply, reload | load `policy/rules/server.star` and its modules, answer an event, hot-reload a new bundle | yes: src/policy/host.cpp, policy/native (the starlark crate), `nexus-policy apply server`; events such as `app.message`, `app.notice`, `long_turn_seconds` |
| plan validation | validate every op of an answer before running the first | yes for message plans (`messagePlan`, src/policy/application.h); tool ops need their own |
| `exec` | start argv in a directory with an environment, named secrets injected, a deadline, the process group stopped at it, output capped and secret values redacted; returns status and output | in Go only: tools/secrets/store_exec.go (runCommand, limitedBuffer, redact) |
| `secrets.names`, `secrets.decrypt` (for `exec` only) | list a seat's names; open a seat's age-sealed sops file with the login's key, values kept in the binary | in Go only: tools/secrets (sops through the bundled nexus-sops); the server's own account files are src/server/secret_files.h |
| `file.read`, `file.write` | read or atomically replace a file under an allowed root (a store, a config) | partly: the server's durable store and its fs layer (src/store); nothing generic for modules |
| `sql` | one PostgreSQL statement or transaction with parameters, the password a named secret (the registry, the sprint store) | no: nexus_registry runs nova-config today |
| `net.redis` | a command on the fleet bus's Redis, the password a named secret | no: the server's bus listeners start a launcher that holds the Redis connection (src/server/bus_listener.cpp) |
| `log` | one server log line, never a value | yes: `Drivers::log` and the drivers' `nexus-mcp:` line |

## nova-bus

| Upstream verb | Status | nexus operation | Scope | Evidence |
| --- | --- | --- | --- | --- |
| `help` | available | nexus_tools help | Read-only bundled data | tools/toolkit/check_ports.py |
| `hook` | adapted | nexus delivers messages to the receiving session | Addressed AI and receiving session | drivers/claude/test/unit/driver.test.ts |
| `pending` | adapted | nexus_bus_status pending | Current conversation | tests/store/durable_test.cpp |
| `send` | adapted | nexus_bus_send; caller identity and recipient session are server-bound | Addressed AI and receiving session | drivers/claude/test/unit/driver.test.ts |
| `show agents` | adapted | nexus_bus_status show agents | Current conversation | tests/store/durable_test.cpp |
| `show codex-agents` | adapted | nexus_bus_status show codex-agents | Current conversation | tests/store/durable_test.cpp |
| `show codex-wake` | adapted | nexus_bus_status show codex-wake | Current conversation | tests/store/durable_test.cpp |
| `who` | adapted | nexus_bus_status who | Configured nexus AI roster | tests/store/durable_test.cpp |

## nova-cairn

| Upstream verb | Status | nexus operation | Scope | Evidence |
| --- | --- | --- | --- | --- |
| `append` | adapted | nexus_cairn append (session store) | Session corpus or supplied text | tools/cairn/call_test.go |
| `help` | available | nexus_tools help | Read-only bundled data | tools/toolkit/check_ports.py |
| `index` | adapted | nexus_cairn index (session store) | Session corpus or supplied text | tools/cairn/call_test.go |
| `memory check` | adapted | nexus_cairn check | Session corpus or supplied text | tools/cairn/call_test.go |
| `memory search` | adapted | nexus_cairn search (session) or document-search (supplied corpus) | Session corpus or supplied text | tools/cairn/call_test.go |
| `memory stats` | adapted | nexus_cairn stats | Session corpus or supplied text | tools/cairn/call_test.go |
| `memory verify` | adapted | nexus_cairn verify | Session corpus or supplied text | tools/cairn/call_test.go |
| `open` | adapted | nexus_cairn open | Session corpus or supplied text | tools/cairn/call_test.go |
| `receipt` | adapted | nexus_cairn receipt (session store) | Session corpus or supplied text | tools/cairn/call_test.go |
| `self-talk` | adapted | nexus_cairn self-talk | Session corpus or supplied text | tools/cairn/call_test.go |
| `version` | available | nexus_cairn version | Session corpus or supplied text | tools/cairn/call_test.go |

## nova-config

| Upstream verb | Status | nexus operation | Scope | Evidence |
| --- | --- | --- | --- | --- |
| `friend add` | available | nexus_registry friend add (the fleet's registry); also nexus_config friend add (nexus's own records) | The admin, or an AI granted registry.friend.add; recorded under the AI's name | tools/secrets/store_exec_test.go |
| `friend list` | available | nexus_registry friend list (the fleet's registry); also nexus_config friend list (nexus's own records) | Every AI; writes recorded under the AI's name | tools/secrets/store_exec_test.go |
| `friend remove` | available | nexus_registry friend remove (the fleet's registry); also nexus_config friend remove (nexus's own records) | The admin, or an AI granted registry.friend.remove; recorded under the AI's name | tools/secrets/store_exec_test.go |
| `friend set` | available | nexus_registry friend set (the fleet's registry); also nexus_config friend set (nexus's own records) | The admin, or an AI granted registry.friend.set; recorded under the AI's name | tools/secrets/store_exec_test.go |
| `friend show` | available | nexus_registry friend show (the fleet's registry); also nexus_config friend show (nexus's own records) | Every AI; writes recorded under the AI's name | tools/secrets/store_exec_test.go |
| `friend watch` | adapted | nexus_config friend watch (nexus's own records, waitSeconds up to 8); nexus_registry refuses it (a stream): nexus_registry friend list instead | Every AI; writes recorded under the AI's name | tools/secrets/store_exec_test.go |
| `harness add` | available | nexus_registry harness add (the fleet's registry); also nexus_config harness add (nexus's own records) | The admin, or an AI granted registry.harness.add; recorded under the AI's name | tools/secrets/store_exec_test.go |
| `harness list` | available | nexus_registry harness list (the fleet's registry); also nexus_config harness list (nexus's own records) | Every AI; writes recorded under the AI's name | tools/secrets/store_exec_test.go |
| `harness remove` | available | nexus_registry harness remove (the fleet's registry); also nexus_config harness remove (nexus's own records) | The admin, or an AI granted registry.harness.remove; recorded under the AI's name | tools/secrets/store_exec_test.go |
| `harness set` | available | nexus_registry harness set (the fleet's registry); also nexus_config harness set (nexus's own records) | The admin, or an AI granted registry.harness.set; recorded under the AI's name | tools/secrets/store_exec_test.go |
| `harness show` | available | nexus_registry harness show (the fleet's registry); also nexus_config harness show (nexus's own records) | Every AI; writes recorded under the AI's name | tools/secrets/store_exec_test.go |
| `help` | available | nexus_tools help | Read-only bundled data | tools/toolkit/check_ports.py |
| `history` | available | nexus_registry history (the fleet's registry); also nexus_config history (nexus's own records) | Every AI; writes recorded under the AI's name | tools/secrets/store_exec_test.go |
| `inventory` | available | nexus_registry inventory (the fleet's registry; alone it answers a summary, --group <g> or --hosts a,b just those hosts, --list the whole inventory); also nexus_config inventory (nexus's own records) | Every AI; writes recorded under the AI's name | tools/secrets/store_exec_test.go |
| `machine add` | available | nexus_registry machine add (the fleet's registry); also nexus_config machine add (nexus's own records) | The admin only in nexus_registry (a machine row is a host the fleet's plays log into as the fleet login, and its runners; no capability grants it); nexus_config machine add with config.machine.add | tools/secrets/store_exec_test.go |
| `machine list` | available | nexus_registry machine list (the fleet's registry); also nexus_config machine list (nexus's own records) | Every AI; writes recorded under the AI's name | tools/secrets/store_exec_test.go |
| `machine remove` | available | nexus_registry machine remove (the fleet's registry); also nexus_config machine remove (nexus's own records) | The admin only in nexus_registry (a machine row is a host the fleet's plays log into as the fleet login, and its runners; no capability grants it); nexus_config machine remove with config.machine.remove | tools/secrets/store_exec_test.go |
| `machine set` | available | nexus_registry machine set (the fleet's registry); also nexus_config machine set (nexus's own records) | The admin only in nexus_registry (a machine row is a host the fleet's plays log into as the fleet login, and its runners; no capability grants it); nexus_config machine set with config.machine.set | tools/secrets/store_exec_test.go |
| `machine show` | available | nexus_registry machine show (the fleet's registry); also nexus_config machine show (nexus's own records) | Every AI; writes recorded under the AI's name | tools/secrets/store_exec_test.go |
| `model add` | available | nexus_registry model add (the fleet's registry); also nexus_config model add (nexus's own records) | The admin, or an AI granted registry.model.add; recorded under the AI's name | tools/secrets/store_exec_test.go |
| `model list` | available | nexus_registry model list (the fleet's registry); also nexus_config model list (nexus's own records) | Every AI; writes recorded under the AI's name | tools/secrets/store_exec_test.go |
| `model remove` | available | nexus_registry model remove (the fleet's registry); also nexus_config model remove (nexus's own records) | The admin, or an AI granted registry.model.remove; recorded under the AI's name | tools/secrets/store_exec_test.go |
| `model set` | available | nexus_registry model set (the fleet's registry); also nexus_config model set (nexus's own records) | The admin, or an AI granted registry.model.set; recorded under the AI's name | tools/secrets/store_exec_test.go |
| `model show` | available | nexus_registry model show (the fleet's registry); also nexus_config model show (nexus's own records) | Every AI; writes recorded under the AI's name | tools/secrets/store_exec_test.go |
| `provider add` | available | nexus_registry provider add (the fleet's registry); also nexus_config provider add (nexus's own records) | The admin, or an AI granted registry.provider.add; recorded under the AI's name; without the admin mark never --url, --models_url, --balance_url or --key | tools/secrets/store_exec_test.go |
| `provider list` | available | nexus_registry provider list (the fleet's registry); also nexus_config provider list (nexus's own records) | Every AI; writes recorded under the AI's name | tools/secrets/store_exec_test.go |
| `provider remove` | available | nexus_registry provider remove (the fleet's registry); also nexus_config provider remove (nexus's own records) | The admin, or an AI granted registry.provider.remove; recorded under the AI's name | tools/secrets/store_exec_test.go |
| `provider set` | available | nexus_registry provider set (the fleet's registry); also nexus_config provider set (nexus's own records) | The admin, or an AI granted registry.provider.set; recorded under the AI's name; without the admin mark never --url, --models_url, --balance_url or --key | tools/secrets/store_exec_test.go |
| `provider show` | available | nexus_registry provider show (the fleet's registry); also nexus_config provider show (nexus's own records) | Every AI; writes recorded under the AI's name | tools/secrets/store_exec_test.go |
| `rented add` | available | nexus_registry rented add (the fleet's registry); also nexus_config rented add (nexus's own records) | The admin, or an AI granted registry.rented.add; recorded under the AI's name | tools/secrets/store_exec_test.go |
| `rented list` | available | nexus_registry rented list (the fleet's registry); also nexus_config rented list (nexus's own records) | Every AI; writes recorded under the AI's name | tools/secrets/store_exec_test.go |
| `rented remove` | available | nexus_registry rented remove (the fleet's registry); also nexus_config rented remove (nexus's own records) | The admin, or an AI granted registry.rented.remove; recorded under the AI's name | tools/secrets/store_exec_test.go |
| `rented set` | available | nexus_registry rented set (the fleet's registry); also nexus_config rented set (nexus's own records) | The admin, or an AI granted registry.rented.set; recorded under the AI's name | tools/secrets/store_exec_test.go |
| `rented show` | available | nexus_registry rented show (the fleet's registry); also nexus_config rented show (nexus's own records) | Every AI; writes recorded under the AI's name | tools/secrets/store_exec_test.go |
| `schema` | available | nexus_tools schema with tool config: {"action":"schema","tool":"config"} (upstream reference SQL) | Read-only bundled data | tools/toolkit/check_ports.py |
| `service add` | available | nexus_registry service add (the fleet's registry); also nexus_config service add (nexus's own records) | The admin only in nexus_registry (a new row is a new command run as the fleet login; no capability grants it); nexus_config service add with config.service.add | tools/secrets/store_exec_test.go |
| `service list` | available | nexus_registry service list (the fleet's registry); also nexus_config service list (nexus's own records) | Every AI; writes recorded under the AI's name | tools/secrets/store_exec_test.go |
| `service remove` | available | nexus_registry service remove (the fleet's registry); also nexus_config service remove (nexus's own records) | The admin, or an AI granted registry.service.remove.<name> for that row; recorded under the AI's name | tools/secrets/store_exec_test.go |
| `service set` | available | nexus_registry service set (the fleet's registry); also nexus_config service set (nexus's own records) | The admin, or an AI granted registry.service.set.<name> for that row, setting only --enabled, --every and --keepalive (a row turned on whose command or environment names a path an AI may write is refused); recorded under the AI's name | tools/secrets/store_exec_test.go |
| `service show` | available | nexus_registry service show (the fleet's registry); also nexus_config service show (nexus's own records) | Every AI; writes recorded under the AI's name | tools/secrets/store_exec_test.go |

## nova-fleet

| Upstream verb | Status | nexus operation | Scope | Evidence |
| --- | --- | --- | --- | --- |
| `admin-login` | available | nexus_fleet admin-login | The admin, or an AI granted fleet.run.admin-login (that play only, with --check, --diff, one plain argument and -l/--limit after --; never --inventory or other ansible-playbook flags); runs the installed nova-fleet, its output streamed back; reads the record as nexus_registry does (the registry's address and password from the server) | tools/nova/main_test.go |
| `ai-logins` | available | nexus_fleet ai-logins | The admin, or an AI granted fleet.run.ai-logins (that play only, with --check, --diff, one plain argument and -l/--limit after --; never --inventory or other ansible-playbook flags); runs the installed nova-fleet, its output streamed back; reads the record as nexus_registry does (the registry's address and password from the server) | tools/nova/main_test.go |
| `ai-users-macos` | available | nexus_fleet ai-users-macos | The admin, or an AI granted fleet.run.ai-users-macos (that play only, with --check, --diff, one plain argument and -l/--limit after --; never --inventory or other ansible-playbook flags); runs the installed nova-fleet, its output streamed back; reads the record as nexus_registry does (the registry's address and password from the server) | tools/nova/main_test.go |
| `audit` | available | nexus_fleet audit | The admin, or an AI granted fleet.run.audit (that play only, with --check, --diff, one plain argument and -l/--limit after --; never --inventory or other ansible-playbook flags); runs the installed nova-fleet, its output streamed back; reads the record as nexus_registry does (the registry's address and password from the server) | tools/nova/main_test.go |
| `check` | available | nexus_fleet check | Every AI; runs the installed nova-fleet, its output streamed back | tools/nova/main_test.go |
| `ci-rules` | available | nexus_fleet ci-rules | The admin, or an AI granted fleet.run.ci-rules (that play only, with --check, --diff, one plain argument and -l/--limit after --; never --inventory or other ansible-playbook flags); runs the installed nova-fleet, its output streamed back; reads the record as nexus_registry does (the registry's address and password from the server) | tools/nova/main_test.go |
| `commit-guard` | available | nexus_fleet commit-guard | The admin only (no capability grants it: it runs as the server's login outside the wall); runs the installed nova-fleet, its output streamed back | tools/nova/main_test.go |
| `github-runners` | available | nexus_fleet github-runners | The admin, or an AI granted fleet.run.github-runners (that play only, with --check, --diff, one plain argument and -l/--limit after --; never --inventory or other ansible-playbook flags); runs the installed nova-fleet, its output streamed back; reads the record as nexus_registry does (the registry's address and password from the server) | tools/nova/main_test.go |
| `health` | available | nexus_fleet health | The admin, or an AI granted fleet.run.health (that play only, with --check, --diff, one plain argument and -l/--limit after --; never --inventory or other ansible-playbook flags); runs the installed nova-fleet, its output streamed back; reads the record as nexus_registry does (the registry's address and password from the server) | tools/nova/main_test.go |
| `help` | available | nexus_fleet help | Every AI; runs the installed nova-fleet, its output streamed back | tools/nova/main_test.go |
| `install` | available | nexus_fleet install | The admin, or an AI granted fleet.run.install (that play only, with --check, --diff, one plain argument and -l/--limit after --; never --inventory or other ansible-playbook flags); runs the installed nova-fleet, its output streamed back; reads the record as nexus_registry does (the registry's address and password from the server) | tools/nova/main_test.go |
| `join` | available | nexus_fleet join | The admin, or an AI granted fleet.run.join (that play only, with --check, --diff, one plain argument and -l/--limit after --; never --inventory or other ansible-playbook flags); runs the installed nova-fleet, its output streamed back; reads the record as nexus_registry does (the registry's address and password from the server) | tools/nova/main_test.go |
| `netwatch` | available | nexus_fleet netwatch | The admin, or an AI granted fleet.run.netwatch (that play only, with --check, --diff, one plain argument and -l/--limit after --; never --inventory or other ansible-playbook flags); runs the installed nova-fleet, its output streamed back; reads the record as nexus_registry does (the registry's address and password from the server) | tools/nova/main_test.go |
| `nexus-bwrap-apparmor` | available | nexus_fleet nexus-bwrap-apparmor | The admin, or an AI granted fleet.run.nexus-bwrap-apparmor (that play only, with --check, --diff, one plain argument and -l/--limit after --; never --inventory or other ansible-playbook flags); runs the installed nova-fleet, its output streamed back; reads the record as nexus_registry does (the registry's address and password from the server) | tools/nova/main_test.go |
| `openssh` | available | nexus_fleet openssh | The admin, or an AI granted fleet.run.openssh (that play only, with --check, --diff, one plain argument and -l/--limit after --; never --inventory or other ansible-playbook flags); runs the installed nova-fleet, its output streamed back; reads the record as nexus_registry does (the registry's address and password from the server) | tools/nova/main_test.go |
| `plays` | available | nexus_fleet plays | Every AI; runs the installed nova-fleet, its output streamed back | tools/nova/main_test.go |
| `postgres` | available | nexus_fleet postgres | The admin, or an AI granted fleet.run.postgres (that play only, with --check, --diff, one plain argument and -l/--limit after --; never --inventory or other ansible-playbook flags); runs the installed nova-fleet, its output streamed back; reads the record as nexus_registry does (the registry's address and password from the server) | tools/nova/main_test.go |
| `prompt` | available | nexus_fleet prompt | The admin, or an AI granted fleet.run.prompt (that play only, with --check, --diff, one plain argument and -l/--limit after --; never --inventory or other ansible-playbook flags); runs the installed nova-fleet, its output streamed back; reads the record as nexus_registry does (the registry's address and password from the server) | tools/nova/main_test.go |
| `push-guard` | available | nexus_fleet push-guard | The admin, or an AI granted fleet.run.push-guard (that play only, with --check, --diff, one plain argument and -l/--limit after --; never --inventory or other ansible-playbook flags); runs the installed nova-fleet, its output streamed back; reads the record as nexus_registry does (the registry's address and password from the server) | tools/nova/main_test.go |
| `redis` | available | nexus_fleet redis | The admin, or an AI granted fleet.run.redis (that play only, with --check, --diff, one plain argument and -l/--limit after --; never --inventory or other ansible-playbook flags); runs the installed nova-fleet, its output streamed back; reads the record as nexus_registry does (the registry's address and password from the server) | tools/nova/main_test.go |
| `rented` | available | nexus_fleet rented | Every AI; runs the installed nova-fleet, its output streamed back; reads the record as nexus_registry does (the registry's address and password from the server) | tools/nova/main_test.go |
| `runner-packages` | available | nexus_fleet runner-packages | The admin, or an AI granted fleet.run.runner-packages (that play only, with --check, --diff, one plain argument and -l/--limit after --; never --inventory or other ansible-playbook flags); runs the installed nova-fleet, its output streamed back; reads the record as nexus_registry does (the registry's address and password from the server) | tools/nova/main_test.go |
| `sdk-toolchain` | available | nexus_fleet sdk-toolchain | The admin, or an AI granted fleet.run.sdk-toolchain (that play only, with --check, --diff, one plain argument and -l/--limit after --; never --inventory or other ansible-playbook flags); runs the installed nova-fleet, its output streamed back; reads the record as nexus_registry does (the registry's address and password from the server) | tools/nova/main_test.go |
| `seat` | available | nexus_fleet seat | The admin, or an AI granted fleet.run.seat (that play only, with --check, --diff, one plain argument and -l/--limit after --; never --inventory or other ansible-playbook flags); runs the installed nova-fleet, its output streamed back; reads the record as nexus_registry does (the registry's address and password from the server) | tools/nova/main_test.go |
| `secrets-refresh` | available | nexus_fleet secrets-refresh | The admin, or an AI granted fleet.run.secrets-refresh (that play only, with --check, --diff, one plain argument and -l/--limit after --; never --inventory or other ansible-playbook flags); runs the installed nova-fleet, its output streamed back; reads the record as nexus_registry does (the registry's address and password from the server) | tools/nova/main_test.go |
| `services` | available | nexus_fleet services | The admin, or an AI granted fleet.run.services (that play only, with --check, --diff, one plain argument and -l/--limit after --; never --inventory or other ansible-playbook flags); runs the installed nova-fleet, its output streamed back; reads the record as nexus_registry does (the registry's address and password from the server) | tools/nova/main_test.go |
| `show` | available | nexus_fleet show | Every AI; runs the installed nova-fleet, its output streamed back | tools/nova/main_test.go |
| `ssh-names` | available | nexus_fleet ssh-names | The admin, or an AI granted fleet.run.ssh-names (that play only, with --check, --diff, one plain argument and -l/--limit after --; never --inventory or other ansible-playbook flags); runs the installed nova-fleet, its output streamed back; reads the record as nexus_registry does (the registry's address and password from the server) | tools/nova/main_test.go |
| `sshd` | available | nexus_fleet sshd | The admin, or an AI granted fleet.run.sshd (that play only, with --check, --diff, one plain argument and -l/--limit after --; never --inventory or other ansible-playbook flags); runs the installed nova-fleet, its output streamed back; reads the record as nexus_registry does (the registry's address and password from the server) | tools/nova/main_test.go |
| `tailscale` | available | nexus_fleet tailscale | The admin, or an AI granted fleet.run.tailscale (that play only, with --check, --diff, one plain argument and -l/--limit after --; never --inventory or other ansible-playbook flags); runs the installed nova-fleet, its output streamed back; reads the record as nexus_registry does (the registry's address and password from the server) | tools/nova/main_test.go |
| `trial-assets` | available | nexus_fleet trial-assets | The admin, or an AI granted fleet.run.trial-assets (that play only, with --check, --diff, one plain argument and -l/--limit after --; never --inventory or other ansible-playbook flags); runs the installed nova-fleet, its output streamed back; reads the record as nexus_registry does (the registry's address and password from the server) | tools/nova/main_test.go |
| `trial-users` | available | nexus_fleet trial-users | The admin, or an AI granted fleet.run.trial-users (that play only, with --check, --diff, one plain argument and -l/--limit after --; never --inventory or other ansible-playbook flags); runs the installed nova-fleet, its output streamed back; reads the record as nexus_registry does (the registry's address and password from the server) | tools/nova/main_test.go |
| `up` | available | nexus_fleet up | The admin only (no capability grants it: it runs as the server's login outside the wall); runs the installed nova-fleet, its output streamed back; reads the record as nexus_registry does (the registry's address and password from the server) | tools/nova/main_test.go |
| `windows-runners` | available | nexus_fleet windows-runners | The admin, or an AI granted fleet.run.windows-runners (that play only, with --check, --diff, one plain argument and -l/--limit after --; never --inventory or other ansible-playbook flags); runs the installed nova-fleet, its output streamed back; reads the record as nexus_registry does (the registry's address and password from the server) | tools/nova/main_test.go |

## nova-go-cache-clean

| Upstream verb | Status | nexus operation | Scope | Evidence |
| --- | --- | --- | --- | --- |
| `clean` | available | nexus_go_cache_clean clean | Every AI; runs the login's installed nova-go-cache-clean (macOS) | tools/nova/main_test.go |
| `dry-run` | available | nexus_go_cache_clean dry-run | Every AI; runs the login's installed nova-go-cache-clean (macOS) | tools/nova/main_test.go |

## nova-reserve

| Upstream verb | Status | nexus operation | Scope | Evidence |
| --- | --- | --- | --- | --- |
| `help` | available | nexus_tools help | Read-only bundled data | tools/toolkit/check_ports.py |
| `run` | adapted | nexus_reserve run; `slots` is the number to take (nova-reserve run takes one, or every slot with --exclusive; its --slots only checks the capacity); no slot is exit 75 | Every AI, no grant: the bound project in the packaged wall, network denied; bounded wait and expiring job-owned slot | tools/reserve/functional_test.go |
| `set` | adapted | nexus_reserve set; explicit reserve.set grant; live leases survive a capacity decrease | Explicit reserve.set grant for the calling AI | tools/reserve/main_test.go |
| `status` | adapted | nexus_reserve status; capacity and caller-owned lease | Calling session and host pool | tools/reserve/main_test.go |

## nova-roadmap

| Upstream verb | Status | nexus operation | Scope | Evidence |
| --- | --- | --- | --- | --- |
| `check` | available | nexus_roadmap check | Supplied text only | tools/roadmap/call_test.go |
| `example` | available | nexus_roadmap example | Supplied text only | tools/roadmap/call_test.go |
| `help` | available | nexus_roadmap help | Read-only bundled data | tools/toolkit/check_ports.py |
| `render` | available | nexus_roadmap render | Supplied text only | tools/roadmap/call_test.go |
| `version` | available | nexus_roadmap version | Supplied text only | tools/roadmap/call_test.go |

## nova-sandbox

| Upstream verb | Status | nexus operation | Scope | Evidence |
| --- | --- | --- | --- | --- |
| `check` | available | nexus_sandbox check | Every AI; runs the packaged nexus-sandbox (nova-sandbox's code) | tools/nova/main_test.go |
| `help` | available | nexus_sandbox help | Every AI; runs the packaged nexus-sandbox (nova-sandbox's code) | tools/nova/main_test.go |
| `probe` | available | nexus_sandbox probe | Every AI; runs the packaged nexus-sandbox (nova-sandbox's code) | tools/nova/main_test.go |
| `run` | available | nexus_sandbox run | Every AI; runs the packaged nexus-sandbox (nova-sandbox's code) | tools/nova/main_test.go |

## nova-secrets

| Upstream verb | Status | nexus operation | Scope | Evidence |
| --- | --- | --- | --- | --- |
| `exec` | adapted | nexus_secrets exec (only, command, cwd): the server login's store and seat; output returned with each value printed as-is replaced by its name (hygiene, not a wall); or a named operator job | The admin AI, and an AI granted the explicit secrets.exec capability; runs on the server in the session's directory; a named job needs secrets.exec.JOB | tools/secrets/mcp_exec_test.go |
| `grant` | available | nexus_secrets grant | Selected AI and account; explicit secrets.grant capability | tests/driver/vault_package.py |
| `help` | available | nexus_tools help | Read-only bundled data | tools/toolkit/check_ports.py |
| `init` | adapted | nexus_secrets init | Selected AI and account; explicit secrets.init capability | tests/driver/vault_package.py |
| `names` | available | nexus_secrets names; the AI's vault on its account, and an empty one says which vault it read | Selected AI and account | tests/driver/vault_package.py |
| `seat add` | available | nexus_secrets seat add | Selected AI and account; explicit secrets.seat.add capability | tests/driver/vault_package.py |
| `seat list` | available | nexus_secrets seat list | Selected AI and account | tests/driver/vault_package.py |
| `seat remove` | available | nexus_secrets seat remove | Selected AI and account; explicit secrets.seat.remove capability | tests/driver/vault_package.py |
| `set` | adapted | nexus_secrets set directs the owner to the masked /secrets set NAME popup | Selected AI and account | tests/driver/vault_package.py |

## nova-sprint

| Upstream verb | Status | nexus operation | Scope | Evidence |
| --- | --- | --- | --- | --- |
| `next` | adapted | nexus_sprint next | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/functional_test.go |
| `check` | adapted | nexus_sprint check | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `up` | adapted | nexus_sprint up | The admin only (its steps run nova-fleet's plays and start the sprint's services as the server's login, outside the wall; no capability grants it), host-side with the sprint service's bus and store access | tools/sprint/main_test.go |
| `hook` | adapted | nexus_sprint hook | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/functional_test.go |
| `wake` | adapted | nexus_sprint wake | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `unhook` | adapted | nexus_sprint unhook | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `help` | adapted | nexus_sprint help | Read-only, any AI | tools/sprint/main_test.go |
| `version` | adapted | nexus_sprint version | Read-only, any AI | tools/sprint/main_test.go |
| `take` | adapted | nexus_sprint take | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/functional_test.go |
| `finish` | adapted | nexus_sprint finish | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/functional_test.go |
| `read` | adapted | nexus_sprint read | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `report` | adapted | nexus_sprint report | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `release` | adapted | nexus_sprint release | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `beat` | adapted | nexus_sprint beat | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `show` | adapted | nexus_sprint show; a summary of at most 16 KB by default, full: true for nova-sprint's whole output | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `queue` | adapted | nexus_sprint queue; a summary of at most 16 KB by default (counts by state and stream, the first 40 producers) whenever the queue has more than 40, full: true for nova-sprint's whole output | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `stream add` | adapted | nexus_sprint stream add | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `stream set` | adapted | nexus_sprint stream set | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `stream remove` | adapted | nexus_sprint stream remove | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `add` | adapted | nexus_sprint add | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `judge` | adapted | nexus_sprint judge | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `land` | adapted | nexus_sprint land | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `hold` | adapted | nexus_sprint hold | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `unhold` | adapted | nexus_sprint unhold | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `retire` | adapted | nexus_sprint retire | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `priority` | adapted | nexus_sprint priority | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `drop` | adapted | nexus_sprint drop | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `relink` | adapted | nexus_sprint relink | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `replace` | adapted | nexus_sprint replace | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `policy set` | adapted | nexus_sprint policy set | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `policy activate` | adapted | nexus_sprint policy activate | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `policy show` | adapted | nexus_sprint policy show | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `policy check` | adapted | nexus_sprint policy check | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `stop` | adapted | nexus_sprint stop | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `start` | adapted | nexus_sprint start | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `stats reset` | adapted | nexus_sprint stats reset | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `identity` | adapted | nexus_sprint identity; with no flags, any AI reads it (from show's snapshot when its row is a worker's) | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `backup` | adapted | nexus_sprint backup | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `restore` | adapted | nexus_sprint restore | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `clear` | adapted | nexus_sprint clear | As the calling AI, run host-side with the sprint service's bus and store access; hooks in again after a new bus hook | tools/sprint/main_test.go |
| `run` | pending | — | A server service (services.json), never an AI's call | docs/service-migration.md |
| `worker` | pending | — | A server service (services.json), never an AI's call | docs/service-migration.md |
| `dash` | pending | — | A server service (services.json), never an AI's call | docs/service-migration.md |
