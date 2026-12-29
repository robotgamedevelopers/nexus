# A held driver keeps its nexus tools across a swap (row swap-tools)

Found in the read of #2185 (row 1.3, per-seat transport-bound MCP endpoints). Requirement test:
`app/tests/engine_swap_tools_test.cpp` (`app_engine_swap_tools_test`, unit, expected to fail until the fix: it passes only on the line
`SWAP-TOOLS held-driver V1-NOT-MET`, printed at the missing endpoint and nowhere else).

## The fault

With #2185, a v2 harness reaches its tools directly: the stdio MCP command the harness starts (`nc -U <socket>` on
macOS, `nexus-wall-exec dial --socket <path>` or `--fd <N>` on Linux) is joined to a server-side endpoint that
`SeatEndpointManager` owns (`app/engine/seat_endpoints.cpp`: a listening `AF_UNIX` socket at
`<state_dir>/mcp/<ai>/e<pid>-<seq>.sock` or `/var/tmp/nxm-<uid>/...`, or, for a walled Linux driver, the server end of
a socketpair whose other end the harness inherited). The engine maps that endpoint to a credential bound to
`DriverSeatIdentity{ai_name, session_id, is_child}`.

On a live swap (`detach_session_for_handover` in the old engine, `UnifiedServerEngine::open(false, &live_drivers)` in
the new one):

1. the old engine's `close()` calls `seat_endpoints_->shutdown()` and `drivers_->shutdown()`; both close every
   endpoint, the detached sessions' among them (`release_runtime_seat_mcp` runs for every session): the listening
   socket and every accepted stream are closed, the socket file is unlinked, the Claude `claude-mcp.json` and its
   `ep-<id>` directory are removed, the credential is revoked;
2. `DriverSessionManager::open_for_swap` / `recover_from_store` and `reattach_held_driver` adopt the process and build
   a new `Runtime` with no `seat_mcp` and no `child_seat_mcp`; nothing acquires an endpoint for an adopted driver.

The held harness keeps running with an MCP command whose other end is gone: its `nc`/bridge sees EOF and exits, and
every later nexus tool call fails until the harness is started again. On Linux walled drivers it is worse: the
harness's only route is the inherited socketpair end, and nothing can ever reconnect it.

## What v1 does (v1.0.80)

v1 never meets this, by construction. Between the server and every harness sits a v1 *driver* process
(`drivers/claude`, TypeScript; `drivers/rpc`, Python), and the driver is what a swap holds. The harness's tools end in
the driver, not in the server: Claude's nexus tools are an in-process SDK MCP server inside the driver
(`drivers/claude/src/main.ts:208`, `mcpServers: { nexus: nexusMcpServer(mcpStart) }`), and the rpc harnesses' `nc -U`
joins the driver's own socket (`drivers/rpc/nexus_rpc/tool_link.py`, header). A server swap
(`src/server/handover.h`, drain to a quiet point, then the new build) replaces the server behind the driver; the
harness-to-tools connection is never touched.

v1 also has a separate repair path for a tools connection that drops for any reason (roadmap `fa-reconnect`,
`models/ToolLink.tla`, words in `tests/driver/tool_link_cases.json`): at a turn's start the driver reads the
harness's MCP status; Claude is reconnected in process (`reconnectMcpServer`, `drivers/claude/src/tool-link.ts`), Muse
is told `mcpServer/reconnect` (`tool_link.py`); Codex, Grok and Antigravity "have no request that restarts one MCP
server inside a running process", so their host is ended at the next turn's start and a new one started on the same
vendor session ("new-host"). The AI is told in one line either way.

v2 removed the driver process, so the harness's MCP link now ends in the server, and a swap cuts it.

## Can a running harness be told a new MCP address?

| Harness | Where it learns its MCP servers | Can a running process take a new address? |
|---|---|---|
| Claude (`--print --input-format stream-json`) | `--mcp-config <file>`, read at start | Only through the stream-json control channel v2 already speaks (`adapters.cpp` `control_request`): the subtypes the Agent SDK uses for `reconnectMcpServer` (re-runs the configured command, same address) and `setMcpServers` (replaces the set). Not proved against our pinned Claude Code: needs a recorded fixture before it is relied on. |
| Codex (app-server) | `-c mcp_servers.nexus.*` on the command line, at start | No request restarts or re-points one MCP server in a running app-server (v1 `tool_link.py`: replace the host). |
| Grok (ACP) | `mcpServers` in `session/new` / `session/load` | Not in place; a `session/load` of the same session with a new `mcpServers` list is a candidate, unproved (needs a fixture). v1: replace the host. |
| Antigravity (ACP) | `mcpServers` in `session/new` / `session/load`, and `room/.agents/mcp_config.json` (sub-agents) | Same as Grok for the parent; the room file is read when a sub-agent starts, so rewriting it helps only later sub-agents. v1: replace the host. |
| Muse (`muse serve`) | `config.mcpServers` in `session/start` / `session/resume` | `mcpServer/reconnect` reconnects the configured server (same address); no re-point in place. |

So: no harness can be reliably re-pointed at a new address while it runs, and on Linux walled drivers there is no
address at all, only an inherited fd. The only general fix is that **the address the harness holds survives the
swap.**

## The fix

The server-side end of a seat endpoint is part of what is held across a swap, exactly like the driver's stdio.

1. **Detach carries the endpoint.** `detach_session_for_handover` moves the session's `seat_mcp` and
   `child_seat_mcp` out of the runtime into the handover (a new field beside `HandoverProcessState`, or a
   `HeldSeatEndpoint` the engine pairs with it by session id): the listening fd or the server's socketpair end, the
   accepted client streams with their unparsed receive bytes, the socket path, the Claude config path and directory,
   the `(ai_name, session_id, is_child)` it serves. `SeatEndpointManager::detach(session_id, is_child)` removes the
   record from its map without closing anything and without unlinking the socket or the config file. The old
   engine's `close()` then has nothing of a held session's left to close (and must not unlink a detached path).
2. **In-flight calls.** A call still running in the old engine when its endpoint is detached is answered on its
   stream with a JSON-RPC error before the handover (the async jobs end with the old engine). The words are v1's
   ("a call that was running when it dropped got no answer, so run it again"), in Starlark. v1 reaches this only on
   `--interrupt`: its handover drains to a quiet point first, and v2's `save_handover` already refuses while a driver
   is attached and busy.
3. **Adopt re-binds, never re-addresses.** When the new engine adopts a held driver (`open_for_swap`,
   `reattach_held_driver`), it calls `SeatEndpointManager::adopt(held_endpoint)` for each carried endpoint: the fds go
   back into the poll set, a **new** credential is minted for the same `(ai_name, session_id, is_child)` (identity
   still comes from the transport; the old credential died with the old engine's map), and the runtime's `seat_mcp` /
   `child_seat_mcp` is set with the same socket path, dial fd number, command and Claude config path. The harness
   sees nothing: its connection never closed.
4. **Across processes.** Where the swap replaces the app process (not only the engine object), the endpoint fds
   travel the way a held driver's stdio does: as channels of the held process in the core's held table
   (`core/held/held.h`, `ChannelSpec`), lent to the new app epoch. They are opened `SOCK_CLOEXEC`; the handover
   clears that only on the fds it carries, as for stdio. Socket leaf names must not depend on the server's pid
   alone (`e<pid>-<seq>` repeats after an exec in the same pid): name the leaf by endpoint, not by process.
5. **A driver that cannot be carried** (an adoption refused for a changed wall decision, an endpoint whose fds were
   lost) is stopped, as today. A carried endpoint whose session is not adopted is closed by the new engine.
6. **Fallback for a dropped link, any cause** (not the swap path, and its own row, v1's `fa-reconnect`): at a
   turn's start, a harness whose nexus server is down is reconnected where it can be (Claude control request, Muse
   `mcpServer/reconnect`; both re-run the same command at the same, still-served address) and otherwise its host is
   replaced on the same vendor session, the AI told in one line.

State machine: the endpoint lifecycle (Live in engine A, Detached/held, Adopted in engine B, Closed) gets a TLA+
model beside `seat_endpoints.cpp` with reversed witnesses (close() closing a held endpoint; adopt minting no
credential; adopt carrying the old credential) and a seeded trace walk over the real `SeatEndpointManager` and
`DriverSessionManager`, written with the fix, before the code.

## The requirement test

`app_engine_swap_tools_test` (engine over `MockProcessHost`, synthetic endpoints, no sockets, no time): a non-admin
Claude session, its child endpoint, and an admin session are started and answer a tool call; both drivers are
detached, the engine closed, a new engine opened with the held drivers. Then:

- both drivers were adopted, and nothing was spawned again;
- the old credentials name nobody in the new engine;
- each held session has an endpoint in the new engine at the address its harness holds (same socket path, dial fd,
  command, Claude config path), with a new credential bound to the same `(ai_name, session_id, is_child)`;
- the held Claude's `--mcp-config` file is still there, unchanged;
- a tool call from each is answered, and the broker sees the same `ai_name`, `session_id`, `is_child` and `is_admin`
  as before the swap.

Today it stops at the third point: the adoption, no-respawn and dead-credential checks pass, and none of the three held
endpoints exists after the swap (without the stop, the Claude config file is gone too and every call is refused
"unknown or closed seat endpoint"). The fix removes the expected-to-fail mark in the same pull request.
