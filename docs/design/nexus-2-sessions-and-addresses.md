# nexus 2: a server GUID, a global session id, and every session on the bus

Status: **specification, no code.** Written 2026-12-05 on `v2` by Rowan, who was given the call ("it's your call"),
and revised after two cold readers' reviews and Glenn's rulings the same day. It belongs to the application layer's A2
(store), A6 (timers), A8 (sessions) and A9 (bus) in [nexus-2-layers.md](nexus-2-layers.md). It is secured by the same
bar as they are: a TLA+ model bound by a trace walk, reversed witnesses, and tests on a real store.

## Glenn's words (2026-12-05, in order)

- "I'd also like an extension to be made such that there can be multiple Rowans. each session here can talk with each
  other session, including your own, and other AIs."
- "rowan-nexus, rowan-inky would be cool, if you can create a unique name from the session name, or use the session id"
- "it's your call. the real unique thing is the session id. do we have that yet? I'd like there to be a unique session
  id guid (in nexus) per-session, unique across ALL sessions and all AIs historically."
- "Lets make this v2, but do the spec now."
- "It was a friction point btw. inside Claude when only one of your sessions could hook into the bus at a time."
- "Yes. One home server only. No distributed programming needed."
- "we are client/server as a deliberate choice"
- "Also, if you need to talk with other AIs, there should be a guid for OUR server instance"
- "so it is <server instance>.<session id> and now we are globally unique see"
- "And we will coordinate with it" (our nexus working together with another person's nexus)
- "A name and an id for everything that is globally unique, so we can work with others."

## What there is today (main at 9888094a)

- A session's id is `SessionId = std::uint64_t` (`src/sync/sessions.h:46`), minted by the server from 1 and never
  reused: "session 84". The snapshot keeps the next id (`Snapshot.next_session`). Nothing names the server, so 84 is
  unique in one store only.
- An AI has several sessions: Command-N, Command-W (archive), `/name`, and Command-L, which is on the roadmap. Mail to
  the AI goes to its **continuing session**, the lowest open id on its default instance (AGENTS.md), the first instance its AI lists (`docs/accounts.md`, `instances`).
- The bus addresses an AI by name only: `nexus_bus_send`'s `to` is `^(?:nexus\/)?[A-Za-z0-9][A-Za-z0-9._-]{0,127}$`
  (`drivers/rpc/nexus_rpc/bus_tool.py`). AI names hold hyphens (`rowan-code` is Rowan outside nexus), and a second AI
  of a product is named `<Product>-2` (`src/accounts/registry.h:127`, `isName`: 1 to 64 characters).
- The friction Glenn names is inside nexus. The Claude driver's `--bus-listener` grant runs `nova-bus hook --as <ai>`
  and turns away a second session with "This AI already has a listener." (`drivers/claude/src/bus-listener.ts`).
  Draft PR #969 (one listener, held by the continuing session) goes the other way and has two blocking bugs. This spec
  supersedes it.

## In plain words

A nexus is one home server, and everything else is a client of it. The server gets a GUID once, when it is installed.
A session keeps the number it has today. Together, `<server GUID>.<session id>` names a session uniquely across every
nexus, for all time.

Inside one nexus, short addresses work: `rowan` is Rowan's continuing session, `rowan.84` is session 84, and
`rowan-inky` is the session named "inky". Every session has its own inbox and wakes itself, so there is no listener
seat to fight over. Rowan's sessions can talk to each other, and other AIs can talk to any of them. Mail is never silently lost:
if a session closes with mail waiting, the mail moves to the continuing session, and the sender is told where it went.
A message never runs twice. In one rare case nexus cannot know whether the vendor took a message: its driver died
while handing it over, and that vendor gives no way to check. nexus then does not guess or retry. It tells the AI and
the sender that the message may or may not have arrived, and leaves the choice to them.

## 0. One home server, client/server

1. Sessions, the address table, inboxes, timers and the bus's messages live in **one home server's application
   store**. The home server is the single authority for sessions, ids, addresses, inboxes and delivery. Windows and the
   fleet's other servers are its clients. A session whose driver runs on another machine is still numbered, addressed
   and held by the home server. Nothing in this spec is peer-to-peer or replicated.
2. **Home or copy is decided at open**, from a **home binding** that a copy of the store does not carry. The binding
   is a small file the home server writes on its own machine, outside the store. It holds the server GUID, the
   machine's id, the store's path, and the highest `next` the server has committed. A store opened without a matching
   binding (another machine, another path, no binding, or a store whose `next` is below the binding's) opens
   **read-only**. A read-only copy keeps the GUID, says `read-only` in `who` and `/info`, and never mints, delivers,
   moves mail or fires timers.
3. **Becoming home is an explicit verb** (`nexus-server take-home`), run by the person. As its last act, the old home
   server writes a **retired** marker that names exactly one destination: `next=N`, the destination's machine id and
   store path, and a one-time handover id. `take-home` keeps the server GUID only on that destination, and only if the
   journal's last record is that marker and its handover id has not been used. It then records the handover id as
   used, in the same step that writes the new binding. Any other copy of the same journal (another machine or path,
   or a second copy of the marker replayed) stays read-only, or, if it is made home anyway, mints a fresh GUID
   (rule 1.4).

## 1. Identity

1. **The server GUID** is a UUIDv7 (RFC 9562), minted once when nexus is installed. It is kept through swaps,
   upgrades and a handed-over move. A genuinely new installation mints a new one. Other installations are other
   servers, never replicas.
2. **The session id** is the home store's `uint64` counter, as today, and it is never reused: `next` only grows, it
   is written in every snapshot, kept through compaction and carried by a live swap, and sessions are never deleted.
   At open, the store checks that `next` is above every id it holds and not below the binding's high-water mark. A
   failed check **refuses to open**, with the reason. It never repairs. An id is used anywhere (an envelope, `/info`,
   a log line, a driver) only after its mint is durably committed.
3. **A session's global identity is `<server GUID>.<session id>`**, for example
   `0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4.84`. Glenn: "now we are globally unique see". There is no per-session UUID.
   Inside one nexus the id alone is enough. Leaving it, the full form always goes.
4. **The one case the composite cannot cover alone** is a store restored from a backup after the home server is
   lost. Its `next` is behind the lost store's, so ids would be issued again under the same GUID. `take-home` without
   the retired marker therefore mints a **new server GUID** and appends `(old GUID, next)` to the store's
   `predecessors` list, one entry per such restore. Mail to `<old GUID>.<n>` with `n` below that entry's `next`
   reaches session `n`. Anything above it is refused as a session this nexus no longer has.
5. Glenn's rule, "A name and an id for everything that is globally unique, so we can work with others.", applied to
   sessions: a session's name is its `/name` slug, and its id is `<server GUID>.<session id>`.
6. `/info` shows the server GUID, the session's addresses and its global identity. So do `who` (section 5), the
   delivery status, a message's envelope, and the log line at every session start and archive.

## 2. Addresses inside one nexus

1. A live session's addresses, in order of precedence (the order they are shown, and the one a sender is named by):
   - `<ai>-<slug>`, while it has a person's name from `/name` (e.g. `rowan-inky`);
   - `<ai>.<id>` (e.g. `rowan.84`), the dot matching Glenn's own `<server instance>.<session id>`;
   - `<server GUID>.<id>`, its global identity, which also resolves inside.
   Bare `<ai>` reaches the continuing session (3.2). The harness's name and the name taken from the first prompt give
   no address. `<ai>-<slug>` and `<ai>.<id>` are **short addresses**: they name live sessions. The identity names a
   session forever.
2. The slug is ASCII only. In the `/name` text, ASCII letters are lowercased, and each run of anything outside
   `[a-z0-9._]` becomes one `-`. Any non-ASCII character counts as outside, so `墨 inky` gives `inky`, and a name
   entirely in Unicode gives no slug and no name address. Leading and trailing `-` and `.` are trimmed, the address is
   cut to 128 characters, and then trimmed again. **Every check below runs on that final address.**
3. Addresses are compared case-insensitively and are never parsed at a hyphen. The server's **address table** is the
   authority. It holds every nexus AI's name, every name in the union of all bus rosters (AIs outside nexus), and every
   live session's short addresses, each mapping to exactly one target. For each short address it also keeps the most
   recent archived holder, for the refusal in 2.8.
4. **Uniqueness by construction.** nexus refuses, case-insensitively, an AI name ending in `.<digits>` or shaped like a
   GUID, and a slug ending in `.<digits>` (`isName` in v2). An id is digits only, so `<ai>.<id>` splits uniquely at its
   last dot, and it never equals a nexus AI's name, another id address, or a name address. `Claude-2` the AI and
   `Claude.2` the session no longer clash. What can still clash: a slug against an AI name or another live session's
   name address (2.5), and an outside roster name, which nexus cannot refuse (2.6).
5. `/name` is refused, in one plain notice in the person's tab, when its final address is already in the table.
   Rowan's session cannot be named `code`: "`rowan-code` is already an AI's name (Rowan outside nexus); pick another
   name."
6. A name added later wins. If an AI is added, or a roster gains a name, equal to a live session's short address, that
   address is withdrawn from the session, and the session and its AI are told in one notice. Its identity always stays.
7. **Load** (Command-L) brings a session back with its own id and identity. It gets its name address back unless the
   address table holds that address (an AI, a roster name, or a live session). If its AI has no live session, the
   loaded session becomes continuing and takes the held mail (4.1). Otherwise Load never takes continuing.
8. **Resolving a send.** `to` (with any `nexus/` prefix removed) resolves through the table to one live session, a
   nexus AI's continuing session, or an outside AI. A live holder always wins. A **short** address held only by an
   archived session is refused, naming its most recent archived holder, the archive time and the continuing session's
   address. An **identity** of this nexus forwards under 4.4. Also refused, each with its reason:
   - a name that matches nothing (the reply lists the nearest candidates);
   - an identity of another nexus (`<B>.<n>`), until the coordination spec (6, "The boundary");
   - a `reply_to` whose original has no `from` identity (mail from before v2, or from an outside AI without one).
   The `to` pattern is unchanged: an identity (36 + 1 + up to 20 characters) fits in it.

## 3. Every session on the bus

1. There is no listener seat. A9 replaces `nova-bus hook` and the `--bus-listener` grant, and each session is woken
   by its own driver. Each live session has an inbox. A message goes into the inbox it resolves to, and the server
   starts that session's driver if none runs. A stray message waking an idle named session is intended: that is the
   point. The message waits in the inbox, without a wake, while the AI is signed out or out of credits, or while its
   session's instance is on a machine that is not connected. The sender's delivery status says why ("not yet: <the
   cause>"), and says so too if the driver cannot start.
2. **The continuing session** is the lowest id among live sessions on the AI's **default instance** (the first
   instance its AI lists; with none, the server's own), or, if there are none there, among live sessions on any
   instance. It is chosen when an AI with no live session gets one (by Command-N or by Load), or when the continuing
   session is archived, and it stays until it is archived. This changes today's rule, which recomputes "lowest open
   id" at every look and has no other-instance fallback. Mail to bare `<ai>` goes to the continuing session as it
   stands when the mail is accepted. With no live session, it is held for the AI and the sender is told "held, no
   session". A message never opens a session.
3. An envelope carries the sender's server GUID, AI and session id, and shows its addresses by precedence, with the id
   beside the name: "message from rowan-inky (rowan.84)". A `reply_to` resolves through the original's `from` identity,
   never through the name it showed, so a renamed sender still gets the reply and an archived one is handled by 4.4.
   The bus peer filter and roster checks use the sender's AI, so sibling sessions are known peers.
4. Sessions of one AI talk to each other (`rowan-nexus` to `rowan-inky`, or to bare `rowan` from a session that is not
   continuing). Glenn's "including your own" is read as "your own AI's other sessions". An immediate send that
   resolves to the sending session itself is refused when it is accepted. Mail later moved to its own sender (4.1) is
   delivered marked "your own message, moved".
5. **Delivery: never silently lost, and at most one turn per message.**
   - **Take.** One store commit, before anything reaches the vendor, binds the message to its **originating session**
     (the identity it is offered in), a nexus turn number, and a fresh **attempt id**. The prompt carries the message's
     stable id, so every later lookup matches by id, never by text.
   - **Accept.** When the harness accepts the turn, the driver reports the vendor's turn id, and the server records
     it. A recorded turn is final. If the turn is cut, it stays visible in the transcript as interrupted, and the
     message is never offered again.
   - **Unconfirmed attempts.** An attempt with no recorded turn is **pending**. A local process ending is no fence:
     it may have handed the request to the vendor's service, and the vendor can still accept it late. Only the
     authority that creates the turn, the vendor, can rule that out. So each driver declares whether it has
     **authoritative acceptance**. It has it only if its vendor gives an idempotency key keyed by our stable message
     id, or a lookup that is authoritative after a fence at the vendor (for example a vendor session that serializes
     turns, so that a confirmed later turn proves that no earlier pending turn will be accepted).
   - **With the capability:** an authoritative lookup that finds the message id records that turn, and an
     authoritative negative fails the attempt, so the message may be offered again or forwarded. A lookup that cannot
     be made, or is not yet authoritative, decides nothing, and the attempt stays pending.
   - **Without it:** there is never an automatic retry. The message becomes **unknown**: "unknown: may have been
     accepted by rowan.84". It is never offered again. The AI is told once, on its next prompt, with the message id and
     text, so that it can decide (for example, by sending it again itself), and the sender's delivery status says the
     same.
   - **Pending blocks moving.** While an attempt is pending, the message stays bound to its originating session and is
     never forwarded, moved (4.1), returned or deleted (4.5). The sender's delivery status says "awaiting confirmation
     from rowan.84". Archiving 84, or removing its AI, first settles every pending attempt in it as above. What a
     capable driver cannot settle yet stays bound to 84 (archived) until a later reconcile, after a restart or a Load.
   - So "at most one turn per message" is absolute, and "never lost" means **never silently lost**: a message is
     delivered, returned, or reported as unknown, to the AI and to the sender.
6. **Timers** belong to the AI: a `key` is shared by the AI's sessions, and `scheduled` lists each timer with the
   session that set it. When a timer is **set**, a name or id address resolves to that session's identity (a
   self-wake, to the setting session's identity). A bare `<ai>` is kept as is and resolves when the timer **fires**.
   At firing, an identity that has been archived forwards under 4.4. A self-wake is accepted from the timer, so 3.4
   does not refuse it. **Firing is one store transaction** (one home server, one store): it consumes the due
   occurrence and enqueues its envelope together. Each firing has a stable occurrence id (the timer's id and its due
   time), and enqueueing deduplicates on it, so a firing is never lost and never doubled.
7. **Outside AIs on nova-bus, until A9 replaces it.** For each live session, the home server reads a nova-bus stream
   `nexus/<ai>.<id>`, and `nexus/<ai>-<slug>` while the session is named, and routes what arrives to that session.
   nova-bus stream names are case-sensitive and the table is not, so nexus names every stream by the address
   lowercased, and an outside sender must use the lowercase form (the address a nexus envelope gives is already
   lowercase). After an archive or a rename, nexus keeps draining the old stream. Mail there is routed under section 4
   when it names the session's identity, and otherwise refused back to its sender, naming the session's current
   addresses. A session sends to outside AIs **from** `nexus/<ai>.<id>`, with the server GUID in the envelope.
   Per-session hooks for an AI's harness sessions **outside** nexus (`rowan-code`) are not this spec
   (`v2-outside-session-hooks`).

## 4. Mail when a session is archived

1. Archiving (Command-W, the only way a session closes) moves every message still in its inbox that was never taken,
   and every taken message whose attempt has failed after reconciling (3.5), to the AI's continuing session, **in the same store transaction as the archive**. If the archived
   session was continuing, the new one is chosen first. If none is left, the mail is held for the AI, and the session
   that becomes continuing next (3.2) takes it.
2. Moved messages join the inbox in acceptance-time order, merged with what is there.
3. Each moved message records `moved_to` (a session id) and `moved_at`. The sender's delivery status says "delivered
   to rowan (rowan.12), moved from rowan-inky (rowan.84), which was archived".
4. Mail sent later to an archived session's **identity** (a reply, a timer) goes the same way: to the continuing
   session, or held. Its short addresses are refused (2.8).
5. **Removing an AI.** After its pending attempts are reconciled (3.5), mail held for it and mail in its sessions'
   inboxes goes back to each sender with a notice. Attempts still pending keep the AI's record, as removed, until they
   are settled. Mail
   to an identity of one of its sessions is refused ("that AI was removed"). Sessions record their AI by a
   never-reused internal id, not by its name, so a new AI that reuses the name gets none of the old AI's mail or
   sessions.

## 5. What `who` and `/info` show

`who`'s header gives the server GUID (and `read-only` on a copy). Each AI's line follows as today, then one
tab-separated line per live session, starting with the marker field `session`: its AI, its addresses by precedence
(comma-separated), identity, slug (never the raw `/name` text), state (working, idle, down), and `continuing` or `-`.
`who` with `name` set to a session address shows that session in full. `/info` shows the server GUID, the session's
addresses and its identity.

## 6. Worked example: Alice's nexus and Bob's nexus

Another person will likely run their own nexus, and the two are expected to coordinate: their AIs message each other,
review each other's work, and hand work across. The identity rules here make that possible without either server
holding the other's state. Alice's nexus has server GUID `A` (say `0193a6f2-…-61f0c8e2b7a4`), and Bob's has `B`.

1. In Alice's nexus, the AI `rowan` has session 84, named "inky". Inside Alice's nexus it is `rowan-inky`, `rowan.84`
   and `A.84`. Alice's `who` shows `session	rowan	rowan-inky,rowan.84	A.84	inky	idle	-`, and `/info` in it
   shows server `A` and session `A.84`.
2. `rowan-inky` sends to Bob's AI `max`. The envelope on the wire says it is from `A.84` (AI `rowan`, shown as
   `rowan-inky`), to AI `max`. Bob's server resolves `max` to max's continuing session, say 12. Max's transcript shows
   "message from rowan-inky (A.84)". Bob's `who` gives `B` in its header and lists max's session as `max.12`, `B.12`.
3. Max replies with `reply_to`. The reply goes to `A.84` exactly, from `B.12`. Alice's server resolves it through the
   identity: to session 84 even if Alice has renamed it, or, if it has been archived, to rowan's continuing session on
   Alice's server (4.4), with the delivery status saying so.
4. Neither server ever holds the other's sessions, ids or inboxes. Each is the single authority for its own.

**The boundary.** This spec gives identity and addressing only. How two home servers connect, authenticate each other
and consent to talk, how a send names the other nexus (a `to_server`), and what one nexus may ask of another all
belong to a later spec. That spec is the v2 roadmap row "Organizations" (`v2-coordination`, not started), and until it
lands, sends to another nexus's identity are refused (2.8).

## 7. Data model and store format

`schema/Nexus.schema`, appended fields only (formats.md rule 1):

| record | field | meaning |
|---|---|---|
| A2's install record | `server_guid *bytes`, `predecessors [](guid, next)` | 1.1, 1.4 |
| the journal | a `retired` record: `next`, destination machine id and store path, a one-time handover id, its time | 0.3 |
| A2's install record | `used_handovers []` | 0.3 |
| the home binding (a file beside, not in, the store) | GUID, machine id, store path, high-water `next` | 0.2, 1.2 |
| `Snapshot` | `next_session` (exists) | 1.2 |
| A8's session record | `ai_uid` (the AI's never-reused internal id) | 4.5 |
| A9's message record | `from_server`, `from_ai`, `from_session`, `from_address`, `to_address`, `to_session`, `origin_session`, `attempt`, `turn`, `vendor_turn`, `pending`, `moved_to`, `moved_at` | 3, 4 |
| A6's timer record | `set_by_session`, `to` (an identity, or a bare `<ai>`), `last_occurrence` | 3.6 |
| A9's message record | `occurrence` (a timer firing's id; enqueue deduplicates on it) | 3.6 |
| `SessionChange` (wire) | none | `who` and `/info` are the server's text |

**Store format.** The server GUID is in **v2's first store format** (A2's), before any v2 build can be last good, so
every build core can roll back to reads it (nexus-2.md, open question 3). The format's oldest-reader marker is written
in the same journal step that mints the server GUID. Leaving 1.0 is one-way: migration converts the 1.0 store once
and leaves it untouched, and going back to 1.0 means running on that old copy and losing everything since.

## 8. Migration

1. The first v2 start on the home server's 1.0 store mints the server GUID and writes the binding, in one journal
   step with the oldest-reader marker, before it serves anything. If it stops before that commits, the next start
   mints again; nothing had seen the GUID.
2. Session ids are kept (84 stays 84), and every AI gets its internal id.
3. An existing AI name that v2 would refuse (it ends in `.<digits>`, or is shaped like a GUID) stops the migration,
   with a notice naming the AI and the rule. The person renames it in 1.0, then upgrades.
4. A fleet server's own 1.0 store is retired **read-only**, as history, and that server becomes a client of the home
   server. There is one home server, and stores are never merged, because their ids would clash.

## 9. The model

`models/SessionAddresses.tla`, bound by `tests/model/session_addresses_walk.cpp`. The walk drives the hub and the bus
store, not just pure functions, which closes the gap #969's reader found.

- Constants: `AIs` (with internal ids), `Names`, `Msgs`, `Roster`, `Timers`, `MaxId`, `Guids`, `Stores` (two). The
  address grammar: `<ai>` (continuing), `<ai> \o "-" \o slug` (named), `<ai> \o "." \o id`, and
  `guid \o "." \o id` (identity). `AddAI` never takes a name ending in `.<digits>`, and `Name` never takes a slug
  ending in it.
- State, per store: `guid`, `writable`, `binding`, `next`, `predecessors`, `retired` (with destination and handover
  id), `usedHandovers`; `live` and `archived` sessions (`ai`, `id`, `name`); `cont[ai]`; `inbox[s]`; `held[ai]`;
  per message `origin`, `attempts` (each pending, failed or turned), `vendorTurn`; `timers` with occurrences;
  `lastHolder`; `capable[ai]` (authoritative acceptance). Across stores: `vendor[s]` (per harness session, the
  message ids the vendor has accepted, made **visible** to a lookup only after a delay), `inFlight[s]` (requests
  handed to the vendor and not yet accepted or fenced, which outlive the local process),
  and `everMinted` (pairs of GUID and id). Three stores: the home store and two competing destination copies.
- Actions: `Open`, `Name`, `AddAI`, `RemoveAI`, `RosterAdd`, `Send`, `Reply`, `SetTimer`, `Fire`, `Take`,
  `Offer` (two independent offers of one message may race), `EndProcess` (the local harness process exits),
  `VendorAccept` (at the vendor, which can fire after `EndProcess`), `VendorFence` (for a capable driver: the vendor's
  idempotency key or a serialized later turn), `MakeVisible`, `RecordTurn`, `Reconcile`, `MarkUnknown`, `TellAI`, `Archive`, `Load`, `Compact`, `Swap`,
  `Retire`, `Copy` (to either destination copy), `ReplayMarker`, `OpenStore` (binding check), `TakeHome`, and `Crash`
  before and after each commit (including between consuming a timer and enqueueing, in both orders, which the single
  transaction makes impossible).
- Invariants:
  - `AddressUnique`: each address maps to at most one target.
  - `OneWritable`: at most one writable store per GUID.
  - `IdOnce`: no pair of GUID and id is minted twice, in one store or across both.
  - `NeverSilentlyLost`: every accepted message is in exactly one inbox or `held`, is bound to its origin with a
    pending attempt, has a recorded turn, was returned to its sender with a notice, or is **unknown** and both the AI
    and the sender were told. Every timer occurrence is either still
    due in `timers` or has its envelope accepted, never neither.
  - `OneTurn`: across every harness session, the vendor accepts each message id in at most one turn, including a
    late accept after `EndProcess`, and through archive, restart and Load.
  - `FencedRetry`: a new attempt starts only for a capable driver, after `VendorFence` and a visible authoritative
    lookup that missed the message. An incapable driver's message is never offered twice.
  - `PendingStays`: a message with a pending attempt is never moved, forwarded, returned or deleted.
  - `OneHandover`: a retired marker's GUID is kept by at most one store, its named destination.
  - `NoSelfSend`: no immediate send was accepted with its sender as its target.
  - `ContinuingUnique`: an AI with a live session has exactly one continuing session.
  - `ReplyByIdentity`: a reply's target is the original's `from` identity, or where 4.4 forwarded it.
  - `TimerTarget`: a timer set to a name or id address fires to that identity, or to where 4.4 forwarded it.
  - `ReadOnlyInert`: a read-only store never changes `next`, an inbox, `held` or `timers`.
  - `UsedOnlyCommitted`: no id appears in an envelope or in `harness` before its mint commits.
- Liveness (with `Take`, `VendorAccept` and `Reconcile` fair on every live session whose AI can run, and `Fire` fair):
  an inbox message is eventually taken, an attempt whose harness session is reachable is eventually settled, and a
  timer eventually fires.
- Reversed witnesses: an `Archive` that drops the inbox breaks `NeverSilentlyLost`; a `Name` without the check breaks
  `AddressUnique`; the id form `<ai>-<id>` with `AddAI("c-2")` breaks `AddressUnique`; a `TakeHome` that keeps the
  GUID without the retired marker breaks `IdOnce`; an `OpenStore` that trusts the store's own path breaks `OneWritable`;
  a timer that resolves its name address at firing breaks `TimerTarget` after a rename; a reply resolved by name breaks
  `ReplyByIdentity`; a `Take` that skips `Reconcile` breaks `OneTurn` after a crash; an `Archive` that moves a pending
  attempt breaks `OneTurn` (the stated case: accepted in 84, the driver dies, 84 is archived, the message runs again
  in 12); a retry after `EndProcess` alone, without `VendorFence`, breaks `OneTurn` (a late `VendorAccept`); an
  incapable driver that retries breaks `OneTurn`; a
  `TakeHome` on a copy that is not the marker's destination, or a replayed marker, breaks `OneHandover`; firing that
  consumes the timer in one step and enqueues in another breaks `NeverSilentlyLost` at a crash between them.
- Tests on a real store, counting vendor turns across both sessions: a crash before the accept and a crash after it,
  each through archive, restart and Load; a fixture vendor that accepts **after** the local process has exited, run
  once with a capable driver (settled by the fence, one turn) and once with an incapable one (unknown, told once,
  never re-offered), with the two outcomes told apart; a crash between a timer's two writes, in both orders (each must be
  impossible); two destination copies racing `take-home`.

## 10. Open questions, each with a recommendation

1. **Closed: `<Product>-2` AI names against id addresses.** A defect of the first draft's `<ai>-<id>`. The `<ai>.<id>`
   form and rule 2.4 make the clash impossible.
2. **Which vendors give authoritative acceptance** (3.5). Each v2 driver states its capability, and its tests prove
   it against the late-accept fixture. Recommendation: assume none until shown; an incapable driver is still
   shipped, and its rare crash case is reported as unknown.
4. **A capable driver's pending attempt that can never be settled** (its vendor session is lost for good).
   Recommendation: after the vendor confirms the session is gone, treat it as unknown (3.5) and tell the AI and the
   sender. nexus never retries it by itself.
3. **The id in the tab's session column**: not shown, to stay minimal. `/info` and `who` have it.
