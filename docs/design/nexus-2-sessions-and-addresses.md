# nexus 2: a GUID per session, and every session on the bus

Status: **specification, no code.** Written 2026-12-05 on `v2` by Rowan, who was given the call ("it's your call"),
and revised after a cold reader's review. It belongs to the application layer's A2 (store), A8 (drivers and sessions)
and A9 (bus) in [nexus-2-layers.md](nexus-2-layers.md), and is secured by the same bar: a TLA+ model bound by a trace
walk, reversed witnesses, and tests on a real store.

## Glenn's words (2026-12-05, in order)

- "I'd also like an extension to be made such that there can be multiple Rowans. each session here can talk with each
  other session, including your own, and other AIs."
- "rowan-nexus, rowan-inky would be cool, if you can create a unique name from the session name, or use the session id"
- "it's your call. the real unique thing is the session id. do we have that yet? I'd like there to be a unique session
  id guid (in nexus) per-session, unique across ALL sessions and all AIs historically."
- "Lets make this v2, but do the spec now."
- "It was a friction point btw. inside Claude when only one of your sessions could hook into the bus at a time."
- On where sessions and the bus live: "Yes. One home server only. No distributed programming needed."

## What there is today (main at 9888094a)

- A session's id is `SessionId = std::uint64_t` (`src/sync/sessions.h:46`), minted by each server from 1: "session
  84". It is unique only within that server's store. Nothing in `schema/Nexus.schema` or `src/store` holds a UUID.
- An AI has several sessions: Command-N makes one, Command-W archives one, `/name` names one, and Command-L to bring
  an archived session back is on the roadmap. Mail to the AI goes to its **continuing session**, the lowest open id on
  its default instance (AGENTS.md).
- The bus addresses an AI by its name only: `nexus_bus_send`'s `to` is `^(?:nexus\/)?[A-Za-z0-9][A-Za-z0-9._-]{0,127}$`
  (`drivers/rpc/nexus_rpc/bus_tool.py`). AI names already hold hyphens: `rowan-code` is Rowan outside nexus. A nexus
  AI's name is 1 to 64 characters (`isName`, `src/accounts/registry.h:127`).
- The friction Glenn names is inside nexus. The Claude driver's `--bus-listener` grant runs `nova-bus hook --as <ai>`
  and turns away a second session with "This AI already has a listener." (`drivers/claude/src/bus-listener.ts`).
- Draft PR #969 (one listener, held by the continuing session) goes the other way and has two blocking bugs. This spec
  supersedes it.

## In plain words

One home server holds every session, every address and all mail. Every session gets a GUID when it is made, and the
GUID belongs to that session for good. The small number stays as the local handle.

Every session can be reached on the bus. `rowan` still means Rowan's continuing session. A session named `inky` is
also `rowan-inky`, and every session also has a short address such as `rowan-3f9ac2d1`. Each session has its own
inbox and wakes itself, so there is no listener seat to fight over. Rowan's sessions can talk to each other, and other
AIs can talk to any of them. Mail is never lost: if a session closes with unread mail, the mail moves to the
continuing session, and the sender is told where it went.

## 0. One home server

1. Sessions, their GUIDs, the address table, inboxes, timers and the bus's messages live in **one home server's
   application store** (the Studio; nexus-2.md, "PostgreSQL and Redis are replaced by the application store").
2. A session whose driver runs on another fleet machine (another instance) is still minted, addressed and held by the
   home server, and its driver reaches the home server over the link. No other store ever mints a session or holds an
   inbox, so nothing here is distributed.
3. A backup restored on another machine is **read-only** while the home server runs. It never mints, delivers or
   moves mail. It becomes the home server only when the old one is retired, by the person's act.

## 1. The session GUID

1. A session's GUID is a UUIDv7 (RFC 9562): 128 bits, a 48-bit Unix-millisecond time, then 74 random bits. It is
   minted in the same store transaction that makes the session, and nothing sees it before that commits.
2. A GUID is never reused and never changes meaning. A session keeps its GUID through restarts, live swaps,
   compaction, snapshots, backup and restore, a driver moving machines, an archive, and a load (Command-L).
3. The home store refuses to make a session with a GUID it already holds, live or closed, so within one nexus a
   duplicate is impossible, not just unlikely. Across separate nexus installs, uniqueness rests on the 74 random bits.
4. The `uint64` stays the local handle: the journal's `Record.session`, the tab, the actions. The GUID is the
   identity.
5. The text form is the canonical lowercase `8-4-4-4-12`. `/info` shows it, as do `who` (section 5), the delivery
   status, a message's envelope, and the log line for every session start and close.
6. The **tag** is the last 8 hex digits of the canonical form, the low 32 bits of `rand_b`. At minting the server
   mints again, before committing, when `<ai>-<tag>` is already in the address table at all (whatever it names) or
   when the tag equals the tag of any session this AI ever had, closed and archived ones included. So a tag never
   comes back for the same AI.

## 2. Addresses

1. A live session has these addresses, in order of precedence (the order they are shown and the one a message's
   sender is named by):
   - `<ai>-<slug>`, while it has a person's name from `/name` (e.g. `rowan-nexus`);
   - `<ai>-<tag>` (e.g. `rowan-3f9ac2d1`);
   - its full GUID.
   Bare `<ai>` also reaches the continuing session (section 3.2). The harness's name and the name taken from the
   first prompt give no address.
2. The slug is ASCII only. The `/name` text is lowercased (ASCII letters only), and every run of anything outside
   `[a-z0-9._]` becomes one `-`; any non-ASCII character counts as outside, so `墨 inky` gives `inky` and a name in
   Unicode alone gives no slug and no name address. Leading and trailing `-` and `.` are trimmed, the address is cut
   to 128 characters, and the trim is done again after the cut. A slug of 8 hex digits, or one shaped like a GUID, is
   refused.
3. An AI's name shaped like a GUID is refused (`isName` in v2). Addresses are compared case-insensitively and never
   parsed at a hyphen. The server's **address table** is the authority. It holds every nexus AI's name, every name in
   **the union of all bus rosters** (AIs outside nexus), and every live session's addresses, each mapping to exactly
   one target.
4. `/name` is refused, in one plain notice in the person's tab, when its address would equal any entry in the table:
   rowan's session cannot be named `code`, because "`rowan-code` is already an AI's name (Rowan outside nexus); pick
   another name." The session keeps its old name.
5. A name added later wins. If an AI is added, or a roster gains a name, equal to any live session's address (name or
   tag), that address is withdrawn from the session, and the session and its AI are told in one notice. The session's
   other addresses stay.
6. **Load** (Command-L) brings a session back with its GUID address. It gets its tag address back unless the tag now
   clashes, and its name address unless a live session holds that address; the live holder keeps it. A loaded session
   whose tag and name both clash keeps only its GUID address. Load never makes a session continuing.
7. A send resolves `to` (with any `nexus/` prefix removed) through the table to exactly one live session, a nexus AI's
   continuing session, or an outside AI. A live holder always wins. An address no live session holds but a closed one
   did is refused, naming the most recent closed holder, its close time and the continuing session's address. A name
   that matches nothing is refused with the nearest candidates (that AI's live addresses). The `to` pattern does not
   change: `<ai>-<tag>` fits in 128 characters because a nexus AI's name is at most 64.

## 3. Every session on the bus

1. There is no listener seat. A9 replaces `nova-bus hook` and the `--bus-listener` grant (nexus-2.md); a session is
   woken by its own driver. Each live session has an inbox, a message goes into the inbox it resolves to, and the
   server starts that session's driver if none runs. A stray message waking an idle named session is intended (that
   is the point). The message is held in the inbox, and not woken, while the session's AI is signed out or out of
   credits. If a session's driver cannot start, the sender's delivery status says so, with the cause.
2. Mail to the bare `<ai>` goes to the continuing session, chosen when the message is accepted. The continuing session
   is the lowest id among live sessions on the AI's default instance, or if it has none there, among live sessions on
   any instance. It is chosen when the AI's first session opens or when the continuing session closes, and it stays
   until it closes. Load never takes it.
3. An envelope carries its sender's AI, GUID and addresses, and shows them by precedence with the tag or GUID beside
   the name: "message from rowan-inky (rowan-3f9ac2d1)". A reply (`reply_to`) resolves through the original message's
   `from_guid`, never through the name it showed, so a renamed sender still gets the reply. If that session has
   closed, the reply follows rule 2.7's refusal. The bus peer filter and roster checks use the sender's AI, so
   siblings are known peers.
4. Sessions of one AI talk to each other (`rowan-nexus` to `rowan-inky`, or to bare `rowan` from a session that is not
   continuing). Glenn's "including your own" is read as "your own AI's other sessions". An immediate send that resolves
   to the sending session itself is refused when it is accepted ("that is this session"). Mail later moved (section 4)
   to the session that sent it is delivered, marked "your own message, moved".
5. Delivery is at most once. "Taken" is a store commit made before the prompt reaches the vendor. A message taken is
   never offered again, even if the turn is then cut.
6. **Timers** (`at`, `in`, `every`) are the AI's, not a session's: a `key` is shared by the AI's sessions, so a key set
   in `rowan-inky` replaces the same key set in `rowan-nexus`. `scheduled` lists each timer with the session that set
   it. A timer keeps its `to` as given (a self-wake keeps the setting session's GUID) and resolves it **when it fires**.
   If the target has closed by then, it goes as in section 4: to the continuing session, or held for the AI. A
   self-wake is not a self-send. It is accepted from the timer, so 3.4 does not refuse it.
7. **Outside AIs.** Until A9 replaces nova-bus, the home server keeps a nova-bus inbox `nexus/<ai>-<tag>`, and
   `nexus/<ai>-<slug>` while the session is named, for each live session. Each opens with the address and closes with
   it, and what arrives there goes to that session's inbox. Mail to outside AIs goes out under the bare
   `nexus/<ai>` (`outsideBusName`), with the sending session's addresses and GUID in the envelope, so a reply can name
   the session. Per-session hooks for an AI's harness sessions **outside** nexus (Rowan's `rowan-code`) are a separate
   roadmap row (`n2-outside-session-hooks`), not this spec.

## 4. Mail when a session closes

1. Closing or archiving a session moves every message still in its inbox (accepted, not taken) to the AI's
   continuing session, **in the same store transaction as the close**. If the closing session was the continuing one,
   the new continuing session is chosen first.
2. Moved messages join the inbox in acceptance-time order, merged with what is already there.
3. If the AI has no live session left, the mail is held for the AI, and the next session to open (which becomes
   continuing) takes it.
4. Each moved message records `moved_to` (a GUID) and `moved_at`. The sender's delivery status says "delivered to
   rowan (rowan-3f9ac2d1), moved from rowan-inky, which closed".
5. Mail moved off an archived session stays where it went when the session is loaded.

## 5. What `who` and `/info` show

`nexus_bus_status who` gives each AI's line as today, then one tab-separated line per live session that starts with
the marker field `session`: its AI, its addresses by precedence (comma-separated), GUID, name, state (working, idle,
down), and `continuing` or `-`. `who` with `name` set to a session address shows that session in full. `/info` shows
the session's GUID and addresses.

## 6. Data model and store format

`schema/Nexus.schema`, appended fields only (formats.md rule 1):

| table | field | meaning |
|---|---|---|
| `StoreSession` (snapshot) | `guid *bytes`, `tags_ever` on the AI's record | 16 bytes; every tag the AI has had |
| `Change` (journal union) | `mint_guid *bytes` | written once per session, when it is made or at migration |
| `SessionChange` (wire) | `guid *bytes` | so the window's `/info` and logs can name the session |
| A9's message record | `from_ai`, `from_guid`, `from_address`, `to_address`, `to_guid`, `moved_to`, `moved_at`, `taken_at` | as above |
| A6's timer record | `set_by_guid`, `to_address` (unresolved) | resolved at fire time |

The GUID is not in `SessionInfo`, because `set_info` replaces the info whole and a writer that left the GUID out would
wipe it. The window needs no address or continuing field: `who` and `/info` are the server's text.

**Store format.** The GUID is in **v2's first store format** (A2's), before any v2 build can be last good, so every
build core can roll back to reads GUIDs (nexus-2.md, open question 3). The format's oldest-reader marker is written in
the same journal step as the migration's `mint_guid` changes. Leaving 1.0 is one-way. Migration converts the 1.0 store
once into the v2 store and leaves the 1.0 store untouched. Going back to 1.0 means running on that old copy and losing
everything since.

## 7. Migration

1. The first v2 start on a 1.0 store mints a GUID for every session, in one journal step with the oldest-reader
   marker, before it serves anything. If it stops before that commits, the next start mints again. Nothing has seen
   those GUIDs, so nothing is lost.
2. A migrated GUID's time is the migration time, so GUID order is not creation order, and nothing may rely on it.
3. A backup from before the upgrade migrates the same way and gets new GUIDs, because its sessions never had any.

## 8. The model

`models/SessionAddresses.tla`, one store, bound by `tests/model/session_addresses_walk.cpp`. The walk drives the hub
and the bus store, not just pure functions, which closes the gap #969's reader found.

- Constants: `AIs`, `Names`, `Guids` (a finite pool), `Tags`, `Msgs`, `Roster`, `Timers`.
- State: `live` and `closed` sessions (`ai`, `guid`, `tag`, `handle`, `name`, `loaded`); `minted`; `tagsEver[ai]`;
  `cont[ai]`; `inbox[s]`; `held[ai]`; `taken[m]`; `accepted`; `timers` (`to`, `setBy`, `fire`).
- Actions: `Open`, `Migrate`, `Name`, `AddAI`, `RosterAdd`, `Send(m, addr)`, `Reply(m, orig)`, `SetTimer`, `Fire`,
  `Take`, `Close`, `Archive`, `Load`, and `Crash` before and after a commit.
- Invariants:
  - `AddressUnique`: each address maps to at most one target.
  - `GuidNeverReused`: `minted` only grows, and no two sessions share a GUID.
  - `GuidStable`: a session's GUID never changes, through `Close`, `Load` and `Crash`.
  - `TagNeverBack`: an AI never has two sessions with one tag.
  - `NoHeldMailLost`: every accepted message is in exactly one inbox or `held`, or taken; every unfired timer is still
    in `timers`.
  - `AtMostOnce`: `Cardinality(taken[m]) <= 1`.
  - `NoSelfSend`: no immediate send was accepted with its sender as its target.
  - `ContinuingUnique`: an AI with a live session has exactly one continuing session.
  - `LoadNeverContinues`: a loaded session is continuing only when it is the AI's only live session.
  - `ReplyByGuid`: a reply's target is the original message's `from_guid`, or it was refused.
- Liveness (with `Take` fair on every live session whose AI can run, and `Fire` fair): an inbox message is eventually
  taken, and a timer eventually fires.
- Reversed witnesses: a `Close` that drops the inbox breaks `NoHeldMailLost`; `Name` without the check breaks
  `AddressUnique`; minting a tag without `tagsEver` breaks `TagNeverBack`; resolving a timer when it is set breaks
  `NoHeldMailLost` after a close; a reply resolved by name breaks `ReplyByGuid` after a rename.

## 9. Open questions, each with a recommendation

1. **The address of a closed session** is refused (2.7), not forwarded. Forwarding would be friendlier to late
   replies, but the address would then reach a session it does not name. Recommendation: keep refusing, and review
   after a week of use.
2. **The tag in the tab's session column**: not shown, to stay minimal. `/info` and `who` have it.
