# nexus 2: a server GUID, a global session id, and every session on the bus

Status: **specification, no code.** Written 2026-12-05 on `v2` by Rowan, who was given the call ("it's your call"),
and revised after a cold reader's review and Glenn's rulings the same day. It belongs to the application layer's A2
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

## What there is today (main at 9888094a)

- A session's id is `SessionId = std::uint64_t` (`src/sync/sessions.h:46`), minted by the server from 1 and never
  reused: "session 84". The snapshot keeps the next id (`Snapshot.next_session`). Nothing names the server, so 84 is
  unique in one store only.
- An AI has several sessions: Command-N, Command-W (archive), `/name`, and Command-L, which is on the roadmap. Mail to
  the AI goes to its **continuing session**, the lowest open id on its default instance (AGENTS.md).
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
seat to fight over. Rowan's sessions can talk to each other, and other AIs can talk to any of them. Mail is never lost:
if a session closes with mail waiting, the mail moves to the continuing session, and the sender is told where it went.

## 0. One home server, client/server

1. Sessions, the address table, inboxes, timers and the bus's messages live in **one home server's application
   store**. The home server is the single authority for sessions, ids, addresses, inboxes and delivery.
2. Windows and the fleet's other servers are clients of it. A session whose driver runs on another machine is still
   numbered, addressed and held by the home server. Nothing in this spec is peer-to-peer or replicated.
3. A backup restored elsewhere is **read-only** while the home server runs. It keeps the server GUID, is marked
   read-only, and never mints, delivers or moves mail. It becomes the home server only by the person's act, once the
   old one is retired (rule 1.4).

## 1. Identity

1. **The server GUID** is a UUIDv7 (RFC 9562), minted once when nexus is installed and kept forever: through swaps,
   upgrades and restores. A genuinely new installation mints a new one. Other installations are other servers, never
   replicas.
2. **The session id** is the home store's `uint64` counter, as today. It is never reused: the next id only grows. It
   is written in every snapshot, kept through compaction, carried by a live swap, and checked when the store opens
   (`next >= highest id held + 1`). A read-only copy never mints. Sessions are never deleted (an archived session is
   kept whole), so no id is ever freed.
3. **A session's global identity is `<server GUID>.<session id>`**, for example
   `0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4.84`. Glenn: "now we are globally unique see". There is no per-session UUID.
   Inside one nexus the session id alone is enough. Leaving it, the full form always goes.
4. **The one case the composite cannot cover alone** is a restore from a backup after the home server is lost. The
   backup's counter is behind the lost store's, so ids issued after the backup would be issued again under the same
   GUID, and another nexus may still hold those ids. The rule: a restored store keeps the server GUID only when it is
   the retired server's own store, handed over with its journal intact (a move or a swap). A restore from a backup
   becomes home under a **new server GUID**, and records the old one as its `predecessor` together with the backup's
   `next_session`. Mail addressed to `<old GUID>.<n>` with `n` below that number reaches session `n`. Above it, the
   mail is refused as a session this nexus no longer has.
5. `/info` shows the server GUID and the session's id and global identity. So do `who` (section 5), the delivery
   status, a message's envelope, and the log line at every session start and close.

## 2. Addresses inside one nexus

1. A live session's addresses, in order of precedence (the order they are shown, and the one a sender is named by):
   - `<ai>-<slug>`, while it has a person's name from `/name` (e.g. `rowan-inky`);
   - `<ai>.<id>` (e.g. `rowan.84`), the dot matching Glenn's own `<server instance>.<session id>`;
   - `<server GUID>.<id>`, its global identity, which also resolves inside.
   Bare `<ai>` reaches the continuing session (3.2). The harness's name and the name taken from the first prompt give
   no address.
2. The slug is ASCII only. The `/name` text has its ASCII letters lowercased, and each run of anything outside
   `[a-z0-9._]` becomes one `-`. Any non-ASCII character counts as outside, so `墨 inky` gives `inky`, and a name in
   Unicode alone gives no slug and no name address. Leading and trailing `-` and `.` are trimmed, the address is cut
   to 128 characters, and the trim is done again after the cut. A slug that is all digits, that ends in `.<digits>`, or that is shaped like a GUID or
   a global identity is refused.
3. Addresses are compared case-insensitively and never parsed at a hyphen. The server's **address table** is the
   authority. It holds every nexus AI's name, every name in **the union of all bus rosters** (AIs outside nexus), and
   every live session's addresses, each mapping to exactly one target. An AI name shaped like a GUID or a global
   identity is refused (`isName` in v2).
4. Uniqueness by construction. nexus refuses an AI name of the form `<anything>.<digits>` (`isName` in v2), and
   refuses a slug that is all digits or ends in `.<digits>`. An id is digits only, so `<ai>.<id>` splits uniquely at
   its last dot. It therefore never equals a nexus AI's name, another session's id address, or any name address
   (`<ai>-<slug>` never ends in `.<digits>`). The `<Product>-2` names nexus gives a second AI of a product
   (`Claude-2`) no longer collide with session 2 of `Claude` (`Claude.2`). The only clashes left are a slug against an
   AI name or another live session's name address (rule 2.5), and a name in an outside roster, which nexus cannot
   refuse (rule 2.6). There is nothing to re-mint.
5. `/name` is refused, in one plain notice in the person's tab, when its address is already in the table. Rowan's
   session cannot be named `code`: "`rowan-code` is already an AI's name (Rowan outside nexus); pick another name."
6. A name added later wins. If an AI is added, or a roster gains a name, equal to a live session's address (name or
   id), that address is withdrawn from the session, and the session and its AI are told in one notice. Its other
   addresses stay, and its global identity always stays.
7. **Load** (Command-L) brings a session back with its own id and global identity. It gets its name address back
   unless a live session holds it, in which case the live holder keeps it. Load never makes a session continuing.
8. A send resolves `to` (with any `nexus/` prefix removed) through the table to one live session, a nexus AI's
   continuing session, or an outside AI. A live holder always wins. An address that only a closed session held is
   refused, naming the most recent closed holder, its close time, and the continuing session's address. A name that
   matches nothing is refused with the nearest candidates. The `to` pattern is unchanged: a global identity
   (36 + 1 + up to 20 characters) fits in it.

## 3. Every session on the bus

1. There is no listener seat. A9 replaces `nova-bus hook` and the `--bus-listener` grant; each session is woken by its
   own driver. Each live session has an inbox. A message goes into the inbox it resolves to, and the server starts
   that session's driver if none runs. A stray message waking an idle named session is intended: that is the point.
   The message waits in the inbox, without a wake, while the AI is signed out or out of credits. If the driver cannot
   start, the sender's delivery status says so, with the cause.
2. The **continuing session** is the lowest id among live sessions on the AI's default instance, or if there are none
   there, among live sessions on any instance. It is chosen when the AI's first session opens or when the continuing
   session closes, and it stays until it closes. Load never takes it. Mail to bare `<ai>` goes to the continuing
   session chosen when the mail is accepted.
3. An envelope carries the sender's server GUID, AI and session id, and shows its addresses by precedence, with the id
   beside the name: "message from rowan-inky (rowan.84)". A reply (`reply_to`) resolves through the original's
   `from` identity (`<server GUID>.<id>`), never through the name it showed. A renamed sender still gets the reply,
   and a closed one is handled as in section 4. The bus peer filter and roster checks use the sender's AI, so sibling
   sessions are known peers.
4. Sessions of one AI talk to each other (`rowan-nexus` to `rowan-inky`, or to bare `rowan` from a session that is
   not continuing). Glenn's "including your own" is read as "your own AI's other sessions". An immediate send that
   resolves to the sending session itself is refused when it is accepted. Mail later moved (section 4) to its own
   sender is delivered marked "your own message, moved".
5. Delivery is at most once. "Taken" is a store commit made before the prompt reaches the vendor. A message taken is
   never offered again, even if the turn is cut.
6. **Timers** belong to the AI, not to a session: a `key` is shared by the AI's sessions, and `scheduled` lists each
   timer with the session that set it. A timer keeps its `to` as given (a self-wake keeps the identity of the session
   that set it) and resolves it **when it fires**. A target closed by then is handled as in section 4. A self-wake is
   accepted from the timer, so 3.4 does not refuse it.
7. **Outside AIs on nova-bus, until A9 replaces it.** The home server keeps a nova-bus inbox `nexus/<ai>.<id>`, and
   `nexus/<ai>-<slug>` while the session is named, for each live session. What arrives there goes to that session.
   Mail out goes under the bare `nexus/<ai>`, with the server GUID and session id in the envelope. Per-session hooks
   for an AI's harness sessions **outside** nexus (`rowan-code`) are their own roadmap row (`n2-outside-session-hooks`),
   not this spec.

## 4. Mail when a session closes

1. Closing or archiving a session moves every message still in its inbox (accepted, not taken) to the AI's continuing
   session, **in the same store transaction as the close**. If the closing session was the continuing one, the new
   continuing session is chosen first. If none is left, the mail is held for the AI, and the next session to open
   takes it.
2. Moved messages join the inbox in acceptance-time order, merged with what is there.
3. Each moved message records `moved_to` (a session id) and `moved_at`. The sender's delivery status says "delivered
   to rowan (rowan.12), moved from rowan-inky (rowan.84), which closed".
4. Mail sent later to a closed session's identity, a reply included, goes the same way: to the continuing session, or
   held. A short address of a closed session is still refused (2.8), because a short address names a live session,
   while an identity names a session forever.

## 5. What `who` and `/info` show

`who`'s header line gives the server GUID (and `read-only` on a read-only copy). Each AI's line follows as today, then
one tab-separated line per live session, starting with the marker field `session`: its AI, its addresses by
precedence (comma-separated), its global identity, name, state (working, idle, down), and `continuing` or `-`. `who`
with `name` set to a session address shows that session in full. `/info` shows the server GUID, the session's
addresses, and its global identity.

## 6. Worked example: Alice's nexus and Bob's nexus

Another person will likely run their own nexus, and the two are expected to coordinate: their AIs message each other,
review each other's work, and hand work across. The identity rules here make that possible without either server
holding the other's state. Alice's nexus has server GUID `A` (say `0193a6f2-…-61f0c8e2b7a4`), and Bob's has `B`.

1. In Alice's nexus, the AI `rowan` has session 84, named "inky". Inside Alice's nexus it is `rowan-inky`, `rowan.84`,
   and `A.84`. Alice's `who` shows `session	rowan	rowan-inky,rowan.84	A.84	inky	idle	-`, and `/info` in it
   shows server `A` and session `A.84`.
2. `rowan-inky` sends to Bob's AI `max`. The envelope on the wire says from `A.84` (AI `rowan`, shown as `rowan-inky`)
   to AI `max` at `B`. Bob's server resolves `max` to max's continuing session, say 12, and delivers it there. Max's
   transcript shows "message from rowan-inky (A.84)". Bob's `who` lists `B` in its header and max's sessions as
   `max.12` and `B.12`.
3. Max replies with `reply_to`. The reply is addressed to `A.84` exactly, from `B.12`. Alice's server resolves it
   through the identity: to session 84 even if Alice has since renamed it, or, if it has closed, to rowan's continuing
   session on Alice's server (section 4), with the delivery status saying so.
4. Neither server ever holds the other's sessions, ids or inboxes. Each stays the single authority for its own
   (client/server, no replication).

**The boundary.** This spec gives identity and addressing only. How two home servers connect, authenticate each other,
consent to talk, and what one nexus may ask of another is a later spec: the v2 roadmap row "Coordination between nexus
installations" (`n2-coordination`, not started).

## 7. Data model and store format

`schema/Nexus.schema`, with appended fields only (formats.md rule 1):

| record | field | meaning |
|---|---|---|
| A2's install record | `server_guid *bytes`, `read_only bool`, `predecessor *bytes`, `predecessor_next uint64` | 1.1, 1.4, 0.3 |
| `Snapshot` | `next_session` (exists) | rule 1.2, checked at open |
| A9's message record | `from_server`, `from_ai`, `from_session`, `from_address`, `to_server`, `to_address`, `to_session`, `moved_to`, `moved_at`, `taken_at` | sections 3 and 4 |
| A6's timer record | `set_by_session`, `to_address` (unresolved) | 3.6 |
| `SessionChange` (wire) | none | `who` and `/info` are the server's text; the window shows the id it already has |

**Store format.** The server GUID is in **v2's first store format** (A2's), before any v2 build can be last good, so
every build that core can roll back to reads it (nexus-2.md, open question 3). The format's oldest-reader marker is
written in the same journal step that mints the server GUID. Leaving 1.0 is one-way. Migration converts the 1.0 store
once and leaves it untouched, and going back to 1.0 means running on that old copy and losing everything since.

## 8. Migration

1. The first v2 start on a 1.0 store mints the server GUID, in one journal step with the oldest-reader marker, before
   it serves anything. If it stops before that step commits, the next start mints again; nothing had seen the GUID.
2. Session ids are kept as they are (84 stays 84), so every global identity is `<new server GUID>.<old id>`, and
   nothing is renumbered.
3. A 1.0 server other than the home server, with its own store, is its own installation: it gets its own server GUID.
   Stores are never merged, because their ids would clash.

## 9. The model

`models/SessionAddresses.tla`, one store, bound by `tests/model/session_addresses_walk.cpp`. The walk drives the hub
and the bus store, not just pure functions, which closes the gap #969's reader found.

- Constants: `AIs`, `Names`, `Msgs`, `Roster`, `Timers`, `MaxId`. The address grammar: `<ai>` (continuing),
  `<ai> \o "-" \o slug` (named), `<ai> \o "." \o id` (always), and `server \o "." \o id` (identity). `AddAI`
  never takes a name ending in `.<digits>`, and `Name` never takes an all-digit slug or one ending in `.<digits>`;
  the reversed witness `WDashId` (id form `<ai>-<id>`, with `AddAI("c-2")`) breaks `AddressUnique`.
- State: `next`; `live` and `closed` sessions (`ai`, `id`, `name`, `loaded`); `cont[ai]`; `inbox[s]`; `held[ai]`;
  `taken[m]`; `accepted`; `timers` (`to`, `setBy`); `server` (GUID, `readOnly`, `predecessor`).
- Actions: `Open`, `Name`, `AddAI`, `RosterAdd`, `Send(m, addr)`, `Reply(m, orig)`, `SetTimer`, `Fire`, `Take`,
  `Close`, `Archive`, `Load`, `Compact`, `Swap`, `RestoreHandedOver`, `RestoreBackup`, and `Crash` before and after a
  commit.
- Invariants:
  - `AddressUnique`: each address maps to at most one target.
  - `IdNeverReused`: under one server GUID, no id names two sessions, through `Compact`, `Swap` and both restores.
  - `NoHeldMailLost`: every accepted message is in exactly one inbox or `held`, or taken; every unfired timer is still
    in `timers`.
  - `AtMostOnce`: `Cardinality(taken[m]) <= 1`.
  - `NoSelfSend`: no immediate send was accepted with its sender as its target.
  - `ContinuingUnique`: an AI with a live session has exactly one continuing session.
  - `LoadNeverContinues`: a loaded session is continuing only when it is the AI's only live session.
  - `ReplyByIdentity`: a reply's target is the original's `from`, or the continuing session it moved to.
  - `ReadOnlyInert`: a read-only copy never changes `next`, an inbox or `held`.
- Liveness (with `Take` fair on every live session whose AI can run, and `Fire` fair): an inbox message is eventually
  taken, and a timer eventually fires.
- Reversed witnesses: a `Close` that drops the inbox breaks `NoHeldMailLost`; `Name` without the check breaks
  `AddressUnique`; a `RestoreBackup` that keeps the GUID breaks `IdNeverReused`; resolving a timer when it is set
  breaks `NoHeldMailLost`; a reply resolved by name breaks `ReplyByIdentity`.

## 10. Open questions, each with a recommendation

1. **Closed: `<Product>-2` AI names against session id addresses.** A defect in the first draft, which used
   `<ai>-<id>`, so the AI `Claude-2` and session 2 of `Claude` clashed. The id form is now `<ai>.<id>`, and the
   rules in 2.4 make that clash impossible by construction.
2. **A short address of a closed session** is refused (4.4), not forwarded. Recommendation: keep refusing, and review
   after a week of use.
3. **The id in the tab's session column**: not shown, to stay minimal. `/info` and `who` have it.
