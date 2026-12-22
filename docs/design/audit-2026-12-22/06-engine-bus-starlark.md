# 06 — Engine core, bus, store, Starlark (nexus v2 @ e78f32ba9)

Reviewer slice: app/engine, app/bus, app/store, core/ (as used by these), scripts/, policy/.
Method: read every path end to end. Nothing was built or run. "UNVERIFIED" marks what I could not confirm by reading.

## 1. Summary

- The bus now delivers (auto-dispatch is on) and the 10-minute lease is gone, so H3 is fixed. But the bus writes its whole meta record, with three F_FULLFSYNCs, on every tick even when nothing changed. It never deletes a message, timer firing or archived session, so every tick gets slower and writes more.
- Every install uses one hard-coded server GUID, and the v1 migration writes a placeholder that is not GUID-shaped. Reply and self-wake identities fail on a migrated home.
- Starlark live reload keeps last-good, but a broken file at boot leaves no bundle at all. The C++ capability host still answers store_txn and job_request from memory and reports success. Several engine capabilities also report success they did not get.

Counts: Critical 1, High 4, Medium 11, Low 9.

## 2. Findings (most severe first)

### C1. Every tick rewrites and fsyncs the bus meta, even when idle; the meta only grows
- Where: `app/bus/bus.cpp:2089` (tick always calls `mutate`), `app/bus/bus.cpp:259` (meta always re-encoded), `app/engine/engine.cpp:979-983` (meta always put), `app/store/journal.cpp:478-516` and `app/store/posix_fs.cpp:378-403,436-446` (each commit: log sync, floor file sync, dir sync, all F_FULLFSYNC on macOS).
- Callers per tick: `app/engine/engine.cpp:2481` `tick()`; `:2476` `on_driver_exit` for every session whose driver is down, every poll; `app/bus/bus.cpp:1533` dispatch goes to a full `mutate` for every live session whenever any Held message exists anywhere (an off-duty or stopped AI is enough).
- Tick rate: every core heartbeat (`app/engine/engine.cpp:4266`; 1 s by default, `core/record/record.h:70` / 5) and every window channel message (`:4274`). In SSP mode the loop ticks every ~2 ms (`:4880-4926`).
- The meta record holds `fired_occurrences`, `seen_upstream_ids`, all sessions including archived ones, `session_turns`, `last_holders` (`app/bus/types.h:336-352`, `app/bus/codec.cpp:443-451`). None of these is ever pruned (`app/bus/bus.cpp:2131` inserts; no erase anywhere).
- Then: when the log passes 4 MiB, `Transaction::commit` runs a full-store snapshot synchronously (`app/store/store.cpp:316-327`, `:585`), which includes up to 16 MiB of history plus a second copy of every record (`floor_records_`).
- Failure scenario: ten AIs each with one 5-minute timer add ~2,900 FIRED entries a day (~130 KB/day of meta). After a month each tick appends ~4 MB, so every tick triggers a whole-store snapshot. Idle writes go from MB/hour to TB/day, and the single event loop spends its time in fsync. SSP mode gets there far faster.
- Fix: skip the commit when the delta is empty (compare meta bytes, no puts/dels), and prune FIRED/SEEN/archived-session state (see H1).

### H1. Bus history never shrinks; every operation decodes and re-encodes all of it (H6 still true in substance)
- Where: `app/bus/bus.cpp:345-366` (`mutate` loads every `bus.msg`, decodes all, `build_keyed_delta` re-encodes all to diff, `:262-273`); `app/engine/engine.cpp:946-961` (`load_keyed` copies every record). Messages leave `st.messages` only via timer retraction (`app/bus/scheduler.cpp:143`) or a test fault (`bus.cpp:1801`). Delivered, Returned, Unknown and Refused messages stay forever. Each message stores its body twice (body and prompt, `codec.cpp:456-462`), and `send` has no body cap.
- Also O(n) per send: `build_message_id` scans all messages (`bus.cpp:120`), as do `reply_to` lookup (`:799`) and `delivery_status` (`:1019`).
- Failure scenario: after months of peer talk, every tick and every send decodes tens of thousands of messages on the event loop. Combined with C1, each of those ticks also writes.
- Fix: drop terminal-stage messages after a retention window (and their FIRED entries), and index lookups by id.

### H2. Undeliverable mail is retried every tick with no backoff, and the bus's own holds are never fed
- Where: `set_availability`, `set_health_unknown`, `update_friends` and `set_outside_relay_fn` have no production caller (grep of app/, excluding tests and app/bus). So `compute_hold_reason` (`app/bus/presence.cpp:209-238`) never holds for signed-out, out-of-credits, driver-down or person-queued.
- The sink does it instead, per attempt: `app/engine/engine.cpp:88-92` (driver offline gives FailedStart, so the message becomes WakeFailed) and `:110-114` (credits held gives BusyRetryLater). WakeFailed and Queued are both picked up again on the next tick (`bus.cpp:1529`, `:1599`).
- Each attempt costs two commits (take, finish) and bumps `session_turns` (`bus.cpp:1647`) and `next_attempt`.
- Failure scenario: an AI's driver crashes with three messages waiting. Every tick: `on_driver_exit` commit, take commit, finish commit (WakeFailed). That repeats until the driver returns, on top of C1. The receipt's "turn N" counts every failed attempt.
- Fix: feed `set_availability` from driver snapshots, and give WakeFailed/BusyRetry a next-attempt time.

### H3. One hard-coded server GUID for every install; the migration writes a non-GUID one
- Where: `app/engine/engine.h:62` (`server_guid = "0193a2b4-7c8d-7000-8000-000000000001"`). No production code sets it (`engine_entry.cpp:14`, `engine_main.cpp` have no GUID option; nothing generates one). `app/migration/handover.cpp:288,292` writes `"v200000000000002"` and predecessor `"v100000000000001"`. These fail `is_guid_shape` (`app/bus/codec.cpp:227-234`).
- Then: every v2 home mints the same `<guid>.<n>` global ids. A cross-nexus check treats another home's identity as local (`app/bus/addressing.cpp:297-305`). On a migrated home, `session_identity` produces `v2000…02.<n>` (`addressing.cpp:138`), which `resolve_target` cannot parse. So:
  - every `reply_to` is refused (`bus.cpp:819-821` resolves `from_server.from_session`);
  - every self-wake set from a tab (`scheduler.cpp:347-351`) resolves to no session at fire time and sits Held "no session" (`bus.cpp:2162-2167`, `:2201-2203`).
- Failure scenario: after cutover, an AI replies to a peer with `reply_to`. It is refused every time. Its timers come back Held instead of to its tab.
- Fix: generate a random UUID on first `init_home`, persist it, and in migration carry v1's real GUID as the predecessor.

### H4. The C++ capability host still serves state-changing capabilities from memory and reports success (whole C4 / fable H22)
- Where: `app/starlark/starlark.cpp:613-630` `store_get` (in-memory `kv_`); `:632-727` `store_txn` (returns `{"committed":true}`, written only to `kv_`); `:757-796` `job_request` (returns `{"accepted":true}`, queued in `jobs_`; nothing in the engine reads `CapabilityHost::jobs()`); `:798-835` `trace_emit` (kept in memory; no trace sink is set in the engine).
- The engine dispatcher (`app/engine/engine.cpp:2600-2950`) handles none of these four, and the default policy allows all of them with any job kind (`app/starlark/starlark.h:37-47`). The Rust side does fail closed (`game_builtins.rs:194-213`), so game C4 is fixed there only.
- Routing makes this easy to hit: `store_get` goes to the real store only for keys or modules matching hard-coded prefixes (`app/starlark/rust/src/lib.rs:556-566`). Any other key uses the in-memory map.
- Failure scenario: a script in `scripts/tools/` calls `store_txn` and is told "committed". The write is lost on restart. `job_request` says "accepted" and the job never runs.
- Fix: return "not wired in this host" for store_get, store_txn, job_request and trace_emit unless the engine handles them.

### M1. A take that outlives its delivery wedges that tab's mail forever, or delivers it twice
- Where: take commits TakenPending (`bus.cpp:1706-1712`), then `deliver` runs outside the lock (`:1754`), then a second commit finishes (`:1762-1819`). A session with any TakenPending gets nothing more (`:1589-1592`). Only `on_driver_exit` reconciles (`:1893-1947`), and the engine probe returns StillPending for a live driver (`engine.cpp:134-141`).
- Failure scenario A: the finish commit fails, or the server dies between `submit_prompt` and the finish. The driver is adopted live. The message stays TakenPending, and every later message to that tab waits behind it until the driver exits.
- Failure scenario B: the driver is not adopted. The probe says "not accepted", the message is requeued, and the AI gets it a second time (the first `submit_prompt` was persisted in the driver record, `app/drivers/sessions.cpp:1481+`). UNVERIFIED: whether the driver replays that persisted turn.
- Fix: commit the driver's submit and the bus's Delivered in one store transaction (the backend already supports a staged callback, `engine.cpp:976-1012`).

### M2. Outside-bridge dedupe id is committed before the relay (state H4 / fable M25: still open)
- Where: `bus.cpp:848` inserts `upstream_id` into `seen_upstream_ids` inside the commit. The relay runs later (`:937-938`). On relay failure, nothing removes the id.
- Failure scenario: the relay is down, the send fails, and the retry with the same upstream id is refused as `duplicate_upstream` (`:758-759`). The message is lost. (In production there is no relay at all: `set_outside_relay_fn` has no caller, so every send to `<ai>-code` is refused `no_bridge_relay`.)
- Fix: record the upstream id only after the relay succeeds, or store the outbound message and relay from the store.

### M3. One unreadable bus record, or one written by a newer build, stops the engine opening
- Where: `decode_keyed_snapshot` returns on the first bad message, wake or note (`bus.cpp:218-221`, `:230`, `:247`). The codec refuses unknown tags (`codec.cpp:593`) and trailing fields (`codec.cpp:638`). Bus records are written with the default schema version (`engine.cpp:986-996`), so no min-reader gate applies. Startup needs `bus_->snapshot()` to have a GUID (`engine.cpp:2136-2137`), so a decode failure fails `open`.
- Failure scenario: a build adds a MSG field or meta tag (as `STOP` was added). Rolling back to the previous app build leaves an engine that will not open. The same happens after one corrupt record. Fable H20 fixed this for driver sessions only.
- Fix: quarantine undecodable bus records as H20 does, and version each bus record so an older reader refuses clearly or skips unknown tags.

### M4. A broken .star at boot leaves the server up but with no scripts at all
- Where: `app/engine/engine.cpp:1589-1600` (and the window side at `:3465`). Compile is all-or-nothing (`starlark.cpp:1053-1063`), and no last-good bundle is persisted.
- Live reload does keep last-good in memory (`starlark.cpp:1257-1330`). It runs only on `starlark.call`, `nexus_game_call`, `starlark.reload` and the theme host (`engine.cpp:1649`, `:3092`, `:3142`, `:3155`). The window re-checks it on each render (`:3710`).
- Failure scenario: one typo in an unrelated `scripts/fleet/*.star` at boot. The theme, session labels and every view are gone until someone fixes the file. The person's request is "server up on last-good", and there is no last-good here.
- Fix: persist the last bundle that passed (sources plus digest) in the store and load it when the boot compile fails.

### M5. Any AI can call any public Starlark function, and sprint functions trust the actor argument
- Where: `app/engine/engine.cpp:3087-3099` (`nexus_game_call`) and `:3141-3150` (`op: starlark.call`) run `starlark_->call(module, fn, args)` for any authenticated seat, before the broker. `scripts/sprint/card_machine.star:71` `set_identity` has no actor at all. `land_card` (`:728`), `judge_decision` (`:948`), `release_consumer` (`:841`) and `replace_card` (`:876`) take `actor` as a plain argument. Starlark cannot see `rpc_caller_`.
- Failure scenario: a non-admin AI calls `card_machine.star judge_decision` with `actor = "<coordinator>"` and closes a judgement as the coordinator.
- Fix: refuse `nexus_game_call` unless the function is in a per-module export list, and pass the transport caller into scripts as a host value instead of an argument.

### M6. Engine capabilities that report success they did not get
- `bus_send`: the receipt is ignored and the answer is always `true` (`engine.cpp:2866-2884`). The Rust wrapper drops the answer too (`game_builtins.rs:809-816`). A refused DEAL (`scripts/sprint/run.star:134,149`) looks sent.
- `jobs_reserve_claim`: a seat mismatch answers `"false"` with `ok=true` (`engine.cpp:2899-2901`), and the Rust wrapper returns `True` anyway (`game_builtins.rs:769-775`). The claim lives only in memory (`active_reserves_`). Each claim declares an owned-ledger entry (`engine.cpp:2906-2907`) that `jobs_reserve_release` never releases (`:2912-2925`), so the AI's ledger fills with stale "sprint card" entries.
- `bus_who`: any name, including one that does not exist, is "live" because missing presence defaults to On (`engine.cpp:2886-2892`, `app/bus/types.h:101`). This defeats `hook_seat`'s "not on the bus" check (`card_machine.star:184-186`).
- `host_store_commit` with `dry_run`: says ok without validating anything (`engine.cpp:2746-2750`).
- Fix: return the real status (receipt, ledger result, AI existence) and make the Rust wrappers return what the host said.

### M7. `sprint_store_cas_tx` reports any store error as a CAS conflict, and returns made-up versions
- Where: `engine.cpp:2689-2693` maps every failed transaction to `{"ok":false,"conflict":""}`. `:2685` reports `cur_v + 1` as the new version, while the store sets the version to the batch sequence (`store.cpp:650`).
- Failure scenario: the disk fills. `_tx_cas` retries five times and reports "concurrent write conflict" (`card_machine.star:29-38`), which names the wrong cause.
- Fix: return the store's status code and the committed sequence.

### M8. Blocking work on the single event loop
- The nova CLI bridge blocks up to 5 s per call (`engine.cpp:263-337`, `engine.h:77`), so all bus delivery, sync and MCP wait behind it. Longer nova tools are cut at 5 s (drivers M7, still open).
- Compaction runs inside the committing call (`store.cpp:324-327`).
- Starlark compile can take up to 5 s (`starlark.cpp:1233,1283`) and runs on the RPC path.
- The SSP MCP reader appends to `rx_accum[cid]` until it sees a newline, with no bound (`engine.cpp:4896-4906`).
- Failure scenario: an AI runs a nova tool that prints slowly. For 5 s no peer message is delivered and the window gets no sync.
- Fix: run the bridge and compaction off-loop with a completion callback, and bound the per-channel line buffer.

### M9. The store snapshot has a 2 GiB ceiling, and past it every commit re-encodes the whole store for nothing
- Where: `app/store/journal.h:33`, `journal.cpp:525-528`. `Store::compact` encodes the full snapshot before the size check (`store.cpp:585`), and auto-compaction retries on every commit after the log passes 4 MiB (`:316-327`).
- Failure scenario: H1's growth pushes records plus history past 2 GiB. Each commit builds a 2 GiB buffer and then drops it, and the log grows without bound.
- Fix: stream the snapshot (or split it) and back off after a refused compaction.

### M10. In-memory side effects inside retried transactions (state M8: still open)
- Where: `bus.cpp:1648` (`woke_from_off_.erase`), `:1663` (`restarted_since_last_turn`), `:1716-1724` (`friend_notes_.ready/given`), `:525-533` (`remove_ai` friend notes), `:1241` (`woke_from_off_.insert`). All run inside `mutate` lambdas that a CAS conflict reruns or a failed commit discards.
- Failure scenario: the take commit fails after `woke_from_off_` was erased. The next turn does not get the return summary.
- Fix: compute these inside the lambda, then apply them to memory only after the commit succeeds.

### M11. Unknown-stage notices only surface when new mail arrives (state M7: still open)
- Where: `bus.cpp:1624` returns on an empty batch before the Unknown notice loop at `:1668-1682`. The fast path counts only Queued/WakeFailed (`:1525-1530`).
- Failure scenario: a driver dies mid-delivery on a non-authoritative session. The AI is never told about the Unknown message unless someone writes to it again.
- Fix: treat untold Unknown messages as work for the session.

### L1. `jobs_now_ms` wraps every 11.6 days (game M1: still open)
`engine.cpp:2939` (`now % 1e9`) and `game_builtins.rs:756-758` (i32). Sprint leases computed across the wrap go wrong. Fix: return full ms as i64.

### L2. The bus turn number is not the driver's turn
`bus.cpp:1647` counts every take, failed ones included, and `delivery_status` reports it as "given it in turn N" (`:1023-1025`). Fix: store the driver's turn id from `vendor_turn_id`.

### L3. Delivery order uses wall-clock time before sequence
`bus.cpp:684-686` and `:1625-1627` sort by `sent_at_ms` first. If the clock steps back, newer mail goes first. Fix: sort by `seq` alone.

### L4. Timers arrive as peer turns, never as wake turns
`WakeDeliveryRequest` has no wake flag (`app/bus/traits.h:276-285`). The engine submits with `is_peer = peer_talk` (`engine.cpp:117`), so `open_turn_is_wake` is never set from the bus. Fix: carry `from_timer` through.

### L5. Small store durability and locking gaps (fable M29 / state L5, state M5: still open)
`posix_fs.cpp:297-302` makes the store dir without syncing its parent. `Store::disk_kinds()` returns a reference to a guarded map without the lock (`store.cpp:906-908`).

### L6. Silent truncation and dead limits in the bus
The return summary cuts lists at 20 with no "and N more" (`presence.cpp:557,563`). `kMaxOpenWakesPerAuthor` (`types.h:23`) is declared and never used.

### L7. Bridge output cap is reported as a timeout
At 256 KiB the reader stops (`engine.cpp:272-293`). The child then blocks on a full pipe until the deadline, and the call reports `timed_out` instead of `truncated`.

### L8. The window re-stats every .star file on each render
`engine.cpp:3710` calls `reload_starlark_if_changed`, which stats the whole tree (`starlark.cpp:1129-1165`). UNVERIFIED: the exact render rate.

### L9. A test-only fault string can turn off the fleet write grant check
`scripts/fleet/records.star:436` skips `host_has_grant` when `host_fault_mode() == "unauthwrite"`. Nothing sets `cfg_.fault_mode` in production today (`engine.h`, `engine_main.cpp`), so this is latent.

## 3. Hard limits found (anything other than the 1024-children cap is unrequested)

Bus (`app/bus`)
- Subject at most 4096 bytes: `types.h:17`, enforced at `bus.cpp:714`.
- `reply_to` at most 256 bytes: `types.h:18`, `bus.cpp:795`.
- Timed message and board note at most 4000 characters: `types.h:19`, `scheduler.cpp:332`, `:496`.
- Slug at most 128 bytes (silently cut): `types.h:20`, `codec.cpp:220`.
- Wake key at most 64 bytes: `types.h:21`, `codec.cpp:351`.
- Duty note at most 200 bytes: `types.h:22`, `bus.cpp:1191`.
- 50 open board notes per author: `types.h:24`, `scheduler.cpp:528`.
- Board shows 20 open notes: `types.h:25`, `scheduler.cpp:620`, `:636`; also `app/broker/board_tools.h:19`.
- 20 attachments per note, 10 MiB each, 50 MiB total: `types.h:26-28`, `scheduler.cpp:499-519`.
- Wakes at most 30 days ahead: `types.h:29`, `scheduler.cpp:54`.
- `every` from 5 m to 30 d: `types.h:30-31`, `scheduler.cpp:254`.
- Taken board notes dropped after 30 d: `types.h:32`, `scheduler.cpp:603-610`.
- Retired bridge streams refused after 7 d: `types.h:33`, `bus.cpp:995`.
- Friend-note coalesce 30 s, stuck after 10 min: `types.h:34-35`.
- 50 held friend notes per AI (oldest dropped): `types.h:37`, `presence.cpp:383,390`.
- Return summary lists cut at 20: `types.h:39`, `presence.cpp:557,563`.
- 32 overdue one-shot wakes per turn: `scheduler.h:54`, `bus.cpp:1640`.
- 16 CAS retries: `bus.cpp:16`.
- 4 message-id attempts: `bus.cpp:109`.
- Session list page of 32: `addressing.cpp:118`.
- Pip "why" cut at 300 bytes: `bus.cpp:1169-1173`.
- `kMaxOpenWakesPerAuthor = 50`: declared at `types.h:23`, never enforced.

Store (`app/store`)
- Kind at most 255 bytes, key at most 4096 bytes, value at most 64 MiB: `store.h:23-25`.
- History of 10,000 entries or 16 MiB: `store.h:114-115`.
- Auto-compact at 4 MiB of log: `store.h:116`.
- Journal batch and snapshot at most 2 GiB: `journal.h:33`.
- Gate-file create retries 64: `posix_fs.cpp:501`.

Engine (`app/engine`)
- Session-creation queue of 64: `engine.cpp:2049`.
- 256 session-create receipts kept: `engine.cpp:2063`.
- nova CLI bridge: 5,000 ms deadline (`engine.h:77`) and 256 KiB output (`engine.cpp:272`).
- Roster file at most 2 MiB: `engine.cpp:578`.
- 20 corrupt sessions listed: `engine.cpp:3198`.
- SSP reads: 256 KiB per MCP chunk (`engine.cpp:4896`), 1024 B per control read (`:4912`).
- `jobs_now_ms` modulo 1e9: `engine.cpp:2939`.

Starlark (`app/starlark`)
- Per call: 100,000 steps, 500 ms, 16 MiB heap, depth 64: `starlark.h:25-29`.
- Compile: 2,000,000 steps, 5,000 ms, 32 MiB, depth 96: `starlark.cpp:1233`, `:1283`.
- 4,096 audits, traces and jobs (oldest evicted); 1,024 secret handles: `starlark.h:126-129`.
- JSON depth 64, repr depth 64, source bracket depth 64, 512 expression ops: `rust/src/lib.rs:945`, `:1082`, `:1197-1198`.
- Eval stack 8 MiB to 512 MiB: `rust/src/lib.rs:1849-1850`.
- Script tree limited to six subdirectories (prelude, policy, tools, fleet, sprint, views); others are ignored: `starlark.cpp:1148`.

Behaviour hard-coded in C++ that should be config: the server GUID (`engine.h:62`); store options (the engine passes none, `engine.cpp:1277`); the person-first and credit-hold delivery policy (`engine.cpp:80-114`); the `store_get` prefix routing (`rust/src/lib.rs:556-566`); the script subdirectory list (`starlark.cpp:1148`); the all-on capability policy with no job-kind list (`starlark.h:37-47`).

## 4. Status of earlier IDs

| ID | Claim | Status now | Evidence |
|---|---|---|---|
| state.md H3 | Message delivered twice past the 10-min lease | FIXED | Lease unused (`bus.h:24-25`); TakenPending is never requeued by time; test `bus_test.cpp:1427-1440`. A crash-window duplicate remains (M1). |
| fable-whole H6 | Bus state is one blob that only grows | PARTLY FIXED | Split into per-record keys (`engine.cpp:946-1012`), but the meta is one blob rewritten on every mutation, and nothing is pruned (C1, H1). |
| state.md C1 | Whole bus rewritten as one record | FIXED (per-record) | `bus.cpp:256-300`. Meta growth remains (C1). |
| state.md C3 | Production engine never delivers bus messages | FIXED | `engine.cpp:1519` (`auto_dispatch = true`), `:2481-2482`. |
| state.md H4 / fable M25 | Bridge dedupe committed before relay | OPEN | `bus.cpp:848`, `:937-938` (M2). |
| state.md M7 | Unknown notices only with new mail | OPEN | `bus.cpp:1624` vs `:1668` (M11). |
| state.md M8 | Side effects in the mutate lambda | OPEN | M10. |
| state.md L4 | Unbounded sets | OPEN | `types.h:341`, `:347` (C1). |
| state.md L3 | "Zero-alloc" dispatch | OPEN | `dispatch_all` builds a new scratch per session (`bus.cpp:1435-1438`), and the backend has no `peek_keyed_version`, so every dispatch reloads. |
| state.md M1 | Watch order, callbacks after unwatch | OPEN (low impact) | Dispatch outside the lock (`store.cpp:319-322`); the engine is single-threaded today. |
| state.md M3 | Failed commit can be durable | OPEN (now labelled "uncertain") | `journal.cpp:463-467`. |
| state.md M4 | Bit rot in the last batch drops data | FIXED | The committed floor file refuses the open (`journal.cpp:247-262`, `:337-350`). |
| state.md M5 | `disk_kinds()` without the lock | OPEN | `store.cpp:906-908`. |
| state.md L1 | Memory amplification | OPEN | `floor_records_` is a second copy (`store.cpp:830`, `:860-861`). |
| state.md L5 / fable M29 | Parent dir not synced | OPEN | `posix_fs.cpp:297-302`. |
| fable-whole H5 / state M2 | History poisons the store | FIXED (not re-checked in depth) | Auto-compaction failure is ignored (`store.cpp:324-327`). |
| game.md C4 | Rust per-call mock defaults to success | FIXED | `game_builtins.rs:194-213`, `lib.rs:571-578`. |
| whole.md C4 / fable H22 | Host silently uses an in-memory mock | PARTLY FIXED | The Rust side fails closed. The C++ host still serves store_get, store_txn, job_request and trace_emit from memory (H4), and engine capabilities fake success (M6). |
| game.md H3 | A13 surface unwired | OPEN | job_request, store_txn and trace_emit have no engine backing (H4). |
| game.md C3 / whole.md H4 | Broken script bricks the engine; no live edit | PARTLY FIXED | The server stays up and reload keeps last-good; at boot there is no last-good (M4). |
| whole.md M10 / game.md H2 | Custom dispatcher bypasses policy | FIXED | Policy check before the dispatcher (`starlark.cpp:455-592`). |
| drivers.md C2 | `host_has_grant` always true | FIXED | `engine.cpp:2846-2864` checks the transport principal. |
| game.md M1 | Game clock wraps | OPEN | `engine.cpp:2939` (L1). |
| drivers.md M7 | Bridge: 5 s of silence is a failure | OPEN | `engine.h:77`, `engine.cpp:269` (M8). |
| drivers.md M3 | 64 MiB value cap wedges sessions | OPEN (cap present) | `store.h:25`. Session growth not re-checked (outside this slice). |
| fable-whole H1 / whole H1 | State dir defaults to /tmp | FIXED | `engine.cpp:4475-4491` refuses a throwaway store. |
| fable-whole H20 | One bad session record bricks open | FIXED for sessions; same flaw OPEN for bus records | M3. |
| fable-whole H17 | Secret scan evadable/quadratic | UNVERIFIED (not re-read) | `app/bus/scanner.cpp`. |
| game.md M10 | Deadline does not cover host calls | UNVERIFIED (not re-read) | `rust/src/lib.rs`. |
