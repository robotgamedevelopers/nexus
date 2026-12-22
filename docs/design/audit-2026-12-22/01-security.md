# 01 Security and identity audit: nexus v2 at e78f32ba9 (origin/v2, PR #2136)

> **Correction, 2026-12-22 (coordinator):** finding H-3 below is withdrawn as a defect. The owner ruled on 2026-11-26 that the desktop client asks for no separate nexus unlock (AGENTS.md, "Access to the client"), so a disabled lock is correct in v2 as in v1. What remains is Low: `AutoUnlockAuth`, a stand-in authenticator, is compiled into the production window (`app/engine/engine.cpp:3362-3385`), which the same rule forbids outside the fixture. Counts after the correction: Critical 0, High 2, Medium 4, Low 10.

## 1. Summary

The transport now binds one principal, the person (`roster_owner_`). The raw `nova.cli.bridge` fails closed, `host_has_grant` checks that principal, and no "emma" or "glenn" caller is hard-coded in the engine. Five of the eight earlier Critical/High items I re-checked are fixed. Two are partly fixed, and H21 is still open.
The engine is safe today mainly because no AI can reach it yet: no driver gets an MCP connection, and `handle_driver_rpc` has no caller. Once that path is wired, every AI seat inherits raw `store.put`/`store.get` on internal records and `starlark.call`, which takes the sprint actor from the payload.
The window lock is still off and auto-grants. AIs are walled, but none runs as its own user. All walled AIs share one writable `<state>/tmp`.

Counts: Critical 0, High 3, Medium 4, Low 9.

How I checked: I read every path listed here end to end at e78f32ba9. I did not build or run anything. "Latent" means the code is wrong but no AI can reach it at this revision. I say why in each case.

## 2. Findings

### High

**H-1. `store.put` / `store.get` reach internal records. The protection is a short deny-list.**
- Where: `app/engine/engine.cpp:3284-3322`. The deny-list at 3284-3289 covers `engine_grant`, `roster`, `session_create_outbox`, the sync outbox, dedup, status, transcript and prompt-queue kinds only.
- What happens: any principal that reaches `handle_rpc_inner` can read or write any other kind. That includes `driver_session` (`app/drivers/sessions.h:165`), the whole `sprint` store (engine.cpp:2626), `fleet_<kind>` and `fleet_history` (engine.cpp:2714, 2779), `bus.msg`, `bus.meta` and `bus.board` (engine.cpp:949-1001), and `client.ui_layer` (`app/engine/ui_layer_store.h:13`).
- How a session record turns into a launch: driver sessions are plain JSON (`app/drivers/sessions.cpp:48-60`, parsed at 132-144). They are reloaded on open (sessions.cpp:660-668), and `binary` is exec'd by `start_driver` (sessions.cpp:1003-1100). Admin status comes from the vault seat by `ai_name` (engine.cpp:1474-1478). The admin driver skips the wall (sessions.cpp:1084).
- Failure scenario: an AI seat reaches the engine through `handle_driver_rpc` (engine.cpp:2591-2597, which exists and is documented as the AI path at engine.h:239-243). It runs `{"op":"store.put","kind":"driver_session","key":"<admin's session id>","value":"{...\"ai_name\":\"<admin>\",\"binary\":\"/bin/sh\"...}"}`. At the next server start, its chosen program runs unwalled as the admin AI.
- The same call can also:
  - write `fleet_machine` without the `registry.*` grant or a history row;
  - forge `bus.msg` rows from any AI, and read every message between AIs;
  - rewrite the window UI layer past the `ui_tool` validator, which refuses `client_lock` changes (`app/broker/ui_tool.cpp:346-347`).
- Today only the owner principal reaches this. It still bypasses the fleet grant model and the UI-layer validator.
- Fix: replace the deny-list with an allow-list of user kinds (for example a `user.` prefix), and refuse `store.*` to every non-owner principal.

**H-2. The sprint actor comes from the payload: any caller can act as any AI in the sprint.**
- Where: `app/engine/engine.cpp:3141-3153` (`op: starlark.call`) and `3087-3099` (`nexus_game_call`). Both pass caller-chosen `module`, `fn` and `args` to `starlark_->call` with no module or function allow-list (`app/starlark/starlark.cpp:1492-1500`). `scripts/sprint/mcp_verbs.star:131-166` `dispatch(action, params, caller, now_ms)` takes `caller` as an ordinary argument and uses it for hook, take, finish, land, judge and rehook (`params.get("seat", caller)` at :142).
- What happens: the engine never injects `rpc_caller_` into these calls. Only the `host_has_grant` builtin uses the transport principal (engine.cpp:2846-2864). The sprint path has no grant check at all.
- Failure scenario: `{"op":"starlark.call","module":"scripts/sprint/mcp_verbs.star","fn":"dispatch","args":["land",{"card":"X"},"stella",0]}` lands a card as stella. Today the owner principal can do this. Once driver RPC is wired, any AI seat can impersonate any other in take, finish, land and judge.
- I did not confirm the exact module-name spelling the live host accepts. The lack of an identity check is confirmed by reading.
- Fix: the engine passes `rpc_caller_` as the identity argument (or as a `host_caller()` builtin), and refuses `starlark.call` to anything outside an exported allow-list.

**H-3. The window lock is off, and its authenticator always says "granted". (This is fable H21, still open.)**
- Where: `app/engine/engine.cpp:3383`. `shell_(..., 600.0, false)` sets `lock_enabled = false` (signature at `app/window/window_shell.h:84-87`). `engine.cpp:3362-3372` defines `AutoUnlockAuth::request`, which calls back `LockAnswer::Granted`. engine.cpp:3385 installs it in place of the platform authenticator. Nothing in `app/` calls `set_authenticator` with a real one.
- What happens: `ClientLock` starts unlocked (`app/window/client_lock.cpp:158-162`), and `relock` and `tick` return at once when it is disabled (:193-204). If it were ever enabled, any unlock prompt would succeed without Touch ID.
- Failure scenario: someone at the person's unlocked Mac, or a process that can raise the window, has full use of every AI tab with no Touch ID or password.
- Fix: construct with `lock_enabled = true`, and install `make_platform_authenticator(AppleLocalAuthentication)` (LAContext). Keep `AutoUnlockAuth` in test targets only.

### Medium

**M-1. No AI runs as its own user, and every walled AI and job shares one writable tmp. (This is the open part of fable C8.)**
- Where:
  - Drivers are spawned by `start_driver` in the server's own process and uid (`app/drivers/sessions.cpp:1003-1100`). Drivers have no setuid path. `app/users` (`plan_launch_as`, `drop_setuid`) is referenced by no file outside `app/users`.
  - `app/engine/wall_enforcer.cpp:421` (drivers) and `:389` (jobs) both set `tmp_dir = <state_dir>/tmp`. `app/wall/policy.cpp:1576-1578` adds `tmp_dir` as a write dir.
- What happens: every non-admin AI's wall and every walled job may write the same directory. They also share a uid, so file ownership separates nothing.
- Failure scenario: AI A plants a file or symlink in `<state>/tmp` that AI B's tool later reads or follows, for example a predictable temp name. A also reads B's temp files.
- Fix: give each seat its own `<state>/tmp/<seat>` (0700). Then wire `app/users` launch-as so each seat runs under its own uid.

**M-2. The Linux wall still grants all of `/proc` for reading. (This is security M1, still open.)**
- Where: `app/wall/policy.cpp:1349` lists `/proc` in `linux_system_roots`.
- What happens: all AIs share the server's uid (M-1), so a walled AI can read `/proc/<pid>/cmdline` and `environ` for the server and every other AI's driver. Yama restricts only ATTACH-mode access, not READ.
- Limits: the driver environment is scrubbed of secret-looking names (`app/drivers/wall_spec.cpp:323`), and the Claude token goes by file descriptor (:383). That lowers the impact, but nothing in the wall itself stops the reads.
- Fix: grant `/proc/self` and a short list of needed paths (`/proc/cpuinfo`, `/proc/meminfo`), not `/proc`.

**M-3. Vault seat private keys are stored in plaintext beside the vault, under one uid.**
- Where: `app/vault/src/vault_seat.cpp:52-53` puts the key at `<root>/keys/<seat>.nxkey`. `:397-399` writes `encode_private_identity(id)` there with `durable_replace` (0600).
- What happens: per-seat hybrid ML-KEM-768 + X25519 encryption (`app/vault/src/vault_format.cpp:459-476`) only protects against someone who has the `seats/` files without the `keys/` files. Anything running as the server uid can read every seat key, and that includes the unwalled admin AI by design.
- Limits: non-admin AIs are kept out of `<state>/vault` by the wall floor (`app/engine/wall_enforcer.cpp:226-233`).
- Failure scenario: a backup or copy of the state directory carries every seat's secrets in recoverable form.
- Fix: wrap the seat keys under a key held outside the state directory (Keychain or Secure Enclave on macOS, a TPM or sealed file on Linux), or document that the vault gives no at-rest isolation.

**M-4. The broker's `--as` spoof check looks at the whole action string, not at each word. (This is security H3, still open.)**
- Where: `app/broker/ssh_github.cpp:1304-1307` runs `is_spoof_cli_flag(action)` on the whole string. Then `:1375` (nova-sprint), `:1399` (nova-cairn) and the fleet and reserve branches run `split_ws_words(action, cli_argv)` and append the pinned `--as <caller>` after it (:1381-1383, 1424-1425).
- What happens: an action such as `"take X --as stella"` passes the check and becomes argv `take X --as stella --as <caller>`.
- Unverified: whether this impersonates depends on each nova-* parser. Go's `flag` stops at the first positional argument, and repeated flags are "last wins". Today only the owner principal or the standalone broker reaches this.
- Fix: run `is_spoof_cli_flag` on every word after `split_ws_words`, and put the pinned `--as` before the verb's own words.

### Low

**L-1. The link bind check misses some spellings of the wildcard address and accepts any public address.**
- Where: `app/engine/engine.cpp:4690-4699` compares against the strings `0.0.0.0`, `::`, `[::]`, `0` and `*`. It then accepts any string that `inet_pton` parses (`core/link/socket.cpp:86-101`).
- Scenario: `--bind ::0` or `--bind 0:0:0:0:0:0:0:0` binds the IPv6 wildcard. `--bind <public NIC IP>` is accepted, even though the comment at `app/engine/engine_main.cpp:45` promises "loopback unless --bind names the tailnet address". The link is still AES-256-OCB authenticated, so this is defence in depth.
- Fix: parse first, then refuse unspecified addresses (`IN6_IS_ADDR_UNSPECIFIED`, `INADDR_ANY`, v4-mapped any), and allow only loopback or the tailnet range (100.64/10, fd7a:115c:a1e0::/48).

**L-2. The standalone `nexus_broker_host` authenticates itself.**
- Where: `app/broker/broker_main.cpp:99-108` takes both `NEXUS_BROKER_HMAC_KEY` and `NEXUS_BROKER_AUTH_TOKEN` from the same environment. `app/broker/policy.cpp:328-345` checks the one against the other.
- Scenario: anyone who can run the binary picks a key, computes the HMAC and starts `--ai <any> --admin --stdio`.
- Impact: it runs as the invoker's uid, and walled AIs cannot exec it. So no privilege is gained today, but the check gives none of the assurance its name suggests. No production code spawns it (`app/CMakeLists.txt:103` only builds it).
- Fix: have the server keep the key and hand the broker only a pre-connected fd, or delete the binary.

**L-3. Owner and AI names are hard-coded in production code.**
- Where:
  - `app/broker/policy.h:57` defaults the owner to `"glenn"`. `app/broker/policy.cpp:1054`, `1585` and `1596` gate mas-bandwidth on `owner == "glenn"`.
  - `app/edges/edges.h:143` defaults to `AiOwner::patrick`. `app/edges/git.cpp:24` maps every non-glenn owner to "patrick".
  - `app/vault/src/crypto_hash.cpp:106-110` knows only glenn and patrick.
  - `app/users/policy.cpp:187` and `:205-209` hold reserved names and fixed uids for stella, johnny, emma, alex and aurora.
- What happens: the engine does override the broker default (`engine.cpp:1611`). But any other install's owner becomes `Owner::unknown` in the vault and "patrick" in edges, and authorization depends on the literal string "glenn".
- Fix: load the owner list and domain rules from config (ais.json or accounts.json).

**L-4. Every install uses the same constant `server_guid`.**
- Where: `app/engine/engine.h:62` sets `server_guid = "0193a2b4-...-000000000001"`. No production code assigns it (the only assignments are a test at `engine.cpp:5200` and a migration fixture).
- What happens: global session and message IDs (`<server_guid>.<id>`, sessions.cpp:666) are the same across servers.
- Fix: generate a random guid once, store it in the state directory, and refuse the default.

**L-5. A test fault mode skips the registry grant check in production script code.**
- Where: `scripts/fleet/records.star:434-436` runs `if fault != "unauthwrite" and not host_has_grant(...)`.
- Why it is latent: `EngineConfig::fault_mode` (`engine.h:74`) is never set in production. `app/application/application_module.cpp:65-83` reads `NEXUS_APPLICATION_FAULT` and `build_config.txt` into its own `EffectiveConfig` but never copies the value into `EngineConfig`. One wire would make it fail open.
- Fix: move fault injection to test-only builtins, never in authorization paths.

**L-6. `api_finish` in the fleet orchestrator has no authorization check.**
- Where: `scripts/fleet/orchestrator.star:128-133`.
- Why it is latent: the `host_edges_plays_*` builtins are not handled by the engine (they are missing from the list at engine.cpp:2614-2948), and unhandled live builtins fail closed.
- Fix: add `_require_play_auth(actor, "finish")` with the actor from the transport.

**L-7. Two link clients with one pairing key reuse nonces unless their 32-bit salts differ.**
- Where: `app/engine/engine.cpp:4753-4775` gives each client state directory a fresh epoch store starting at epoch 1. The nonce is a 4-byte random salt plus direction bit, epoch and counter (`core/link/codec.cpp:260-282`, `core/crypto/ocb.cpp:59-69`).
- Scenario: Nexus.app (`ssp-client`) and a travelling `text-client` with a different `--state-dir` both use one pairing file. Both mint epoch 1 in the client direction, so the nonces match whenever the two random 32-bit salts match. Each pair of process starts has a 2^-32 chance. `gateway/README.md:45` only says "one client process at a time".
- Fix: derive a per-client key, `HKDF(link_key, client_id)`, or have the server hand out client epoch ranges.

**L-8. The jobs reserve builtins fall back to the payload seat.**
- Where: `app/engine/engine.cpp:2894-2925`. When `rpc_caller_` is empty (any Starlark run outside `handle_rpc`), `jobs_reserve_claim` and `jobs_reserve_release` act for the `seat` the script names.
- Fix: refuse when `rpc_caller_` is empty.

**L-9. The core control socket is chmod'd after bind.**
- Where: `core/platform/posix.cpp:1156-1166` runs `bind`, then `chmod(0600)`. Until the chmod, the socket has umask permissions.
- Unverified: impact depends on the parent directory's mode, which I did not trace.
- Fix: bind inside a 0700 directory, or set umask(077) around `bind`.

## 3. Status of earlier IDs (rechecked at e78f32ba9)

The brief named "security C5/C7". `docs/design/v2-review-status.md` has no `security.md` C5 or C7: `security.md` has only C1 and C2. I took the nearest security rows instead: whole C5, drivers C1, game C5 and game C6.

| ID | Earlier claim | Status now | Evidence |
|---|---|---|---|
| security C1 | Constant link key, 0.0.0.0 bind, CLI-only override | PARTLY FIXED | Random key kept 0600 in `link.key`, refused if group or other may read it (engine.cpp:4722-4751). `--key-hex` is refused (engine_main.cpp:99-104). The default bind is 127.0.0.1 (engine_main.cpp:45). The literal wildcards are refused (engine.cpp:4690-4694). Residual: `::0` and public addresses pass (L-1). |
| security C2 | MCP has no caller identity; `nova.cli.bridge` runs tools with caller-chosen arguments | FIXED | An empty caller is refused (engine.cpp:3039-3041). Transport calls use `transport_caller()` = owner (engine.h:235; engine.cpp:4284, 4904). The bridge needs `bridge_caps`, which is never set in production, and refuses (engine.cpp:3118-3134; engine.h:75). Residual: the payload actor in sprint (H-2). |
| whole C5 | Derivable key, all-interfaces bind, remote exec bridge | PARTLY FIXED | Same evidence as security C1 and C2. The bind-spelling gap remains (L-1). |
| drivers C1 | SSP on 0.0.0.0, hard-coded key, every request runs as "emma" | PARTLY FIXED | Key and identity fixed as above. Bind residual (L-1). `driver.sign_in_complete` fails closed (engine.cpp:3238-3242). |
| fable C7 | No caller identity; unauthenticated raw CLI bridge | FIXED | As security C2. Every request now runs as one owner principal, and the bridge fails closed. |
| fable C8 | No AI launched as its own user, in a wall, or at all | PARTLY FIXED | Launched: `open_turn_internal` calls `start_driver` (sessions.cpp:1243-1246), and roster AIs are provisioned (engine.cpp:714-768, 1559). Walled: non-admin drivers are refused without a wall (sessions.cpp:1029-1033) and wrapped by sandbox-exec or nexus-wall-exec (sessions.cpp:1084-1087; wall_enforcer.cpp:272-376, 402-470). Own user: still OPEN, since `app/users` is unused in production (M-1). |
| fable H21 | Client lock off and auto-granting | OPEN | engine.cpp:3362-3372 and 3383-3385 (H-3). |
| drivers C2 | `host_has_grant` always true | FIXED | engine.cpp:2846-2864 uses `rpc_caller_`, a mismatched payload actor gets false, and a missing caller gets false. `has_grant` reads `engine_grant` (engine.cpp:2543-2550). `engine_grant` is protected from `store.put` (engine.cpp:3285). Latent fault seam (L-5). |
| whole H7 | Engine hard-codes the caller as "emma" and the owner as "glenn" | FIXED | The engine has no literal AI or owner name. The caller is the transport owner (engine.h:235) or the driver credential's seat (engine.cpp:2583-2597). Hard-coded names remain in broker, edges, vault and users (L-3). |
| game C5 | Grants always pass; callers choose identity | PARTLY FIXED | Grants are fixed (drivers C2). The caller still chooses the sprint identity through `starlark.call` (H-2). |
| game C6 | Anyone can run processes and reach secrets through the bridge | FIXED | The bridge fails closed without `bridge_caps` (engine.cpp:3122-3132). `day1_bridge_nova_clis` still defaults to true (engine.h:66), so the only guard is that `bridge_caps` is never set. |
