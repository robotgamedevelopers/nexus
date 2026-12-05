# nexus 2: a GUID per session, and every session on the bus

Status: **specification, no code.** Written 2026-12-05 on `v2` by Rowan, who was given the call ("it's your call").
It belongs to the application layer's A8 (drivers and sessions) and A9 (bus) in [nexus-2-layers.md](nexus-2-layers.md),
and is secured by the same bar: a TLA+ model bound by a trace walk, reversed witnesses, tests on a real store.

## Glenn's words (2026-12-05, in order)

- "I'd also like an extension to be made such that there can be multiple Rowans. each session here can talk with each
  other session, including your own, and other AIs."
- "rowan-nexus, rowan-inky would be cool, if you can create a unique name from the session name, or use the session id"
- "it's your call. the real unique thing is the session id. do we have that yet? I'd like there to be a unique session
  id guid (in nexus) per-session, unique across ALL sessions and all AIs historically."
- "Lets make this v2, but do the spec now."
- "It was a friction point btw. inside Claude when only one of your sessions could hook into the bus at a time."

## What there is today (main at 9888094a)

- A session's id is `SessionId = std::uint64_t` (`src/sync/sessions.h:46`), minted by the server from 1: "session 84".
  It is unique in one server's store only. Another host, a reinstall or a fresh store mints 84 again. Nothing in
  `schema/Nexus.schema` or `src/store` holds a UUID.
- An AI has several sessions (Command-N, Command-W archives, `/name` names, Command-L to bring an archived one back is
  on the roadmap). Mail to the AI goes to its **continuing session**: its first open session on its default instance,
  the one with the lowest id (AGENTS.md, "Several sessions may be with one AI at once").
- The bus addresses an AI by its name only: `nexus_bus_send`'s `to` is `^(?:nexus\/)?[A-Za-z0-9][A-Za-z0-9._-]{0,127}$`
  (`drivers/rpc/nexus_rpc/bus_tool.py`). AI names already hold hyphens: `rowan-code` is Rowan outside nexus.
- The listener is one per AI. The Claude driver's `--bus-listener` grant runs `nova-bus hook --as <ai>` and refuses a
  second session with "This AI already has a listener." (`drivers/claude/src/bus-listener.ts`). That is the friction
  Glenn names.
- Draft PR #969 makes this rule stricter (one listener, held by the continuing session), and it has two blocking bugs
  (a close retires the listener instead of moving it; there is no listener when the continuing session has no driver).
  This spec goes the other way, so #969 should be closed as superseded, not fixed.

## In plain words

Every session gets a GUID when it is made. The GUID belongs to that session for good, on every machine and through
every restore. The small number stays as the local handle you see in a tab.

Every session can be reached on the bus. `rowan` still means Rowan's continuing session, as it does today. A session
named `inky` is also `rowan-inky`. Every session also has a short address that never needs a name, such as
`rowan-3f9ac2d1`. Each session gets its own mail and wakes itself, so there is no single listener seat to fight over.
Rowan's sessions can talk to each other, and other AIs can talk to any of them.

Mail is never lost. If a session closes while it has unread mail, the mail moves to the continuing session, and the
sender's delivery status says where it went.

## 1. The session GUID

1. A session's GUID is a UUIDv7 (RFC 9562): 128 bits, a 48-bit Unix-millisecond time, then 74 random bits. It is
   minted when the session is made, in the same store transaction as the session itself. Nothing outside the server
   sees a GUID before that transaction commits.
2. A GUID is never reused and never changes meaning. A session keeps its GUID through restarts, live swaps
   (handover), store compaction and snapshots, backup and restore, a move to another machine, an archive, and a load
   (Command-L). Two sessions never share a GUID, and a GUID never comes to mean a different session.
3. The store refuses a session whose GUID it already holds, whether it comes from minting, migration, restore or
   import, and says which session holds it. A clash of 74 random bits is not expected. The check makes it impossible
   rather than just unlikely.
4. The `uint64` stays the local short handle: the journal's `Record.session`, the window's tab, the actions. It is
   still unique only within its store. The GUID is the identity. The handle is how this store refers to it.
5. The text form is the canonical lowercase `8-4-4-4-12`. `/info` shows it, and so do `who` (section 5), the delivery
   status, and the log line for every session start and close.
6. The **short tag** is the last 8 hex digits of the canonical form, the low 32 bits of the random `rand_b`. (The
   first 8 digits are the timestamp, and `rand_a` starts after the version digit, so "the first 8 hex of the random
   part" is taken to mean these.) A tag is a handle for a live session only, not an identity: at minting, if the new
   tag equals a live session's tag for the same AI, the server mints again before committing.

## 2. Addresses

1. A live session has these addresses:
   - `<ai>`, only while it is the AI's continuing session (today's behaviour, unchanged);
   - `<ai>-<tag>`, always (e.g. `rowan-3f9ac2d1`);
   - `<ai>-<slug>`, while it has a person's name from `/name` (e.g. `rowan-nexus`, `rowan-inky`);
   - its full GUID, always. This one is an addition to the decisions: an address that never clashes and survives a
     rename, and the one that history and tools should store.
   The harness's name and the name taken from the first prompt give no address. They change without the person
   choosing them.
2. The slug: the `/name` text lowercased; each run of characters outside `[a-z0-9._]` becomes one `-`; leading and
   trailing `-` and `.` are trimmed; the result is cut so that the whole address fits in 128 characters. An empty slug
   gives no name address. A slug of exactly 8 hex digits is refused, because it would look like a tag.
3. Addresses are compared ASCII case-insensitively. They are never parsed by splitting at a hyphen. The server's
   **address table** is the only authority: an AI name (nexus AIs, and AIs outside nexus in the bus roster) or a live
   session's address maps to exactly one target.
4. `/name` is refused, with the reason in one plain notice in the person's tab, when its address would equal an AI
   name or any address of another live session. For example, rowan's session cannot be named `code`, because
   `rowan-code` is an AI: "`rowan-code` is already an AI's name (Rowan outside nexus); pick another name." The session
   keeps its old name.
5. A name added later wins over a session's name address. If an AI is added, or the outside roster gains a name, equal
   to a live session's name address, that address is withdrawn, and the session's tab and its AI are told in one
   notice. The tag and GUID addresses stay. (Adding an AI is the person's act, and the roster is outside nexus, so
   neither can be refused.)
6. A send resolves its `to` (with any `nexus/` prefix removed) through the table to exactly one live session, an
   outside AI, or the bare AI (held, section 4). Anything else is refused: a name that matches nothing lists the
   nearest candidates (that AI's live session addresses). The address of a closed or archived session is refused with
   its close time and the continuing session's address, so the sender decides where to send it. Mail already held is
   different, and moves under section 4.
7. A nexus AI's name is at most 64 characters in v2 (the limit `bus-listener.ts` already applies), so `<ai>-<tag>`
   always fits within the 128 that `to` allows. The `to` pattern itself does not change.

## 3. Every session on the bus

1. There is no listener seat. In v2 the bus is the application store (A9), and a session is woken by its own driver:
   `nova-bus hook` and the `--bus-listener` grant are dropped (nexus-2.md, "nova-tools and nova-sprint").
   Each live session has its own inbox. A message is put in the inbox of the session it resolves to, and the server
   starts that session's driver to take it if none is running. No other session ever has to hold a listener for it.
2. Mail to the bare `<ai>` goes to the continuing session's inbox, chosen when the message is accepted.
3. A message carries its sender's session: its GUID, and its most specific address at sending (the name address if it
   has one, else the tag address). The receiver sees "message from rowan-inky", and a reply goes back to that session.
   The bus peer filter and the roster check use the sender's **AI**, never its address, so a sibling is a known peer.
4. A session may send to its siblings (`rowan-nexus` to `rowan-inky`, or to bare `rowan` from a session that is not
   continuing). A send that resolves to the sending session itself is refused ("that is this session"). A timed send
   to oneself (`at`, `in`, `every`) is still a wake and stays allowed. It comes back to the session that set it while
   that session is live, as it does today.
5. Delivery stays at most once per message: a message is taken into at most one turn, in one session, once.

## 4. Mail when a session closes

1. Closing or archiving a session moves every message still in its inbox (accepted, not yet taken into a turn) to the
   AI's continuing session, in the same store transaction as the close. If the closing session was the continuing one,
   the new continuing session is chosen first, after the close.
2. If the AI has no live session left, the mail is held for the AI. The next session to open becomes the continuing
   session and takes it.
3. A message that was already taken into a turn counts as delivered, even if the close stopped that turn. It is never
   sent again (today's rule for a turn that is cut).
4. Each moved message records `moved_to` (the GUID of the session it went to) and `moved_at`. The sender's delivery
   status shows "delivered to rowan (rowan-3f9ac2d1), moved from rowan-inky, which closed".
5. Loading a session (Command-L) brings back its GUID, tag and GUID address, and its name address unless that now
   clashes (rule 2.5 applies, and the session is told). Mail moved away when it was archived stays where it went.

## 5. What `who` and `/info` show

`nexus_bus_status who`, after each AI's line, gives one tab-separated line per live session: its addresses
(most specific first), GUID, name, state (working, idle, down) and `continuing` on the continuing session.
`who` with `name` set to a session address gives that one session in full. `/info` in a session shows its GUID and
addresses.

## 6. Data model

`schema/Nexus.schema` gets only appended fields (formats.md rule 1):

| table | field | meaning |
|---|---|---|
| `SessionChange` (wire) | `guid *bytes` | 16 bytes; absent from a server before this |
| `SessionChange` (wire) | `addresses []string` | projected by the server for the window, most specific first; never stored |
| `SessionChange` (wire) | `continuing bool` | projected, never stored |
| `StoreSession` (snapshot) | `guid *bytes` | 16 bytes |
| `Change` (journal union) | `mint_guid *bytes` | a new arm, written once per session: when it is made, or at migration |
| A9's message record | `to_address`, `to_guid`, `from_guid`, `from_address`, `moved_to`, `moved_at` | as above |

The GUID is deliberately **not** in `SessionInfo`. `set_info` replaces the info as a whole, so a writer that left the
GUID out would wipe it.

Formats (docs/formats.md):

- **Wire: read through.** An older window skips `guid`, `addresses` and `continuing` (counted, rule 1) and shows
  sessions as before. A newer window linked to an older server reads them as absent and shows no GUID. No new state
  format number is needed (rule 5, read through).
- **Store: refused by an older reader** (rule 4: the store's oldest-reader byte goes up). A server without GUIDs that
  opened this store would compact its snapshot without them. The next upgrade would then mint new GUIDs for the same
  sessions, breaking rule 1.2. So an older server must refuse the store with one line that says to update nexus,
  rather than silently drop the GUIDs. The `formats` file of each installed build records this (docs/builds.md, "The
  formats rule").

## 7. Migration

1. When an upgraded server first loads a store, every session without a GUID gets one minted, and the mints are
   recorded as `mint_guid` changes in one journal step before the server serves anything. If it stops before that
   step commits, the next start mints again. No GUID was shown, so nothing was lost.
2. The timestamp in a migrated GUID is the time of migration, not when the session began. GUID order is therefore not
   creation order for old sessions, and nothing may rely on that order. The continuing session stays "lowest local
   id", never "oldest GUID".
3. A restored backup from before the upgrade migrates the same way, but gets new GUIDs: its sessions never had any.
   A backup taken after the upgrade restores with its GUIDs.

## 8. The model

`models/SessionAddresses.tla`, bound by `tests/model/session_addresses_walk.cpp` (which drives the hub and the bus
store, not pure functions alone, which #969's reader found to be a gap).

- Constants: `AIs`, `Names`, `Guids` (finite pool), `Msgs`, `Outside` (roster names).
- State: `live` and `closed` sessions (`ai`, `guid`, `handle`, `name`); `minted` (every GUID ever given); `inbox[s]`;
  `held[ai]`; `taken[m]` (the turns that took `m`); `accepted`.
- Actions: `Open` (mint), `Migrate`, `Name` (with the clash check), `AddAI`, `RosterAdd`, `Send(m, addr)`, `Take`
  (into a turn), `Close`, `Archive`, `Load`, `Crash` (before and after a commit).
- Invariants:
  - `AddressUnique`: every address resolves to at most one live session, and no session address equals an AI name.
  - `GuidNeverReused`: `minted` only grows, a new GUID is not in `minted`, and no two sessions, live or closed, share
    one.
  - `GuidStable`: a session's GUID never changes, through `Close`, `Load` and `Crash`.
  - `NoHeldMailLost`: every accepted message is in exactly one inbox or `held`, or has been taken.
  - `AtMostOnce`: `Cardinality(taken[m]) <= 1`.
  - `NoSelfSend`: no accepted immediate send has its sender as its target.
  - `ContinuingUnique`: an AI with a live session has exactly one continuing session.
- Liveness (with `Take` fair for every live session): a message in a live session's inbox is eventually taken.
- Reversed witnesses: a `Close` that drops the inbox breaks `NoHeldMailLost`; `Name` without the check breaks
  `AddressUnique`; minting from the local counter breaks `GuidNeverReused` across two stores; carrying the GUID in
  `set_info` with an older writer breaks `GuidStable`.

## 9. Open questions, each with a recommendation

1. **Two live copies of one store** (a restore onto a second machine while the first still runs) would have the same
   GUIDs live twice. Recommendation: v2 has one home server per store. A restore beside a live server goes in
   read-only until the first one is retired, and its `who` says so.
2. **Sessions outside nexus** (`rowan-code`, Claude Code sessions with their own hook). Glenn's friction was there.
   Recommendation: until A9 replaces nova-bus, nova-bus should take a hook per session under `<name>-<tag>`, with a
   GUID minted at hook time; after that, the same rules apply to them.
3. **A closed session's address**: refused (2.6), not forwarded. Forwarding would be friendlier to replies, but it
   would mean an address resolves to a session it does not name. Recommendation: keep refusing; review after a week
   of use.
4. **The bare `<ai>` from an outside AI while the AI has no live session**: held (4.2), as today. Recommendation:
   keep it.
5. **Showing the tag in the tab's session column**: not shown, to stay minimal. `/info` and `who` have it.
