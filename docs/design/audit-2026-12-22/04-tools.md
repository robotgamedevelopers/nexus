# 04 - MCP tool parity, v1 vs v2 (e78f32ba9)

## 1. Summary

In the integrated build no AI can reach the v2 broker. And the broker the engine builds has no process runner, no TLS transport and no credentials, so most tools only answer an error.
Of 29 v1 tools: 6 missing, 4 stubs that report made-up success, 17 partial (the code exists but is unwired or has the wrong schema), and 2 real (nexus_duty, nexus_ui). The timers and board paths are the strongest parts.
Outbound services (mail, bsky, discord, ssh, github) still have no TLS or credential path. The earlier finding (whole H3 / fable H16) still stands.

Method: v1 schemas come from drivers/rpc/nexus_rpc/tools.json and drivers/claude/src/*.ts. The v2 tool list comes from app/broker/mcp_server.cpp:185-233, and its wiring from app/engine/engine.cpp:1608-1667. The engine is the only production owner of an McpServer (grep of `BrokerConfig`: engine.cpp:1610, plus broker_main.cpp and cutover_e2e.cpp, and nothing launches nexus_broker_host). Nothing was built or run.

## 2. Parity table

"Engine" means the broker as app/engine/engine.cpp:1610-1667 configures it: no process_runner, tls_transport, session_host, peer_bus_host, child batch, vault, accounts or nova_bin_dir. enable_host_nova_bridge is left at its default of true (policy.h:80).

| Tool | v1 | v2 | State | Gaps |
|---|---|---|---|---|
| nexus_bus_send | tools.json `nexus_bus_send`; drivers/claude/src/bus-sender.ts | mcp_server.cpp:203-205; timer_tools.cpp:86; ssh_github.cpp:1333-1367 | partial | Timed sends (at/in/every/key) are real (bus_timer_port.h:21). A plain send goes to the nova-bus bridge with a null runner and always fails. `reply_to` was renamed `re`. There is no v1 receipt (id plus stage). |
| nexus_bus_status | tools.json (19 actions) | mcp_server.cpp:83-130; ssh_github.cpp:1368-1393 | partial | board and board all/post/read/save/take, scheduled and cancel are real. who, pending and show go to the bridge and fail. These are missing: delivery (in engine mode), status, notify, start, restart, name, show sessions, show agents, show codex-agents, show codex-wake. The fields taking, on, off and after are missing. |
| nexus_cairn | tools.json (12 actions, typed fields) | mcp_server.cpp:208; ssh_github.cpp:1408-1424 | partial | Generic {action,args} schema. `--as` is appended, but nova-cairn has no such flag (tools/cairn/*.go flag sets). text, entry and query are dropped. Null runner. |
| nexus_config | tools.json | mcp_server.cpp:209, 240-247; ssh_github.cpp:1134-1182, 1255-1269 | partial | The engine sets no config_sidecar, so only friend watch is let through. Every structured action is refused with "local config helper is not configured". |
| nexus_registry | tools.json; tools/secrets/registry.go | mcp_server.cpp:210; registry_tool.cpp; ssh_github.cpp:1184-1249 | partial | The code is a faithful port with grants. The engine's runner is null, so it always errors. |
| nexus_fleet | drivers/claude/src/nova.ts (nexus-nova mcp-call, admin/fleet.run) | mcp_server.cpp:212; ssh_github.cpp:1436-1442 | partial | No admin or fleet.run check (policy.cpp:1661-1669). Default timeout 120 s with a 3600 s cap, against v1's 10800 s default with no cap. No streaming. Null runner. |
| nexus_reserve | tools.json (typed: argv, lease, slots, ...) | mcp_server.cpp:213; ssh_github.cpp:1443-1446 | partial | The typed fields are refused. No reserve.set grant check. It calls `nova-reserve <verb> --as`, but the in-tree helper accepts only `mcp-call` (tools/reserve/main.go:344). Null runner. |
| nexus_sandbox | tools.json (read, write, netDeny, argv, ...) | mcp_server.cpp:214; ssh_github.cpp:1447-1450 | partial | The typed fields are refused. It does not pass the work directory or the packaged wall the way v1 does (nova.ts:27-31). Null runner. |
| nexus_secrets | tools.json; tools/secrets | mcp_server.cpp:191; ssh_github.cpp:916-1093 | stub | exec runs the command without the secret values and reports success (finding H2). names always says "(no configured secret names)". set needs a vault host, and the engine has none. The v1 per-name grants are gone. |
| nexus_ask_secret | tools.json | MISSING | missing | Not in the registry. Its `account` field would also trip the spoof filter (mcp_server.cpp:176). |
| nexus_sprint | tools.json (action, args, stdin, full) | mcp_server.cpp:211; ssh_github.cpp:1394-1407 | partial | stdin is refused and full is ignored. No hook-current check. Null runner. |
| nexus_tools | tools.json (catalog/help/plays/show/schema/plan/check/probe) | mcp_server.cpp:201; ssh_github.cpp:1324-1331 | stub | Every action returns a fixed "HostNovaBridge active: ..." success. |
| nexus_roadmap | tools.json (data, page, dataPath, ...) | mcp_server.cpp:215; ssh_github.cpp:1451-1454 | partial | It runs `nova-roadmap <verb> --as <ai>`. nova-roadmap's flag sets have no `-as` (tools/roadmap/main.go:157-167), so the call is refused. The typed fields are refused. |
| nexus_go_cache_clean | tools.json (cache required, ages) | mcp_server.cpp:216; ssh_github.cpp:1455-1462 | partial | `cache` is not required and the age fields are refused. 120 s timeout. Null runner. |
| nexus_duty | bus-sender.ts; src/sync/hub.cpp setDuty | mcp_server.cpp:252-254, 578; bus_duty_host.h:44-79 | real | Wired at engine.cpp:1665-1666. Same schema and words. |
| nexus_own | tools.json; src/sync/ledger.cpp | ssh_github.cpp:526-618 | partial | Held in memory per McpServer and lost on restart. ended-work-<n> release is refused. In engine mode, list leaves out conversations, messages and presence. |
| nexus_asked | house.ts:333-388; src/server/house.cpp | MISSING | missing | The parity test says "expected to fail until ported" (tests/behaviour/v1-parity/asked/CMakeLists.txt:3). |
| nexus_rough_edge | house.ts:16, 520 | MISSING | missing | Same (rough-edge/CMakeLists.txt:5). |
| nexus_source | house.ts:82-330 | MISSING | missing | Same (source/CMakeLists.txt:3-5). |
| nexus_ui | house.ts:389-445 | mcp_server.cpp:197; ui_tool.cpp | real | Only when local_roster_window is set (engine.cpp:1639-1659). Parity 54/60. |
| nexus_health | drivers/claude/src/health.ts | status_tools.cpp:179-182 | stub | Formats CallerContext.health, which production never fills, so it always answers "Tools: up ... Sub-agents: none running ... no usage". |
| nexus_version | src/server/server.cpp formatVersionReply | status_tools.cpp:169-177 | stub | caller.versions is never filled, so it always says "server: unknown (build none) / client: none connected". |
| nexus_mail | tools.json; src/server/mail_call.cpp | social_services.cpp:493-700 | partial | There is no TLS transport, no accounts and no secret source, so it always fails. |
| nexus_bsky | tools.json; src/server/bsky_call.cpp | social_services.cpp:281-490 | partial | Same. |
| nexus_discord | house.ts:446-508 | social_services.cpp:703+ | partial | Same. |
| nexus_ssh | tools.json (vaultJob, secret, ...) | ssh_github.cpp:694-850 | partial | vaultJob and secret are refused. ssh_hosts is never filled. The agent socket has nothing serving it. Null runner. |
| nexus_github | tools.json | ssh_github.cpp:851-915 | partial | No token is injected and the config dir is empty. /usr/bin/gh is hardcoded. Null runner. |
| nexus_child_batch | tools.json (submit/status/wait/results/cancel) | batch_tool.h; batch_grok_tool.h:20-35 | missing (prod) | BatchToolHost::install is called only in tests (app/tests/broker_batch_test.cpp:71, child-batch/v2_binding.cpp:184). |
| project_shell | tools.json | MISSING | missing | Named in the driver prompts (wall_spec.cpp:286, 296, 859) but served by nothing. |
| (v2 only) nexus_session_open | none | mcp_server.cpp:198; ssh_github.cpp:1095-1132 | stub-refuses | Advertised, but session_host is null in the engine, so every call is refused. |

## 3. Findings (by severity)

### Critical

C1. No AI reaches the broker in the integrated build.
- Claude starts with no MCP config (app/drivers/wall_spec.cpp:1307-1328), and the Codex overrides add none (wall_spec.cpp:1336-1340).
- No production caller passes `dial_fd` or `mcp_socket` (only sessions.cpp:1051-1057 reads them).
- `issue_driver_credential` and `handle_driver_rpc` (engine.cpp:2552-2597) have no caller outside tests.
- The only live entry is the window link's `nexus.mcp` channel. It binds every call to `transport_caller()`, which is the roster owner, the person (engine.cpp:4282-4284, engine.h:235). Any client on that channel acts as the person.
- Verified by grep for callers. The driver-side detail belongs to the drivers reviewer.
- Fix: give each session a per-seat endpoint through issue_driver_credential, and pass it to every harness (`--mcp-config`, Codex `mcp_servers`, ACP mcpServers).

C2. The engine's broker has no process runner, so every process-backed tool fails.
- engine.cpp:1610-1667 never sets `process_runner`. mcp_server.cpp:510-512 falls back to NullProcessRunner, which answers "no process runner installed in broker" (mcp_server.cpp:34-41).
- That breaks plain nexus_bus_send, bus_status who/pending/show, cairn, config, registry, sprint, fleet, reserve, sandbox, roadmap, go_cache_clean, ssh, github and secrets exec.
- Plain sends could use the native bus instead. BusDutyHost already implements PeerBusHost (bus_duty_host.h:41, 81-95), but the engine sets only `duty_host` (engine.cpp:1666), and `enable_host_nova_bridge` stays true (policy.h:80), so `handle_peer_bus` is never reached (mcp_server.cpp:600).
- Fix: set `bcfg.peer_bus_host = duty_host_.get()` and `bcfg.directory.enable_host_nova_bridge = false` for the bus, and install a HostProcessRunner and nova_bin_dir for the bridged tools.

C3. Outbound services have no TLS or credential path. H3 / H16 still holds.
- No real PqTlsTransport exists. The only implementation outside tests is NullTlsTransport (mcp_server.cpp:43-59, 513).
- Secrets come only from `raw_secrets_for_tests`: social_services.cpp:144-146 for mail, bsky and discord, and ssh_github.cpp:987-993 for secrets exec.
- `bsky_accounts`, `mail_accounts`, `discord_accounts` and `ssh_hosts` are never filled. The only `bcfg.` writes are at engine.cpp:1611-1666.
- GitHub gets only the token's name (`NEXUS_GITHUB_TOKEN_KEY=GH_TOKEN`, ssh_github.cpp:305), an empty GH_CONFIG_DIR (engine.cpp:1629-1636) and a hardcoded /usr/bin/gh (ssh_github.cpp:898).
- SSH points IdentityAgent at `<state>/broker/agent.sock` (engine.cpp:1638, ssh_github.cpp:767), and no code serves that socket.
- Fix: build a real PQ-TLS transport and a vault-backed secret lookup, fill the accounts and hosts from the registry, and run a broker ssh-agent and GH token injection.

### High

H1. Six v1 tools are missing: nexus_asked, nexus_rough_edge, nexus_source, nexus_ask_secret, project_shell and nexus_child_batch (in production).
- None of them is in app/, scripts/ or core/ (grep is empty). The child batch is installed only in tests.
- Their parity suites say "expected to fail until ported" (tests/behaviour/v1-parity/{asked,rough-edge,source}/CMakeLists.txt).
- Fix: port them into McpServer, and call BatchToolHost::install from the engine.

H2. `nexus_secrets exec` is a mock that reports success.
- It sets `NEXUS_SECRETS_ONLY=<names>` but injects values only from `raw_secrets_for_tests` (ssh_github.cpp:984-993). It then returns ok on exit 0 (ssh_github.cpp:1006-1008).
- A command that needs the secret runs without it and reports success.
- v1's per-name grants (`secrets.exec-name.<NAME>`) are also replaced by admin-only (policy.cpp:1512-1518).
- Fix: read from the vault and refuse when a named secret is absent. Restore the per-name grants.

H3. nexus_health and nexus_version return made-up answers.
- The engine builds CallerContext with no `health` or `versions` (engine.cpp:3101-3109). The formatters print the defaults (status_tools.cpp:169-182; traits.h:36-52).
- So health always reports "Tools: up", "Bus: none for this AI" and "Sub-agents: none running".
- Fix: fill both snapshots from the session meter, the bus and the build info before each call.

H4. nexus_tools is a stub.
- Every action returns a fixed "HostNovaBridge active: ..." success (ssh_github.cpp:1324-1331).
- Fix: serve the v1 catalog, help, plays, show, schema, plan, check and probe from the packaged nova-tools.

H5. The bridged tools lost the v1 schemas, grants and timeouts.
- They take a generic `{action,args,timeoutSeconds}` (mcp_server.cpp:200, 208-216), and keys outside a fixed set are refused (ssh_github.cpp:1272-1278). The v1 typed fields (cairn entry/text, roadmap data, reserve lease, sandbox read/write, go_cache_clean cache) are therefore refused.
- `--as <ai>` is appended to nova-roadmap, nova-cairn and nova-reserve (ssh_github.cpp:1424, 1447, 1455). None of them accepts it: tools/roadmap/main.go:157-167, tools/cairn flag sets, tools/reserve/main.go:344.
- fleet, reserve set and sandbox run are allowed for every AI (policy.cpp:1661-1669). v1 gated them on admin or fleet.run (drivers/claude/src/nova.ts:20-21).
- The timeout defaults to 120 s with a 3600 s cap (ssh_github.cpp:1311-1317). v1 defaults fleet, sandbox and go_cache_clean to 10800 s with no cap (tools.json timeoutArg), so plays are killed after 2 minutes.
- Fix: call each helper's `mcp-call` with the v1 JSON, the v1 schemas and the v1 grant context. Take the v1 timeout defaults and drop the cap.

H6. nexus_bus_status lacks most v1 actions.
- The bridge allows only who, pending and show (ssh_github.cpp:1376-1379). In engine mode the enum is who, pending, show, scheduled, cancel and the board actions (mcp_server.cpp:102-128).
- Missing: status, notify, start, restart, name, show sessions, show agents, show codex-agents, show codex-wake, and delivery in engine mode.
- Fix: serve them from the native bus, the presence store and the session manager.

H7. nexus_bus_send renamed `reply_to` to `re`.
- See mcp_server.cpp:78, 205 and ssh_github.cpp:1345. A v1 `reply_to` is refused as an unknown key (ssh_github.cpp:1272-1278; mcp_server.cpp:141). `to` also accepts an array, which v1 does not.
- Fix: accept `reply_to` and keep v1's `to` shape.

### Medium

M1. The production path loses identity detail.
- engine.cpp:3101-3109 pins `session_id="0"` and never sets `is_child`.
- Child-only refusals can never fire: cairn append (policy.cpp:1666), secrets set and github write (policy.cpp:1543, 1604), and session_open (policy.cpp:1566).
- The native peer send refuses a call with no session (bus_duty_host.h:83), and timers cannot bind to the tab (bus_timer_port.h:59-63).
- Fix: carry the session id and the child flag in the per-seat credential (C1).

M2. The nexus_own ledger lives in memory per McpServer (ssh_github.h:42-46).
- It is lost on restart, while v1 says "it stays across restarts". `ended-work-<n>` is refused (ssh_github.cpp:542).
- The engine's persisted `owned_ledger_` (engine.cpp:1443) is not used by the tool.
- Fix: back handle_own with jobs::OwnedLedger.

M3. nexus_session_open is advertised (mcp_server.cpp:198) but always refused, because session_host is null (ssh_github.cpp:1113).
- Fix: wire the session manager, or stop advertising the tool.

M4. nexus_config in the engine refuses every structured action.
- The reply is "local config helper is not configured" (ssh_github.cpp:1149-1152), because the engine sets no config_sidecar.
- Fix: set server_dir and config_sidecar in engine.cpp.

M5. The bridge accepts `text`, `query`, `subject` and `to` (ssh_github.cpp:1272), then silently ignores them for cairn and the other tools (ssh_github.cpp:1408-1424).
- Fix: refuse unused keys per tool, or map them as v1 did.

M6. The parity claims are partly overstated.
- Spot check 1, Health 147/147: the test injects `health` into CallerContext itself (tests/behaviour/v1-parity/health/v1_parity_health_test.cpp:120-150). It proves formatting only. Production never fills that snapshot (H3).
- Spot check 2, Board 288/288: credible. The test drives the real engine broker (board_surface.cpp:22-45). But it passes callers straight to `broker().handle_json` and skips `handle_rpc`, so the session "0" and owner binding (C1, M1) are not tested.
- Child batches 14/16 runs on a test-built broker with the tool installed (v2_binding.cpp:184-188). Production never installs it.
- docs/v2-v1-coverage.md does not list the suites that are expected to fail: asked, rough-edge, source, sandbox, reserve, roadmap, own and cairn.
- Fix: list those suites, and mark the Health row as a formatting-only test.

### Low

L1. secrets exec, ssh and github cap timeoutSeconds at 3600 (ssh_github.cpp:713, 871, 968). v1 has no cap. Fix: drop the cap.

L2. The spoof filter rejects `account` (mcp_server.cpp:176), but v1's nexus_ask_secret takes `account`. Fix: exempt it for that tool when it is ported.

L3. The v2 schemas for mail, bsky and discord drop v1's maxLength and pattern limits (mcp_server.cpp:194-196). Fix: copy the v1 schema JSON.

UNVERIFIED: whether the externally installed nova-sprint and nova-fleet (nova-tools, not in this tree) accept `--as`. The in-tree nova-cairn, nova-roadmap and nexus-reserve do not.
