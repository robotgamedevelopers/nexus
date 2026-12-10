# nexus 2: a server GUID, a global session id, and every session on the bus

Status: **specification, no code.** Rowan, 2026-12-05, on `v2`, revised after three cold reads. Part of A2 (store),
A6 (timers), A8 (sessions) and A9 (bus) in [nexus-2-layers.md](nexus-2-layers.md). The bus bridge to nova-bus,
until A9 replaces it, is [nexus-2-nova-bus-bridge.md](nexus-2-nova-bus-bridge.md). All of Glenn's words from
2026-12-05 are in PR #1016's description. Three of them govern this spec:

- "I'd like there to be a unique session id guid (in nexus) per-session, unique across ALL sessions and all AIs
  historically."
- "Yes. One home server only. No distributed programming needed."
- "A name and an id for everything that is globally unique, so we can work with others."

**Today** (main 9888094a): a session id is a per-store `uint64` (`src/sync/sessions.h:46`). The bus addresses an AI
by name only, and mail goes to its lowest open session. Only one session can listen (`bus-listener.ts`: "This AI
already has a listener."), which is the friction Glenn named. Draft #969 is superseded.

**In short.** A nexus has one home server, and everything else is its client. The server gets a GUID once, and
`<server GUID>.<session id>` names a session forever, across every nexus. Inside one nexus, `rowan` is Rowan's
continuing session, `rowan.84` is session 84, and `rowan-inky` is the session named "inky". Each session has its own
inbox. A message never runs twice, and is never silently lost. In one rare case nexus cannot know whether a vendor
took a message: its driver died while handing it over, and that vendor gives no way to check. nexus then does not
guess. It tells the AI and the sender that the message may have arrived.

## 0. One home server, client/server

1. Sessions, the address table, inboxes, timers and bus messages live in **one home server's application store**.
   The home server is the single authority for all of them. Windows and other servers are its clients. A session
   whose driver runs on another machine is still numbered, addressed and held by the home server. Nothing here is
   peer-to-peer or replicated.
2. **The home binding** is a small file the home server keeps on its machine, outside the store. It holds the server
   GUID, the **machine id** (`IOPlatformUUID` on macOS, `/etc/machine-id` on Linux), the store's path, and the
   high-water mark of `next`. There is at most one binding per machine. It lives in its own directory, which is
   excluded from every backup: `tmutil addexclusion` (sticky) on macOS, and on Linux a `CACHEDIR.TAG` in it (honoured
   by tar `--exclude-caches`, borg and restic `--exclude-caches`), plus the exclusion in nexus's backup docs. A
   whole-machine restore therefore has no binding.
3. **A store opens writable only if** a binding on this machine matches its GUID and path, its last record is not
   `retired` (unless it is mid-activation, 0.4), and its `next` check passes (1.2). Otherwise it opens **read-only**, one outcome everywhere. A
   read-only store keeps the GUID, says `read-only` in `who` and `/info`, and never mints, delivers, moves mail or
   fires timers.
4. **Retire and take-home.**
   - **Prepare.** The target machine first runs `nexus-server prepare-home`. It creates and fsyncs a **handover
     capability** in its excluded binding directory: a random handover id, the store path, and the machine id.
   - **Retire.** The old home server's last act is a `retired` record naming exactly one target: its `next`, the
     target's machine id and store path, and that handover id. The same act deletes the old binding.
   - **Take.** `nexus-server take-home` keeps the GUID only where a capability on this machine matches the marker.
     Activation is four durable steps, each fsynced, in this order:
     1. mark the capability consumed;
     2. write the binding, recording the consumed handover id;
     3. append an `activated` record, with the handover id, to the journal;
     4. delete the capability.
   - **Restart mid-activation.** An open on this machine finishes that exact activation, idempotently, before it
     serves anything. A consumed capability with no binding resumes at step 2. A store whose last record is `retired`,
     with a binding that records this marker's handover id as consumed, is **mid-activation, not retired**, and step 3
     is appended. A leftover capability whose handover id is already activated is deleted. After step 4 the store
     opens as an ordinary home store, before its first mint too. `take-home` on a store already activated here
     answers "already home" and changes nothing, so a repeat never rotates the GUID.
   - **Otherwise a new GUID.** With no matching capability, `take-home` mints a **new** GUID (1.4). That covers a
     replayed copy of the retired snapshot, a second copy, and the same machine and path after the binding
     directory is lost. The capability is never in a backup or a store copy, so replaying a snapshot cannot bring
     it back.

## 1. Identity

1. **The server GUID** is a UUIDv7, minted once per installation. It is kept through swaps, upgrades and a
   handed-over move. A new installation, or a `take-home` that is not the handover's target, mints a new one.
2. **The session id** is the store's `uint64` counter, and it is never reused. Minting is a store commit, then the
   binding's high-water mark is raised and fsynced. An id is used anywhere (an envelope, `/info`, a log line, a
   driver) only after both. At open, `next` must be above every id held and not below the binding's high-water mark,
   or the store opens read-only. A binding that is behind the store (a crash between the two writes) is raised at
   open.
3. **A session's global identity is `<server GUID>.<session id>`**, e.g. `0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4.84`.
   Inside one nexus the id is enough, and anything leaving it carries the full form. An identity of this server at or
   above `next` is refused.
4. **The one case the composite cannot cover alone** is a restore after the home server is lost. The restored store's
   `next` may be behind, so ids would repeat under the old GUID. `take-home` without the handover therefore mints a
   new GUID and appends `(old GUID, next)` to `predecessors`. Mail to `<old GUID>.<n>` reaches session `n` when `n` is
   below that `next`, and is refused above it.
5. Glenn's rule for names and ids, applied to sessions: a session's **name** is its `/name` slug, and its **id** is
   `<server GUID>.<session id>`.

## 2. Addresses inside one nexus

1. A live session's addresses, in precedence order (shown in this order, and a sender is named by the first):
   `<ai>-<slug>` while it has a `/name`; `<ai>.<id>`; and its identity. Bare `<ai>` reaches the continuing session
   (3.2). The first two are **short** addresses, which name live sessions. The identity names a session forever.
2. **The slug.** ASCII letters are lowercased, and every run of anything outside `[a-z0-9._]`, non-ASCII included,
   becomes one `-`. Leading and trailing `-` and `.` are trimmed, the address is cut to 128 characters, and trimmed
   again. A name with no ASCII letters or digits gives no name address. Every check runs on this final address.
3. **The address table** is the authority. It holds every nexus AI's name, every name in the union of all bus
   rosters, and every live session's short addresses. Each maps to one target. For each short address it also keeps
   `lastHolder`, the most recent archived session that held it. Comparison ignores case, and addresses are never
   parsed at a hyphen.
4. **Uniqueness by construction.** nexus refuses (ignoring case) an AI name that ends in `.<digits>` or is shaped
   like a GUID, and a slug ending in `.<digits>`. An id is all digits, so `<ai>.<id>` never equals a nexus AI's name
   or a name address. The only clash left is a name in an outside roster: a session whose `<ai>.<id>` is already in
   the table when it is minted gets no id address, and is told.
5. `/name` is refused when its address is in the table: "`rowan-code` is already an AI's name; pick another name."
6. A name added later wins. If an AI or a roster name is added equal to a live session's short address, the address
   is withdrawn from the session, and the session is told.
7. **Load** (Command-L) brings a session back with its id and identity, and with its name address unless the table
   holds it. If its AI has no live session, the loaded session becomes continuing and takes the held mail. Otherwise
   Load never takes continuing. A removed AI's sessions cannot be loaded.
8. **Resolving `to`** (with any `nexus/` removed): a live holder always wins. A short address held only by an archived
   session is refused, naming its `lastHolder` and the continuing session. An identity of this nexus forwards under
   4.3. Also refused, each with its reason: a name that matches nothing (the nearest candidates are listed); another
   nexus's identity, until the coordination spec; and a `reply_to` whose original has no `from` identity. A short
   name that is released and later taken by another session reaches the new holder. A sender that needs the same
   session over time uses its identity.

## 3. Every session on the bus

1. There is no listener seat. Each live session has an inbox, and the server starts that session's driver to take a
   message. A message waking an idle named session is intended. It waits, without waking anything, while the AI is
   signed out or out of credits, or while the session's machine is not connected. The sender's status says "not yet:
   <cause>", and also says so if the driver cannot start. **At most one driver runs per session.**
2. **The continuing session** is the lowest id among live sessions on the AI's default instance (the first one it
   lists), or else on any instance. It is chosen when an AI with no live session gets one (Command-N or Load), or when
   the continuing session is archived, and it stays until it is archived. Today's rule, by contrast, recomputes at
   every look. Mail to bare `<ai>` goes to the continuing session at acceptance. With no live session the mail is
   held, and the sender is told "held, no session". A message never opens a session.
3. An **envelope** carries the sender's server GUID, AI and session id, and shows "message from rowan-inky
   (rowan.84)". A `reply_to` resolves through the original's `from` identity, never through the name it showed. Peer
   and roster checks use the sender's AI.
4. Sessions of one AI talk to each other. Glenn's "including your own" is read as "your own AI's other sessions". An
   immediate send to the sending session itself is refused when it is accepted. Mail later moved to its own sender is
   marked "your own message, moved".
5. **Delivery: at most one turn per message, and never silently lost.**
   - **Take** is one store commit, made before anything reaches the vendor. It binds the message to its originating
     session, a nexus turn number and an attempt id. The prompt carries the message's stable id, and every lookup
     matches by that id. When the harness accepts, the vendor's turn id is recorded, and from then on the message is
     final. A turn that is then cut stays visible as interrupted.
   - An attempt with no recorded turn is **pending**. A local process exiting is no fence, because the vendor can
     still accept late. Each driver declares whether it has **authoritative acceptance**: either a vendor idempotency
     key keyed by the message id, or a vendor-side fence (for example, a session that serializes turns, so that a
     confirmed later turn proves no earlier one will land). Reconciling starts only after the session's previous
     driver is seen to exit. Its states are `pending-unknown` (awaiting an authoritative answer),
     `reconciled-positive`, `reconciled-negative`, and `unknown` (an incapable driver).
   - **With the capability**, an authoritative lookup settles the attempt. The `Reconcile` transition does this in
     one store transaction, together with where the message goes:
     - `reconciled-positive`: the message stays attached to its original turn, even if the session has since been
       archived.
     - `reconciled-negative` while the origin session is live: the message is offered again there.
     - `reconciled-negative` after the origin was archived: the message goes to the AI's continuing inbox as it is
       now, or is held if there is no live session. It is never offered back to the archived session.
     - `reconciled-negative` after the AI was removed: the message is returned to its sender with a notice.
     A lookup that is not yet authoritative decides nothing.
   - **Without it** there is no automatic retry. The message becomes "unknown: may have been accepted by rowan.84".
     It is never offered again. The AI is told once, on its next prompt, with the message id and text, and the
     sender's status says the same.
   - A pending message stays bound to its session, with the status "awaiting confirmation from rowan.84".
6. **Timers** belong to the AI. A `key` is shared across its sessions, and `scheduled` shows the session that set
   each timer. A name or id address resolves to an identity when the timer is **set**. A bare `<ai>` resolves when it
   **fires**. Firing is one store transaction: it consumes the due occurrence and enqueues its envelope, under a
   stable occurrence id (the timer and its due time) that enqueueing deduplicates. A self-wake comes from the timer,
   so 3.4 does not refuse it.

## 4. Archive and removal

1. **Archive** (Command-W, the only way a session closes) first reconciles every taken message in the session (3.5).
   In the same store transaction, it then moves each never-taken message, and each one whose attempt failed, to the
   continuing session, which is chosen first if this session was it. With no live session left, the mail is held. A
   message still pending, or unknown, stays bound to the archived session.
   A message still pending when its session is archived is routed later, by its own `Reconcile` (3.5).
2. Moved mail joins the inbox in acceptance-time order, with ties broken by message id. Each moved message records
   `moved_to` and `moved_at`, and the sender is told "moved from rowan.84, which was archived, to rowan.12".
3. Later mail to an archived session's identity (a reply, or a timer firing) goes the same way. Its short addresses
   are refused (2.8).
4. **Removing an AI** reconciles its taken messages as in 4.1, then returns its never-taken and failed mail to each
   sender with a notice. Pending and unknown messages keep the AI's record, marked removed. It cancels the AI's
   timers. Timers others set to its identities are refused when they fire, with a notice to whoever set them. Mail to
   its identities is refused, and notices addressed to it are dropped and logged. Sessions record their AI by
   `ai_uid`, which is never reused, so a new AI with the same name inherits nothing.
5. **`/merge` and `/close all` stop busy sessions immediately and never wait** (Glenn, v1 PR #1293 `74e09c8b`: "when the user says do it, we do it"; "Make `/close all` do the same thing as `/close`."). Neither command waits on or refuses a busy session: any active turn is stopped immediately before archiving the session via 4.1. A `/merge` durably records its `dropped` and `stopped` lists in the store so both survive a server restart.

## 5. `who` and `/info`

`who`'s header gives the server GUID, and `read-only` when the store is read-only. Each AI's line is as today. Then
one tab-separated line per live session, beginning with the field `session`: AI, addresses by precedence, identity,
slug (never the raw `/name`), state, and `continuing` or `-`. `/info` shows the server GUID, the session's addresses
and its identity.

## 6. Working with another nexus

Another person will run their own nexus, and the two are expected to coordinate: their AIs message each other, review
each other's work, and hand work across. With the rules above, a session in Alice's nexus is `A.84` to everyone, and a
reply from Bob's nexus to `A.84` reaches it, or its successor under 4.3, without either server holding the other's
state. **The boundary:** this spec gives identity and addressing only. How two home servers connect, authenticate and
consent, how a send names the other nexus, and what one may ask of the other belong to the roadmap row "Organizations"
(`v2-coordination`, not started). Until then, sends to another nexus's identity are refused.

## 7. Data model

`schema/Nexus.schema`, with appended fields only, in v2's first store format (formats.md rule 1; nexus-2.md open
question 3):

| record | fields |
|---|---|
| A2 install record | `server_guid`, `predecessors [](guid, next)`, `next_ai_uid` |
| handover capability (file in the binding directory, never in the store) | handover id, store path, machine id, `consumed` |
| journal | `retired`: `next`, target machine id and path, handover id, time; `activated`: handover id, time |
| home binding (file, not in the store) | GUID, machine id, store path, high-water `next`, consumed handover id |
| `Snapshot` | `next_session` (exists) |
| A2 AI record | `ai_uid`, `removed` |
| A8 session record | `ai_uid` |
| address table | `lastHolder` per short address |
| A9 message | `from_server`, `from_ai`, `from_session`, `from_address`, `to_address`, `to_session`, `origin_session`, `attempt`, `turn`, `vendor_turn`, `state` (inbox, held, pending-unknown, reconciled-positive, reconciled-negative, unknown, returned), `upstream_id` (bridge), `moved_to`, `moved_at`, `occurrence` |
| A6 timer | `set_by_session`, `to` (an identity or a bare `<ai>`), `last_occurrence` |

## 8. Migration

1. A 1.0 store opens **read-only** under v2, except under an explicit `take-home` (or `--home`) on its own machine.
   That mints the server GUID and the `ai_uid`s with the oldest-reader marker in one journal step, records "binding
   owed" for this machine and path, and then writes the binding. An open that finds "binding owed" for its own
   machine and path finishes the job. Session ids are kept (84 stays 84).
2. An AI name that v2 would refuse stops the migration, with a notice that names it. The person renames it in 1.0
   first.
3. A fleet server's own 1.0 store stays read-only, as history, and that server becomes a client of the home server.
   Leaving 1.0 is one-way, and the 1.0 store is left untouched.

## 9. The model

`models/SessionAddresses.tla`, bound by `tests/model/session_addresses_walk.cpp`, which drives the hub and the bus
store itself. It has one home store and two competing copies, with a binding per machine. The vendor sits outside
every store, and its accepts become visible late.

- **Actions:** `Open`, `Name`, `AddAI`, `RemoveAI`, `RosterAdd`, `Send`, `Reply`, `SetTimer`, `Fire`, `Take`,
  `Offer` (two offers may race), `EndProcess`, `VendorAccept` (can fire after `EndProcess`), `VendorFence`,
  `MakeVisible`, `RecordTurn`, `Reconcile`, `MarkUnknown`, `Archive`, `Load`, `Compact`, `Swap`, `Retire`, `Copy`,
  `ReplayMarker`, `PrepareHome`, the four activation steps (`ConsumeCap`, `WriteBinding`, `AppendActivated`,
  `DeleteCap`), `RepeatTakeHome`, `LoseBindingDir`, `RestoreMachine` (a whole machine, without its binding),
  `OpenStore`, `TakeHome`, and `Crash` between any two writes. `Reconcile` may fire late, after `Archive`, a change
  of continuing session, or `RemoveAI`.
- **Invariants:**
  - `AddressUnique`: no address names two targets.
  - `OneWritable`: at most one store is writable per GUID.
  - `IdOnce`: no (GUID, id) pair is ever minted twice.
  - `OneTurn`: the vendor accepts each message id at most once.
  - `NeverSilentlyLost`: every accepted message is in exactly one inbox or `held`, pending, turned, returned with a
    notice, or unknown with the AI and the sender told; every timer occurrence is still due or enqueued.
  - `FencedRetry`: a retry happens only for a capable driver, after `VendorFence` and a visible negative.
  - `OneDriver`: at most one driver runs per session.
  - `NoSelfSend`.
  - `ContinuingUnique`.
  - `ReplyByIdentity`.
  - `TimerTarget`.
  - `ReadOnlyInert`.
  - `UsedOnlyCommitted`.
  - `OneHandover`: a retired GUID is kept at most once, and only where a matching capability was consumed.
  - `NoOfferToArchived`: no message is ever offered in an archived session.
  - `ActivationCompletes` (liveness, with `OpenStore` fair): a store whose capability was consumed is eventually
    writable under the same GUID, and is never stuck read-only or given a new GUID by a restart or a repeated take.
  - `RemovedInert`: a removed AI gets no new message, timer or Load.
- **Liveness** (with the fair actions): every inbox message is eventually taken; every pending attempt of a capable
  driver whose vendor session is reachable is eventually settled; every timer eventually fires.
- **Reversed witnesses:**
  - An `Archive` that moves a taken message breaks `OneTurn`.
  - An `Archive` that drops the inbox breaks `NeverSilentlyLost`.
  - A retry after `EndProcess` without `VendorFence`, or any retry by an incapable driver, breaks `OneTurn`.
  - A reconcile while the previous driver still runs breaks `OneDriver`.
  - A late negative offered back to the archived session breaks `NoOfferToArchived`.
  - An activation with no `activated` record, or an open that treats a retired-last store with a consumed binding as
    retired, breaks `ActivationCompletes`. A repeated take that mints breaks `IdOnce` through `predecessors` churn.
  - A same-GUID `TakeHome` that trusts a `used_handovers` list kept in the store, rather than the capability, breaks
    `IdOnce` when the original snapshot is replayed after the binding directory is lost.
  - A `retired` store that opens writable, a `TakeHome` off the named target, a replayed marker, a binding carried
    through `RestoreMachine`, or an `OpenStore` that trusts the store's own path breaks `OneWritable` or `IdOnce`.
  - Using an id before the binding is raised breaks `IdOnce` after a restore.
  - Firing in two transactions breaks `NeverSilentlyLost`.
  - A name or id timer resolved at fire time breaks `TimerTarget`.
  - A reply resolved by name breaks `ReplyByIdentity`.
  - `<ai>-<id>` with `AddAI("c-2")`, a `Name` without the check, or a minted id address that clashes with a roster
    name breaks `AddressUnique`.
  - A removed AI's timer that still fires breaks `RemovedInert`.
- **Tests on a real store** count vendor turns across sessions:
  - a crash before the accept, and a crash after it, each through archive, restart and Load;
  - a fixture vendor that accepts after the local process exits, run with a capable driver (one turn) and an
    incapable one (unknown, told once), with the two outcomes told apart;
  - a crash between the store commit and the binding update;
  - two copies racing `take-home`;
  - the same machine and path after a take, then a mint, then loss of the binding directory, then a replay of the
    original retired snapshot (it must take a new GUID);
  - a restart after each activation step (capability consumed, binding written, `activated` appended, capability
    deleted), including after the final cleanup but before any mint, each opening writable under the same GUID, and
    a repeated `take-home` at each point answering "already home";
  - a late negative after archive, after a change of continuing session, and after `RemoveAI` with no `Load`;
  - a whole-machine restore.

## 10. Open questions

1. **Which vendors give authoritative acceptance.** Each driver's tests prove it against the late-accept fixture.
   Recommendation: assume none until it is shown.
2. **A capable driver's pending attempt whose vendor session is gone for good.** Recommendation: once the vendor
   confirms the session is gone, treat the message as unknown (3.5).
