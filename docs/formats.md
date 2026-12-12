# Formats across versions

The window and server negotiate a wire format at connection time. Different build versions can connect when each accepts the other’s format. For example, the current window requires a server that understands format 6 or later. Store compatibility is checked separately when the server opens its data.
This page is the whole scheme. The code is `src/sync/formats.h` (the numbers, the Hello, the refusals),
`src/sync/sessions.cpp` and `src/sync/actions.cpp` (what a diff says, the same in every format), `src/sync/codec.h`
(the codecs: `tables_codec.cpp` and `tables_actions.cpp`, schema's tables, for every format from 6 on), `src/link/bootstrap.h` and
`src/server/server.cpp` (the agreement on connect), and `src/store/store.cpp` (the store).

## The rule

1. Every format from the first framed one on frames each record that can grow (a session, an entry; in the store a
   change, an entry, a session) by its length. A later version appends its new fields at the end of a frame, or after
   the last field of the whole, and a reader skips what it does not know. It never moves or reinterprets a field.
2. A field an older writer did not write reads as a default. The default is the one that claims least, stated below
   with why.
3. A value a reader does not know (an entry kind, an activity) reads as the plainest thing it does know, never as an
   error.
4. A writer can declare that an older reader must refuse it: the state by its Hello's `min_peer`, the store by the
   oldest format a reader must know (a byte after the format). A window that names schema's build version in its
   Hello declares that a server below 6 must be refused (its action kinds would be dropped); nothing else is declared
   incompatible today.
5. Every edit of `schema/Nexus.schema` moves schema's build version, and the build stops (`src/sync/formats.cpp`,
   a `static_assert` against `sync::kSchemaBuild`) until the edit is decided: read through (the default, no number
   moves), or refused by an older peer because that peer must act on it (a kind or a field: a new format and the floor
   of the end that must act, a row below). So the link's format and the schema cannot drift apart.

Each installed build of the server records the formats it writes and reads in its `formats` file, and a build that
cannot read what the current one writes is refused as current: `docs/builds.md`, "The formats rule".

## The sessions state (server to window)

| Format | What it is |
| --- | --- |
| 1 | The first (main before formats): nothing framed, no activity, entry kinds Person 0, AI 1, Notice 2. A reader of 1 reads exactly 1. |
| 2 | Each session and each entry framed by its length (`Writer::str`); the session's activity after its effort; entry kind Tool 3. Anything after the sessions, and after the known fields of a frame, is skipped. Appended since, at the end of the session's frame: its instance (`str`). |
| 3 | Format 2, then the open secret requests after the sessions (`docs/secrets.md`): a count, then each request framed by its length (its id, account, what is asked, the asker's session, the asker's AI, the asker's reason). The list is always written (count 0 for none), so a diff cut short before it is refused. Anything after a request's known fields, and after the list, is skipped. The actions up are framed from 3, with the secret dialog's answer (15) and cancel (16). A window of 2 receives no requests, and the server counts it as unable to take one; a secret action, which 2 cannot carry, is written as a stop naming session 0, refused by every server. |
| 4 | schema's variable tables (`schema/Nexus.schema`): the state is a `SessionsDiff` and the actions an `ActionsDiff`, written and read by the generated code. Every field, enum value and union arm rides under the hash of its name, so rules 1 to 3 hold by construction: a field a reader does not know is skipped, an enum value it does not know reads None, and both are counted (`TableReport.unknown`), which the window logs when the count changes, for the state it receives. The server logs no such count: mosh hands it the actions re-encoded from those it kept, where an unknown field is already gone, and it refuses an unknown action kind with its reason instead. None reads as the plainest thing known: an entry kind as a Notice, an activity as Busy, an action kind as unknown (which the server refuses alone, never the link). It says the same as format 3. |
| 5 | Format 4's tables with the in-app sign-in added (`docs/secrets.md` "Sign-in"): `SessionsDiff.signins`, the live sign-in flows as each window sees them (`SignInOffer`: its id, account, provider, the claim token of the window holding it or `*` to every other window, the server's host name, and its URL, set only in the holder's state), and the action kinds `SignInClaim`, `SignInOpened` and `SignInCallback`. A format 4 reader reads through all of it (rule 1: the field skipped and counted, the kinds read as unknown and refused alone), but a format 4 window would never act on a flow, so the server must know which windows do: that is why this is a new number rather than an added field. The server reads whether a window acts on flows at all from the window's Hello (the link's format, the older of the two protos) and nothing else; whether a window can take a pasted code, a later addition within format 5, it reads from that window's claim (`Action.pastes_code`, below). It writes `signins` only on a link of 5 or later, takes the three kinds only from one, and while no linked window is of 5 or later it asks for a claude account's login by a paste instead (`docs/secrets.md` "Versions"). The typed `SignOut` action adds an account name and session check on links of format 5 or later. Earlier servers on format 5 count the unfamiliar action as unknown. The hand-written codecs of 1 to 3 carry no sign-in. |
| 6 | Format 5 without bus message folds: `SessionChange.folds`, the table `Fold` and the action kind `SetFold` are gone (below). No byte is added, and a reader of 5 reads 6 (no folds: every message shows whole), and a reader of 6 reads 5 (the folds skipped and counted, a `SetFold` refused alone as an unknown kind). The number marks where folds left the wire, so a link's format and the builds' `formats` files say whether its ends still speak of folds; a server of 6 stated `min_peer` 1 and served every older window, at that window's format, until the floor rose to 6 (below, "Formats 1 to 5, retired"). Every server of 6 was built after the last action kind a window sends (`TakeQueue`), so 6 is also the first format whose server carries out every one (`sync::kActsFormat`): the kinds added within 5 (`SignOut`'s account, `ResolveLimit`, `SignInCancel`, `SignInCode`, `Close`, `View`, `TakeQueue`), which a server of 5 from before them read as unknown, counted and dropped while the window went on as if they took (a closed session, attention marks, a queue taken). A window that names schema's build version in its Hello (`Hello.schema`, below) states `min_peer` 6 (`sync::kOldestServer`), so a server below 6 is refused by the window, and by every server from Hello on (its own check of the window's `min_peer`), in one line that says to update nexus-server. No number moved for that floor or for `Hello.schema`: both read through (rule 5). |
| 7 | Format 6 with a changed queue sent by what changed: `SessionChange.queue_skip` and `queue_keep` name the run of the queue the window holds that the new queue keeps (its index, from 0, and how many), and `queue` carries only the prompts after it. A prompt taken, prompts added, or both, then cost only the prompts added, and a queue longer than one frame reaches the window over several (below, "A queue in frames"). A reader of 6 would skip the two fields and take `queue` for the whole queue, so this is a new number: the server writes them only on a link of 7 or later, and on an older link a changed queue goes whole as before. Both 0 (absent, as a writer of 6 leaves them) means `queue` is the whole queue, so a reader of 7 reads 6 unchanged; `min_peer` stays 6. |

Formats 1 to 5, retired (2026-12-01). A server states `min_peer` 6 (`sync::kMinPeer`, which is `kActsFormat`) and
refuses a window whose Hello states a format below 6, or that states none (a window from before formats), with one
line: "This window is too old for nexus-server (it reads state format N, and the server sends 6 or later): update
nexus." The window shows it as the session's problem and stops asking. Every window of 6 or later already refused a
server below 6 (`kOldestServer`), so no pair of 6 or later that linked before stops linking. The codecs of 1 to 3
(`legacy_codec.cpp`), the gates on 3, 4 and 5 in the tables codecs, the wire readers of 4 and 5 (`tests/wire/prev`,
`tests/wire/main5`) and the fixtures main wrote at 1 and 5 are gone, and `readStateFile` refuses a state file older
than 6. What stays is what a live server swap needs: a window of one release linked to the server of the next
(`models/Hello.tla` `SwapLinks`), the read-through between 6 and 7 (`kQueueRunFormat`), and this build against a
later schema, both ways (`tests/wire/next`). The rows above, and the notes below on what an older link carried, are
history.

An account switch is a durable Notice whose text includes the destination address and label as they were when
the switch succeeded. `EntryChange.account_email_end` and `StoreEntry.account_email_end` mark the byte just
after the email in `Switched to <email> (<label>)`. When no email is configured, the notice reads `Switched to <label>`
and the offset equals the prefix length. A zero or absent offset means an ordinary notice. Earlier readers show
the complete notice in their usual text color.

Fields appended to a format's frames do not change its number: a reader from before them skips them (rule 1), and
nothing about them makes an older reader wrong. They are listed in the table in the order they were appended, and a
later field goes after them.

- Absent activity (a format 1 server): **Idle**. Idle claims least: it says nothing is running and nothing is wrong,
  and a send is always safe, since the server answers a send it cannot carry out with a notice in the session.
- Unknown entry kind: a **Notice**, a plain dim line with the entry's text. The text is never lost, and a notice
  claims nothing about who wrote it.
- Unknown activity: **Busy** (the pulsing light blue). Something a later server knows is going on; busy says work
  may be under way without claiming the AI is waiting (idle) or broken (down). A stop is always allowed.
- A server records an incoming bus message as framed store entry kind 5 and sends it as `EntryKind.Bus` on a
  table link. Its text starts with the bus sender’s name and one newline, followed by the display body. Newlines
  in the body are preserved. Windows use the entry kind to identify bus traffic. An older table reader renders
  the text as a Notice. On links of formats 1 to 3 the server sends the text as a Notice directly.
  A bus entry's store frame can append the original driver prompt as a length-prefixed string. The server uses it
  when rebuilding context to retain a peer's attachment path and to exclude prompts still waiting for their turn.
  It stays in the store. An older frame with no tail still provides the sender and display body.
  Before encoding the tail, the server checks each stored bus sender against the recipient's current
  Nova profile. An unregistered sender's position carries a closed Bus entry with empty text, including
  when an older codec writes that position as a Notice. This preserves transcript indices across roster
  changes. A table link also carries `SessionChange.bus_senders_known` and `bus_senders`, the sorted
  registered names that have spoken in this session's stored Bus entries. An explicit empty list hides
  every bus row. A missing field identifies an older writer. A current window uses these names to update
  bubbles it has already displayed, including entries preceding the bounded tail. A reconnecting window
  can recover message bodies from the current tail, plus any earlier history the window already received.
- Bus message folds, gone from format 6 (Glenn, 2026-11-29: a bus message shows whole, never folded). Format 5
  carried them: `SessionChange.folds` (each a transcript `index` and `collapsed`) down, and the action kind `SetFold`
  (the session, the index in `request`, `collapsed` or `expanded` in `text`) up, held in the server's memory only.
  Both are out of `schema/Nexus.schema`. A window of 5 that sends `SetFold` to a server of 6: the kind reads None,
  an unknown action, which the server counts and refuses alone, saying so in its log; the window shows the message
  whole either way. A server of 5 that sends folds to a window of 6: the field is skipped and counted (rule 1),
  and nothing folds. A fold never reached the store, so no store format changes. Since 2026-12-01 neither mix links
  (format 5 is below the floor).
- A format 1 link carries a Tool entry as an AI entry (the line's text unchanged) and no activity.
- Absent secret requests (a link of format 2 or older): **none**. A window with none shows no dialog and sends no secret
  action; the server, which knows the link's format, never offers that window a request.
- Absent sign-in flows (a link of format 4 or older): **none**. The window claims, opens and binds nothing; the server,
  which knows the link's format, asks for a paste while no linked window reads flows.
- A pending model-limit choice adds `limit_request`, `limit_account`, and `limit_model` to the session info table.
  An absent or zero request means no choice. An empty target makes that option unavailable. The `ResolveLimit` action
  binds the session, interrupted request, current payer, choice kind, and offered target. An earlier table reader
  skips the fields and refuses the unknown action. The legacy codecs never offer this choice.
- A sign-in by a pasted code (Antigravity) adds `SignInOffer.code_wanted` (bool, default false: no code is asked for),
  set only in the state of the window holding the flow; the action kind `SignInCode`, whose `secret` carries the code
  and whose `text` the window's claim token; and `Action.pastes_code` (bool, default false: the window cannot take a
  code), which a window that takes a pasted code sets on its `SignInClaim`. None raises the format (rules 1 and 2): the
  server learns what it needs from the claim itself, when it matters, so a flag on the claim is enough where format 5
  needed a new number (that server had to know, before any claim, which windows read flows at all). Each mix of
  versions ends in a plain line, never a silent wait for the flow's deadline:
  - An earlier window on this server: its claim of an Antigravity flow reads `pastes_code` false, and the server
    refuses it with a line in that session ("... signs in with a code pasted into nexus, which this window cannot
    take. Update this nexus window, ..."); the flow stays needed, for an updated window to claim.
  - This window on an earlier server: that server still offers its private loopback page for an Antigravity flow. A
    window on the server's machine opens it as before; one on another machine opens nothing and says "nexus-server is
    too old to sign in to <account> from another machine", and that a window on the server's machine can press Sign
    in once this attempt ends (its claim holds the flow until the deadline, within 10 minutes).
  - An earlier server would read `SignInCode` as unknown and refuse it alone; the window never sends one there, since
    it asks for a code only when `code_wanted` is set.

- Absent instance (a server from before instances, or a format 1 link): **none**, empty. The window groups the session
  by its AI alone; the server, which holds the AI's instances, settles an empty instance to the AI's
  default instance (its first) and says so in a notice, so an empty one never decides where a driver runs.
- Absent list of AIs (a server from before it, or a link of format 3 or older): **not known**. Format 4's
  `SessionsDiff` carries `ais_sent` (bool, default false), `ais_known` (bool, default false) and `ais` (a
  list of `AI` records with a `name` and linked `accounts`; default empty), the AIs the server's `ais.json` holds, in its order. An
  AI's accounts are ordered `AccountChoice` records with the stable `name` used for SetAccount and an optional
  display `label`. The optional `email` is the address from the account’s server registry entry. It reads as
  empty for older servers. Older windows skip it and retain the account name, label and sign-in status.
  The optional `needs_sign_in` flag defaults to false. The server sets it for a linked account
  when its browser sign-in is available and the server has no active login for it. A window can send a
  `SignInClaim` naming the session and account the person selected, its claim token and an existing flow ID,
  or zero to request the first flow. The server verifies the session still uses that linked account before
  claiming its flow. With a named client, `SessionsDiff.next_action` is the first number from that client
  the server had yet to apply when it built this snapshot. Zero means unavailable. The window waits for a
  snapshot past its account-selection action before it can submit the draft or start a sign-in for that session.
  A window with advertised choices can send SetAccount text prefixed with `+` to invoke a named
  account command in the server profile. Every account ID excludes `+`. The server resolves the command against
  the current session and validates its resulting ID before applying the ordinary SetAccount operation. Older
  servers omit the choices, which read as an empty list, and the window sends them no account commands. A
  diff carries the AIs, with `ais_sent` true, only when they differ from the state the diff is from (the one
  the reader holds); without `ais_sent` the reader keeps the AIs it holds, so an unchanged list costs no bytes.
  A first diff, from the empty state, carries them whenever the server has a list. A diff from a server before these
  fields has no `ais_sent`, and the reader holds no list: not known. The window builds its AI tabs from the
  list when it is known, adding and removing tabs as it changes; when not known it takes the AIs of the sessions it
  is sent, adds a tab for each new one and removes none, as a window did before the list. Formats 1 to 3 carry none,
  byte for byte as before (`sync_unit` `ais_cross_the_wire`, `ais_not_in_older_formats`,
  `ais_sent_only_when_changed`).
- Absent readiness of an AI (a server from before the health check): **unknown**. Each `AI` record may carry
  `readiness` (enum `Readiness`: `Unknown`, `Checking`, `Ready`, `NotReady`; absent and a value this build does not
  know read `Unknown`, which claims least), and with `NotReady` the plain `ready_reason` and `ready_fix`
  (`*string`, each at most 1 KiB, cut at a character's start; absent: empty, and ignored with any other readiness).
  The server's health check sets them (`src/server/ai_health.h`, docs/accounts.md "Is each AI ready?"); a window
  shows a not-ready AI's tab with its state cursor red (the hub shows its idle sessions down), and an older window skips the fields (`ais_unit_health` `wire`).
- Absent dashboards (a server from before them, or a link of format 3 or older): **none**.
  `SessionsDiff.dashboards` (`[]Dashboard`, each a `name`, a `url` and an optional `id`, all `*string`) is the list of dashboards
  the server offers, from its config's `dashboard [id=<id>] <url> <name>` lines in their order (`~/.nexus/server/config`,
  `server/home.h`; none by default), whole in every diff. A window shows one tab per dashboard at the head of its
  strip, labelled with its name, and the page at its address (`sync/dashboards.h` holds the bounds: at most 16, a
  name of 1 to 64 bytes, an `http://` or `https://` address of at most 2048 bytes, no name twice); with none, no
  dashboard tab. The appended `id` selects the [dashboard profile](ui-configuration.md#dashboard-pages).
  An explicit ID has 1–64 ASCII letters, digits, dots, hyphens or underscores. An absent ID defaults to the name.
  Effective IDs must be unique. Older readers skip the added field, so the format number stays the same.
  Formats 1 to 3 carry none (`sync_unit`
  `sessions_dashboards_appended`).
- Absent terminals (a server from before them): **the server runs none**. They read through (rule 5): no number moved.
  `SessionsDiff.terminals_served` (`bool`, default false) says the server runs terminals (`docs/terminals.md`);
  `terminal_epoch` (`uint64`, default 0) names its run, which a terminal's id holds in its high 32 bits; `terminals`
  (`[]TerminalChange`) holds every terminal in id order, each unchanged (its id alone) or changed as a session is: its
  opener's token, title, extent, cursor, input modes (`modes`, the DEC private modes a window's keys follow, as
  `1,2004`), how its shell ended (`ended`, empty while it runs) and the rows that changed (`TerminalLine`: the row and
  its text, printable UTF-8 with SGR runs only). A reader refuses a terminal past the limits (16 terminals, 500 by 300,
  64 KiB a row), out of order, or unchanged while it holds none. A window offers no terminal while `terminals_served`
  is false; an older window skips the fields and offers none. The action kinds `TerminalCreate`, `TerminalInput`,
  `TerminalResize` and `TerminalClose` (each on the wire under its name) name the terminal in `Action.terminal` and the extent in
  `Action.columns` and `rows`; a terminal's input rides in `Action.secret`. An older server reads them as unknown and
  refuses each, counted (rule 1), and a window sends none to a server whose state does not say it serves them, so
  no terminal action of a window is dropped (`models/Hello.tla` `NoSilentDrop`). A state file holds `terminals_served` and
  the epoch, never a screen (`terminals_unit_state`, `wire_unit_roundtrip`).

Text in format 4 is schema's text: well-formed UTF-8 with no NUL, or the whole diff would not load. The server writes
what it holds with each malformed byte, and each NUL, shown as U+FFFD (the replacement character), so an AI's
stray byte costs one character on screen, never the link. An entry whose text is not clean is sent whole each time,
never as growth, so the window's copy is always the server's text as shown; so is an entry whose earlier text the
window holds was not clean (cut inside a character the growth completes), since the window holds that text with
U+FFFD and a growth from the server's length would not be where the window's is. A secret's value rides as bytes,
never as text, and is never changed.

A format 4 read is bounded. A diff longer than 4,194,304 bytes (2048 * 2048, mosh's `Compressor::BUFFER_SIZE`, the
most one instruction of the link decompresses into) never crossed the link and is refused before it is measured; and
a diff whose loaded tables would take more than 16,777,216 bytes (four times that) is refused before anything is
allocated (`sync/codec.h`: `kMaxDiffBytes`, `kMaxReadBytes`). A real diff loads into 1.05 to 2.1 times its bytes;
bytes crafted as many tiny elements load into ten times or more, and those are what the second cap refuses.

### Agreeing on a format when the window connects: the Hello

A Hello (`schema/Nexus.schema`) carries three numbers and an optional version string: `proto`, the protocol an end
speaks (its state format, 6 today);
`min_peer`, the oldest protocol of the other end it still works with (a window of this build: 6, the first whose server
carries out all it sends; a server: 6, `kMinPeer`, since 2026-12-01; 1 before); `schema`, schema's build version of `schema/Nexus.schema` as
that end was built from it (`sync::kSchemaBuild`, the generated `nexuswire::BuildVersion`; absent, 0, from an end
before it); and `version`, the nexus build version string (`NEXUS_VERSION`, absent from ends before 1.0.27; older readers
skip and count it, and newer readers treat absence as empty). It travels as lowercase hex of its table bytes, so a later version can add to it like any table.

The build version is schema's own version of the tables (its VERSIONING.md: one digest that any table edit moves),
and it is what each end names; but schema's table wire is versioned by name, not by number. Its build versions carry
no order, and nothing in a table marks a kind or field the other end must act on: a reader that meets a name it does
not know skips it and counts it, and that is all schema can say. So the refusal is decided on the formats (`proto`,
`min_peer`), and two ends whose formats link but whose build versions differ are compatible by schema's read rule:
each end logs the two versions once (`sync::schemaDifference`), so that a notice for a kind one end does not know has
its cause in the log.

1. The window runs `env NEXUS_STATE_FORMAT=<its format> NEXUS_HELLO=<its Hello> nexus-server new ...` over ssh. A
   server before formats ignores both variables; one before Hello ignores `NEXUS_HELLO`. A Hello that does not read
   is said on standard error and left out, and the server goes by the format alone.
2. `new` asks the server `new[ <client> <next>] format <n>[ hello <Hello>]`. A server that does not know a word answers
   `ERROR unknown request; ...`, and `new` asks again without the Hello, then without the format.
3. The server refuses only when the window's `proto` is below the server's `min_peer`, or the server's `proto` is below
   the window's `min_peer`. Otherwise it answers `NEXUS CONNECT <port> <key> format <m>[ hello <its Hello>]`, where `m`
   is the older of the two protos: versions that differ work together. It adds `format <m>` only when the window
   stated one, and its Hello only when the window stated one. With no `format` in the answer, the link is format 1.
4. The window decides the same on the server's Hello (a server from before Hello: its format, working with every
   older window). A refusal is one plain line, naming which end is too old and what to do: the window shows it
   centred over its dashboard and AI tabs in the "Disconnected" card's place (`LinkState::refused`), whether the
   window refused or the server did (the server's `ERROR` line reaches the window through `nexus-server new`, and
   `sync::refusalIn` takes the sentence out of it). A refusal that says to update nexus-server keeps the window asking,
   so it links by itself once the server is updated; one that says to update the window ends its attempts.
   `models/Hello.tla` models the decision (`NoSilentDrop`, `NamesOlder`, `NeededOnly`, `SwapLinks`), bound to the code by
   `tests/sync/hello_walk.cpp` and `HelloTrace.tla`; `sync_unit_formats` and `disconnected_unit` test it.
5. Both ends then read and write the state and the actions in `m`.

A window or server from before Hello states only its format; the other end reads that as a Hello of that proto with
`min_peer` 1, which is what it was.

The actions (window to server) are unframed in formats 1 and 2 and framed from 3, under the same link format number.

### Under every format: mosh's Instruction

Each diff crosses the link inside mosh's one message, `Instruction` (mosh-1.4.0 `transportinstruction.proto`: the
protocol version, four sequence numbers, the diff and some chaff), in protobuf's wire format. nexus writes and reads
that message with its own code (`src/link/instruction`), not protobuf's library: the same bytes protobuf wrote, so
a window and a server from before and after the change link to each other, and a server swapped under a linked window
keeps it. It takes and refuses what protobuf takes and refuses, and never reads past its input. Nothing about the
link's formats, its Hello or its versions changed with it, and it has no version of its own: the message is mosh's,
and mosh's `protocol_version` (2) is what it carries.

What an AI living in nexus sees: nothing new on the link. What it no longer meets: a nexus that will not start after
a `brew upgrade`. Nexus.app loaded protobuf and about 80 of abseil's libraries from Homebrew at run time, so an upgrade
or removal of either stopped an installed nexus; it now loads only the system's libraries, and CI refuses a build that
loads anything else (`.github/system-libraries.sh`). The build no longer takes its minimum macOS from Homebrew's
protobuf either (which raised it to the building Mac's: 27.0 on a Mac running macOS 27): it is 26.0, as `CMakeLists.txt` sets.

`tests/link/fixtures/instruction/corpus.txt` holds the proof, as bytes protobuf 36.2 itself wrote and answered
(`make_corpus.cpp` beside it says how): mosh's messages and edge values encoded, and inputs it never writes (unknown
fields of every wire type, groups nested to protobuf's limit of 100 and past it, wrong wire types, duplicates,
non-minimal and overlong varints and lengths, every prefix, mutations and noise from fixed seeds), each taken to the
same fields and written back to the same bytes, or refused. `instruction_unit` holds the codec to it, and runs
protobuf's bytes through mosh's own fragmenter, compressor and reassembly in both directions.

### State files

`nexus --state FILE` and the tests' fixtures keep a state as the line `nexus-state <format>`, then the state's
`init_diff` in that format (`sync::stateFile`, `sync::readStateFile`). A file of a later format is read as a later
server's state is.

## The store (`src/store/store.h`)

| Kind | Format | Reader byte | What it is |
| --- | --- | --- | --- |
| record | 1 | | an AI tab's, by name: migrated at open |
| record | 2 | | by session, unframed, entry kinds 0 to 2 |
| record | 3 | 3 | by session; each change framed by its length, each entry framed in it; trailing fields skipped. Appended since: an info's frame carries the instance (`str`) and optional Auto marker (`0xA2`), a driver's with the summary flag (`u8`) and its session's directory (`str`), followed by the optional session account (`0xA1`, `str`) |
| snapshot | 1, 2 | | AI tabs (1 before drivers): migrated at open |
| snapshot | 3 | | by session, unframed, entry kinds 0 to 2 |
| snapshot | 4 | 4 | by session; each session framed, each entry framed in it; trailing fields skipped. Appended since, after the driver: the summary flag, its session's directory, then the instance, then the optional session account (`0xA1`, `str`) and optional Auto marker (`0xA2`) |

- The Auto marker records automatic subscription selection. Its absence preserves the stored named selection.
- Absent instance: **the AI's default instance**, settled at the server's start with a notice, as above.
- An interrupted request may append a continuation to the driver record or session snapshot. Tag `0xA3` introduces the original prompt (`str`), the exhausted account names (`u32` count, then each `str`), and a model-limit decision pending (`u8`). No tag means no outstanding continuation. Its transcript effects and turn boundary commit together. An open turn on recovery may already have executed, so the server cuts it. A checkpoint between turns can safely continue.
- The AI was working when the driver record was committed (a turn open, or background agents its driver reports): tag
  `0xA6`, no payload, in a SetDriver change (after `0xA3`'s continuation when there is one) and in a
  session's snapshot frame (after `0xA5`). No tag means not working, as in every older record. The server keeps the mark
  as it was while it stops, and the next server sends each marked session `The session was interrupted. Please
  continue` as a system prompt, which no transcript entry shows (Glenn, 2026-11-30), clearing the mark in the
  same step (`models/ResumeInterrupted.tla`). An older reader skips the tag, as it skips any trailing extension, and
  loses nothing before it.
- A native goal command waiting for Codex, or an open goal command, adds the optional trailing tag `0xA7` to the
  driver change or snapshot. Its payload is an open-command flag (`u8`), then the count (`u32`) and sorted zero-based
  positions (`u32`) of marked waiting prompts. While the held queue contains goal commands, tag `0xA8` follows with
  their count and sorted zero-based positions (all `u32`). Identical neighboring prompts can have different origins.
  Absent `0xA7`, every prompt is ordinary input. Absent `0xA8`, every held prompt is ordinary input.
- What became of the background work of a session's last driver, owed to its AI until its driver confirms it, and
  whether a driver was started that nexus has not seen end: tag `0xAE`, then the driver-alive flag (`u8`, 0 or 1),
  the count (`u32`) and each line (`str`), the notice's id (`u64`: the session's next turn number when it was made;
  0, no notice pending), the turn that carried it (`u64`, 0: not yet written to a driver) and why it is being sent
  again (`u8`: 0 it is not, 1 nexus restarted, 2 its driver ended, before that turn was confirmed), then the newer
  evidence seen while it was in flight (`u32` count, each line `str`), kept apart from the notice; last in a
  SetDriver change and last in a session's snapshot frame (after `0xAA`, the open turn's mail). Written only when a
  notice is pending or a driver is alive. Absent: **nothing owed and no driver alive**, as in every older record; that
  claims least, since a server that reads no mark says nothing rather than guessing. A server that restores a session
  whose mark says a driver is alive never saw that driver end, so it tells the AI that driver's work is unknown; one
  whose notice was carried and not confirmed sends it again, labelled possibly repeated (docs/coming-back.md, "What
  became of your previous driver's background work"). Only the driver's confirmation of the carrying turn clears the
  lines. An older reader skips the tag as any trailing extension; an older server that rewrites the store drops it,
  so its AI is not told. The swap record carries a pending notice as the optional trailing `ended-work` list and
  `ended-work-later` list and `ended-work-id`, `ended-work-turn`, `ended-work-repeat` lines of a session (written only when a notice is pending,
  so a record without one reads in a build before them; one with one is refused there and the swap goes back), and
  no alive mark: the adopting image takes a driver alive from its phase. Not in `schema/Nexus.schema` (the store is
  not on schema's tables yet, as `0xA6` to `0xA9` are not): `sync::kSchemaBuild` does not move.
  The tag is `0xAE`, not the next free byte: `0xAA` is the open turn's mail, and `0xAC` and `0xAD` were left for
  other changes in flight at the same time (a session archived), so no byte ever has two meanings.
- The swap record's optional `written-persons` id list, after a session's written messages: those positively the
  person's (`Supervisor::Written::person`; stay stopped, Glenn 2026-12-09: only the person's own words given back by a
  stopped turn open the next turn while the AI is stopped). Written only when one is: a record without it reads in a
  build before it, and one with it is refused there and the swap goes back, as `ended-work`'s. Absent: **none is the
  person's**, which claims least (held while stopped, never opened).
- Absent summary flag: **none owed**. An absent session account means the owner of the harness ID is unknown.
  The server starts a new harness session and provides recent transcript entries on its first send. An explicitly
  empty account identifies the accountless harness. A known account may resume in the same working directory,
  or when an earlier format left the directory unknown.
- An older server that rewrites the store (a compaction) drops the appended fields; a newer one then reads their
  defaults.

- The store's directory may hold side files named `log.cut.<n>` (then `log.cut.<n>.1`, `.2`, ...). An open that finds
  whole records past the point where it must cut the log (damage inside it, not only a torn tail) first writes the cut
  bytes there as they were, in the log's record layout, synced and durably named, and says so; `<n>` is the last
  record kept. The same holds the whole old log when open goes on from the snapshot because the log is damaged only
  inside records the snapshot holds (a compaction stopped before it replaced the log); the log is then emptied.
  No reader opens them, so a build before them ignores them; the journal's own files are unchanged.
- A newer server reads every older format. Format 2 records and format 3 snapshots are read as they are, never
  rewritten. An AI-tab store is compacted into the current format at open.
- An unframed format holding an entry kind it never had is refused, naming the store, the record (or snapshot) and
  the kind. That is damage, not a later version.
- A framed record or snapshot of a later format is read. A change of a kind this build does not know is skipped
  whole (including a record on a held session whose only changes are unknown kinds, still advancing any client counter
  on that record); fields after the known ones are skipped (`OpenReport::skipped` counts skipped frames and trailing
  tails, logged once on `serve` and shown by `nexus-server store check`); an entry kind it does not know is kept as it
  is, and the server shows it as a notice (`server/durable.cpp`).
- It is refused only when its reader byte names a format later than this build reads. The message names the store,
  the record and both formats, and says to run the newer nexus-server. `Store::inspect_readers` (`nexus-server store
  check --for <hash>`, `builds back`, and write-downgrading `builds current`) scans the snapshot's and journal records'
  reader bytes under the store's shared lock without mutating anything on disk (`models/rollback/Rollback.tla`).
- A server layout from before `~/.nexus/server` existed (`~/.nexus/{store,drivers,config,server.log,server.sock}`, or a
  `~/.nexus/server/.migrating` left by a cut move) is refused at startup, never moved (`server/home.h`
  `oldLayoutRefusal`): the server exits `1` naming each path found, and says to start nexus 0.2.17 or older once (it
  moves the layout) or to move those files into `~/.nexus/server` by hand. Releases up to 0.2.17 moved it once.

### One writer: the store's lock

The journal has one writer. Two writers would each number their next record from the same replay, so one number
lands twice and the next open keeps only what comes before it, and each could start a driver for the same queued
prompt. So at most one process ever has a store open for writing, and the operating system enforces it
(`models/store/StoreLock.tla`):

- The lock is the store's directory's own: an advisory lock (`flock`) on a descriptor of the directory itself
  (`O_RDONLY | O_DIRECTORY | O_CLOEXEC`). Nothing is made for it: no lock file, no pid. A server takes it exclusive as
  the first thing `Store::open` does, before anything in the directory is read or written, and holds it for the life
  of the process. The operating system releases it when the process ends, however it ends (kill -9, a crash, an exit),
  so there is never a stale lock to clean up. The descriptor is close-on-exec: no driver or other child holds it.
- The directory is opened by its name once, following symbolic links, so every name it is reached by (a second server
  directory whose `store` is a link to this one, a path through a linked parent) takes the one lock. From then on the
  store is reached only through that descriptor: every open, read, rename, removal and directory sync is relative to
  it (`openat`, `renameat`, `unlinkat`, `fstatat`). A directory moved aside or renamed while its server holds it is
  still that server's store: its records and its compactions go on in the moved directory, never into a new directory
  made at the old name, which is another store with its own lock.
- The lock is checked where the store lives: right after it is taken, a second exclusive lock on another descriptor
  of the same directory must be refused. A filesystem that grants it does not keep locks, whatever its type, and the
  store is refused.
- Where locks cannot be trusted the store is refused, never run unlocked: a network filesystem (on macOS any volume
  without `MNT_LOCAL`; on Linux NFS, SMB, CIFS, AFS, Ceph, GPFS, Lustre, BeeGFS, Coda and NCP), and a filesystem
  that hands locks to another program (FUSE, virtiofs, which reports FUSE's type, 9p, which is WSL2's view of Windows
  drives, and VirtualBox's shared folders). The message names the filesystem (`DIR is on NFS, a network filesystem,
  ...`) and says to keep the server's directory on a local disk. A filesystem that returns an error for `flock` is
  refused the same way.
- A reader that changes nothing (`nexus-server store check`, `Store::inspect`) takes the lock shared, copies the
  journal's files into memory and lets go; it opens its copy in memory, never cuts a torn tail or writes a migration on
  the disk, and makes nothing in the directory. While a server holds the lock it is refused in one line and reads
  nothing. Its copy has a hard limit, 500 ms under the lock, checked before every 256 KiB it reads and after every
  file, so one slow read of a large file cannot outlast it by more than one chunk: past it the reader gives up and
  fails (the reader, never the writer).
- Writers come before readers, by a gate: the file `gate` in the store's directory (empty; made by the first server of
  this build that opens the store, opened through the directory's descriptor, `O_NOFOLLOW`). A server holds it
  exclusive while it waits for the store's lock; a reader takes it shared, without waiting, only for the moment it
  takes the store's lock, and when a server holds it gives way at once, in one line (`has a nexus-server starting on
  it ... try again once the server serves`). So while a server waits, no new reader starts, and it waits only for the
  readers already in, each of which gives up within its 500 ms. A second server finding the gate held finds a writer
  opening the store: it waits as for a held lock (step 2 below).
- A server that starts while only readers hold the lock tries again every 10 ms for at most 2 seconds; if they have not
  let go by then it fails (exit 1), saying that readers hold the store and how to find them (`lsof DIR`). What stays
  unbounded: a reader that is suspended (stopped with a signal, its machine asleep, a debugger) holds its shared lock
  for as long as it is suspended, past its 500 ms; every server start in that time fails after its 2 seconds, and a
  service manager's restarts may reach its start limit (below).
- A store's directory removed while its server holds it (`rm -rf`, by hand) is found at the next commit (once per
  group commit, before the journal's sync): on Linux by the directory's link count, which is 0 once it is removed; on
  macOS, where a removed directory keeps its count, by its present path (`F_GETPATH`, which follows a rename), which no
  longer names that directory. The store fails, loudly (`... was removed while this server held it`), nothing more is
  acknowledged, and the server stops (exit 1); a directory moved aside is not removed, and its server goes on in it.

`nexus-server serve` starts in this order (`src/server/start_order.h`, the one dispatch `take_step`):

1. Ask the control socket whether a server is serving: the request `status`, and the reply `SERVING`, within 3 s (past
   the 2 s one idle connection may hold a serving server in its read). A server answers it only from its serving loop,
   so `SERVING` is true when said; a server that has accepted `stop` takes no more requests, and the connections still
   queued on its socket are closed unanswered with it. A connection alone is not an answer: the kernel accepts one on
   any bound socket, a stopping server's too. A server from before this question (which takes no store lock either)
   refuses `status` as it refuses every request it does not know, `ERROR unknown request ...`, and gives that refusal
   only from its serving loop: that reply counts as serving, and no other does. Serving: one line, exit 0. No reply,
   the connection closed unanswered, `STOPPING` or any other line: not serving, and the start goes on.
2. Take the store's lock and replay the journal. The lock held by a writer that does not say it serves is a server
   starting (its replay) or stopping (from its stop's acceptance to its drivers' end): wait, asking the socket every
   10 ms, and saying so once a second (`still waiting for the store's lock: N of 10000 ms`). A server says it serves:
   exit 0. The lock comes free: take it and go on. Neither within 10 s: exit 3, saying that the lock's holder is
   neither serving nor ending and how to find it. Only readers holding it past their wait: exit 1.
3. Bind the control socket (a server says it serves on it: exit 0), recording the socket file it made (its device and
   inode).
4. Only then settle the sessions against the accounts and restore the AIs' drivers, which may commit to the
   journal and start a driver for a queued prompt.

Nothing writes a record or starts a driver before the lock and the socket are both held. Exit 0 is a start refused
because a live server says it serves, which a service manager does not restart (launchd's `KeepAlive` with
`SuccessfulExit` false, systemd's `Restart=on-failure`); exit 3 (stuck) and exit 1 (anything else, readers that did
not let go among them) are restarted. A start that fails after it bound removes its own socket file.

`nexus-server new` waits on the same outcomes the start reports, not a fixed time: a reply from a serving server; or
the exit of the server it started: 0 (another says it serves: asked again), anything else said as it is, with the log
(`the server started exited with code 3 without serving; see DIR/server.log`). A request closed unanswered (a server
that has accepted `stop`) is asked again, and once its socket is gone a server is started, which waits for the lock. A
last-resort bound of 30 s, past the started server's whole wait, ends it only for a server neither serving nor exiting.

For the supervision layer (a service manager running `nexus-server serve`):

- What the start's liveness rests on (`models/store/README.md`, fairness): every non-zero exit is started again, for
  as long as it takes. systemd's default start limit (`StartLimitBurst=5` in `StartLimitIntervalSec=10s`) breaks
  that: five quick exits 1 (readers that did not let go, each start failing after its 2 s; a store that does not
  read) put the unit in `failed` and nothing starts it again. A unit for nexus-server sets `StartLimitIntervalSec=0`,
  or a `RestartSec=` long enough that five restarts span more than the interval (`RestartSec=3s`). launchd has no
  start limit; it throttles a job that exits within 10 s of starting to one start per 10 s (`ThrottleInterval`).
- A person who starts the server by hand is no service manager: nothing starts it again after exit 1 or 3. The line it
  exits with says what held the store and how to find it.
- A start waiting for the store's lock says so once, then once a second until it serves or gives up, so a person
  watching it sees the wait go on.

A server stops in this order: `stop` (or SIGTERM, SIGINT) accepted, after which its loop takes no request; the control
socket closed and its file removed, only if the file of that name in the server's directory (held by descriptor) is
still the socket this server bound (same device and inode); the drivers ended and their last records written, under
the lock still held; then the process exits and the lock goes with it. Between the stop's acceptance and the socket's
close a start can still connect, but it is not told `SERVING`, so it never takes a stopping server for a serving one:
it finds the lock held and waits for it (step 2) rather than exiting 0 and leaving nothing serving
(`models/store/StoreLock.tla` RefusedServes; its reversed witness `witnesses/LConnectProbe.cfg` is the probe that took
a connection for an answer).

The server's directory is held by descriptor too, from the start: the socket is bound in it (on Linux through the
descriptor's `/proc/self/fd` path; on macOS, which has no bind relative to a directory, by changing into the directory
for the call), and read back, changed and removed in it (`fstatat`, `fchmodat`, `unlinkat`); the config repository
and the drivers file are found through it each time (its present path), so a directory moved aside while its server
runs keeps everything that server does in one directory. What stays open: between the bind and the read-back, and
between the identity check and the removal at the stop, another process of the same user could put a file of its own
at the socket's name, inside the server's own directory (mode 0700); there is no call that removes a name only if it is
a given file. The start's first question goes to the socket by its path, as `new` and `stop` do.

What the lock covers: any number of servers and readers of this build on one store, by any name of its directory, the
directory moved or renamed under its server, any of them killed at any point, and filesystems that do not keep locks
(by type, or by the check). What it does not cover:

- A server from before the lock takes none; only the socket keeps it out, and that leaves one window, open during the
  upgrade only (while servers of both builds can start on one store): a server of this build, holding the lock, asks
  the socket again before it binds, and removes a stale socket file before binding its own. A server from before the
  lock that binds between that second ask and that removal has its socket file removed and keeps running unreachable,
  beside this one. Such a server also opens the store and restores its drivers before it asks the socket at all, so
  one started while a server of this build replays writes to the journal unlocked before it is refused. And the
  commonest path of the upgrade itself: the older server is stopped, and its socket goes first while its drivers end,
  with no lock on the store; a server of this build started then finds no socket and a free lock, takes it, and
  replays while the older one's drivers still write their last records. Nothing is built around any of these: stop
  the older server and wait for it to exit before starting this build (`nexus-server stop`, then its process gone);
  once every server on the machine is of this build, the lock closes all three.
- A process that writes the store's files without `Store::open` (by hand, or a tool reading the journal directly).
- A store shared with another machine in a way no filesystem type shows and the check passes on (a sync tool copying
  the directory, one disk mounted by two machines).
- A copy of the directory: it is another store, with its own lock.

## The fixtures

The store's main format is fixed as bytes that main's own code wrote, not as bytes this build claims main would write:
`tests/store/fixtures/main_store.h`, from `tests/store/fixtures/main_store_fixture.cpp`, which says how to build it
against a worktree of main at 50565c6. The state fixtures main wrote at formats 1 and 5 went with those formats
(2026-12-01); `tests/window/fixtures/busy.state` is at format 7.

`sync_unit` (`state_files`, `link_formats_agree`, `hello_min_peer`), `sync_unit_formats` (`wire_version_old_window_refused`:
formats 0 to 5 refused, in one line naming the window), `link_unit` and `link_e2e_loopback` (a window of no format
refused on a live server), `store_unit_formats`, `durable_unit_kinds` and `link_e2e_older_server` check the rules
above; `sync_unit` `sessions_instance_appended` and `store_unit_instance` check the appended fields both ways.
`wire_unit_nexus_sessions`, `wire_unit_nexus_actions`, `wire_unit_nexus_bus` and `wire_unit_nexus_hello` check this
build and the Hello both ways against a later version (`tests/wire/next`); `sync_unit`
`sessions_unknown_kind_is_a_notice`, `sessions_text_not_utf8` and `sessions_growth_across_a_split_character` check
the unknown kind and the text rule; `format4_read_caps` the two caps at their boundaries; and
`format4_read_fuzz` thousands of damaged diffs (fixed seeds; the sessions diffs carry sign-in flows, a URL among
them, and the actions every kind, a sign-in callback's query among them), each read taken or refused as BadDiff
alone, a refused one leaving the state as it was, a taken one writing back out the same.

## Prompts composed before a stop

A blank slate advances one applied counter per AI, `nexus:stop-generation:<ai>`, including a repeated stop.
`SessionInfo.stop_generation` is that counter plus one. A window copies it to `Action.stop_generation` when it
takes a Send, Queue, TakeQueue or ResolveLimit, before waiting for uploads, a choice, a new session or a reconnect. The next
prompt after this window's own stop uses the next generation while that stop is in flight. A different window
can still make it stale. The server counts but refuses a stale action before it can release any held work.
The generation stays advanced even when the person has prompted again. A refused store write leaves the counter
in memory with a logged retry. Only recorded increments survive a crash. If the store refuses the counter and the
server restarts before the retry, a pre-stop send can be accepted. The volatile witness demonstrates this
by restarting and delivering the earlier send. A guess ahead of the counter is accepted, as can happen when
stopping a merge pass. The window forgets its guess when the stop is acknowledged or cut.

A stale action and its visible refusal notice commit together. For sends and queues the originating link alone
receives the refused action numbers in `SessionsDiff.stale_actions`. The window restores their typed text
to the corresponding draft ahead of any new typing, once per outgoing bubble. Its next submission echoes the
highest seen receipt in `Action.stale_seen`. The server drops acknowledged receipts and clears the list when
the link ends. Receipts are volatile. A disconnected window may get the durable notice without recovering its
draft. The Windows relay translates both fields between link and window numbering.

All four fields read through in format 7. Zero means a legacy peer. An older server skips the stamp and an older
window sends none, so protection across windows requires both ends to be updated. The store uses its existing
counter records. No store format moves. See `StopGeneration.tla` and `hub_cross_window_stop`.

## Moving to schema

These formats are moving onto schema's variable tables (github.com/mas-bandwidth/schema), where every field, enum
value and union arm rides under the hash of its name, so that rules 1 to 3 above hold by construction rather than by
each codec's care. Step 1, the plumbing, is in: `schema/Nexus.schema` mirrors every field above (with the accounts work's
instance and account fields), its generated C++ is checked in under `schema/gen` (the library `nexus_wire`), the
compiler is pinned to one exact commit in `cmake/schema.cmake` (its table wire is pre-release until schema 3.0.0), and
`schema/tables.baseline` refuses an edit that would change what stored bytes mean. CI regenerates the code at the pin
and fails on any difference (`schema-generated`). `wire_unit_versions` proves the requirement: a later version that adds
a field, an enum value and a union arm (`tests/wire/next/NexusNext.schema`) and this one read each other's bytes both
ways. Step 2 is in: the state and the actions are on the tables from format 4 (the hand-written codecs of 1 to 3 stayed
until 2026-12-01, when the floor rose to 6), and the Hello replaces the old floors. The store is next; its record and
snapshot formats above are unchanged.

A rename is `| was = "<first name>"` (schema's §5): the id stays the hash of the first name, so the bytes do not move
and every reader, older or newer, reads the renamed field as before. When nexus called its AIs "AI" (2026-11-25),
`friend_name`, `friends`, `friends_known`, `friends_sent`, the table `Friend` and the values `Friend` and `AddFriend`
became `ai_name`, `ais`, `ais_known`, `ais_sent`, `AI` and `AddAI` this way; `schema/tables.baseline` records each
first name, and `wire_unit_versions` and the fixtures of main's formats read them both ways unchanged.

Encode and decode on the link thread, never the window's frame thread ([the wire benchmark](../tests/sync/wire_bench.cpp), release build, mean of
one): a typical frame's diff (one open entry grown by 120 bytes, 404 bytes) 0.023 ms to encode and 0.002 ms to
decode; a first state of sixteen sessions of sixteen 1 KiB entries (267 KB) 0.18 ms and 0.26 ms; eight 200-byte sends
up 0.023 ms and 0.003 ms. Format 3 is faster per message (0.001 ms for the typical diff), and every one is far inside
a 120 Hz frame's 8.3 ms.


A session may advertise a `catalog` containing the model and effort choices reported by its
harness. An empty catalog means discovery has supplied no choices. `context_epoch` advances
on a server-side clear, so windows discard entries from the previous context even after a
reconnect. The durable journal records this boundary as framed entry kind 4. Snapshots preserve
boundaries. The active transcript and context handoff use entries after the last boundary.

### Explicit enrollment cancellation

`SignInOffer.cancel_supported` is an appended Boolean, false when absent. A client sends `SignInCancel` only for an
owned offer advertising it. The action carries the exact flow ID in `request` and the window claim token in `text`.
The server revalidates both, stops an enrollment before callback verification, and ignores late or foreign requests.
An accepted callback is preserved and may still complete. Older peers skip the capability field and unknown enum
value. Links before the sign-in format carry neither the claim token nor cancellation intent.

Cancellation keeps the enrollment owned and its URL empty until its process exits. Only then is a new unclaimed
offer published, so sign-out cannot race a child that still holds or writes the account credential. An already
received credential is still stored before a later explicit sign-out.

### Session goals

`SessionInfo.goal` and `goal_next_ms` are appended table fields. Empty text means inactive. For a [text reminder](goals.md#the-goal-on-the-server), the deadline is in server wall-clock milliseconds. A native goal has a zero deadline even while its objective is active. Old readers skip them and old writers default to no goal. The store appends optional tag
`0xA4`, a length-prefixed goal string and a uint64 deadline after its existing info extensions, in both framed info
changes and snapshots. Default inactive goals omit the tail, preserving old bytes. Goal and turn admission commit
together. Older servers do not execute goals; downgrading and rewriting a session can discard its unknown goal tail.

For Antigravity vendor-page enrollment, a client advertises `pastes_code` on its sign-in claim. The owning window reads `code_wanted` in its offer and returns `SignInCode` with the flow ID, claim token and masked code in the secret field. These optional fields default to false. They are independent of `cancel_supported` and `SignInCancel`.

For Claude from a window on another machine than its server (an iPhone, an iPad, an Android tablet, a Linux, Windows or Mac window over the tailnet), the offer adds `SignInOffer.paste_url` (bytes, the holder's state alone): the page `claude auth login` prints for a browser that cannot reach its listener (`sync::claudePastePage`). With it, `code_wanted` is set for the holder, and such a window opens `paste_url` in place of `url` and returns the code by the same `SignInCode`; a window on the server's machine opens `url` as before. Older peers read through it (format 5, the number unchanged): an older window ignores the field and binds its gate as before, and a newer window on an older server, which sends no `paste_url`, does the same. One answer reaches the program: the server refuses a code once the redirect was replayed and a redirect once a code went (`models/SignInPaste.tla`, `Listens`).

### Session names

`SessionInfo.name`, `harness_name` and `prompt_name` are appended table fields (read through: no format number moves,
rule 5). `name` is the person's (`/name <words>`; `/name clear` empties it), `harness_name` the harness's own for the
session (the last its driver said with a `name` line, docs/driver-protocol.md, cut as `shortName` cuts; empty when
it said none or said it holds none; `Hub::harnessNamed`), `prompt_name` the short name the server takes once from the person's first prompt that is not a slash command
(`sync/tab_sessions.h` `shortName`). A window shows the first that is not empty (`sessionLabel`). A reader from before
skips them; a writer from before leaves them empty, and the window then names the session from the first prompt it
holds. The store appends an optional tag `0xA9` and three length-prefixed strings (name, harness name, prompt name):
after `0xA5` in a framed SetInfo change, and at the end of the session's snapshot frame (after the native goal
positions). A session with no names writes no tag, so its bytes are as before; an older reader skips the tag as any
trailing extension, and rewriting the session there drops the names (`store_unit_names`).

`Action.opening` (a `bool`, appended: read through, no number moves) marks the prompt a window sends by itself to a
session Command-N made (`ui_text` `session_new_prompt`): the server sends it to the AI as any prompt, keeps no person's
entry of it in the transcript (it goes to the AI only, never on the screen), and takes no `prompt_name` from it, so
the person's first typed prompt names the session. A server from before skips the field, writes its entry as the
person's message and names the session from that prompt; the window then labels the session past it (`sessionLabel`
skips a `prompt_name` and a first prompt that are the configured opening text). A window from before leaves it false.

### Closed sessions

No format number changes for closing a session: the record stays 3/3 and the snapshot 4/4, so every build that reads
today's store reads one with closed sessions, and `nexus-server builds` keeps the same formats line. A closed session
is kept in the store, transcript, queue and driver as they were, and is marked by an optional tag `0xA5` after every
other info extension (after `0xA4`'s goal when there is one), in both a framed SetInfo change and the session's
snapshot frame. A session with no tag is open, so every older store reads as it did. The close is one step: a notice
that says the session was closed, then a SetInfo of the session's info as it is with the tag, and the window's
counter, all or none (`store_unit_closed` pins the record's bytes). A closed session takes no step again
(`server/durable.h` refuses one), no longer counts toward the limit on sessions, and its id is never minted again: the
next id is durable as before (`models/SessionLife.tla`).

The window asks with the action kind `Close` (schema's `ActionKind`, appended), naming the session. A server from
before it reads the kind as None (Unknown), counts it and closes nothing; a link of format 2 or older carries it as a
stop naming session 0, which every server refuses and counts.

Rolling back to a build from before this one: an older reader skips the tag as it skips any trailing extension, so a
closed session reads there as open again, with its transcript, and counts toward that build's limit of 16 as every
session did then; nothing is lost. A SetInfo that build writes to such a session (a settle of its account, say)
carries no tag, so after rolling forward again that session stays open.

### Clean sessions

`SessionInfo.clean` (bool) is an appended table field (read through: no format number moves). The server sets it on a
session it makes and clears it for good once anything but a notice, an AI's entry or a tool's goes into it
(`sync::applyStoredStep`, `sync::keepsClean`: Command-N's opening keeps no entry and the AI's answer to it is no work
of the person's); Command-W
archives a clean session with no question, the same archive as a confirmed one (`sync::archivesWithoutAsking`). A
reader from before skips the field; a writer from before leaves it false, and the window then judges from the entries
it holds. The store appends an optional tag `0xAB` (no payload) after the names (`0xA9`), in a framed SetInfo change
and at the end of the session's snapshot frame. Only the SetInfo that makes a session can set it; a later one keeps it
as held; a step with an append of any kind but an AI's (1), a notice (2) or a tool's (3), or an enqueue, clears it, as does a close, on commit and
on replay alike (`Store::apply`). A session without the tag reads as not clean, so every older store reads as before;
an older reader skips the tag as any trailing extension (`store_unit_clean`, `durable_unit_clean`).

### Archived sessions

An archive (Command-W) is a close the person may undo (Command-L); a `/close` stays final. No format number moves:
the record stays 3/3 and the snapshot 4/4. The store writes an optional tag `0xAC` (the byte left for it beside the
open turn's mail, `0xAA`) and a u64, the time it was archived in milliseconds of the server's wall clock (0: not
known): last of a framed SetInfo change (after `0xA9`'s names and `0xAB`'s clean mark when there are any) and last of
the session's snapshot frame (after the turn mail `0xAA` and ended work `0xAE`, which a build from before it reads
first), and only beside the closed
tag `0xA5`: without it the tag means nothing and is read as no archive (`store_unit_archived` pins the bytes). A
load is one step: a SetInfo of the session's info with neither tag, its driver cleaned (no turn open, nothing
waiting, no continuation or model choice owed), each queued prompt taken, and, when any prompts were not sent, a notice
listing them, then the window's counter, all or none; the id is the session's own, and none
is minted (`models/SessionLife.tla` `Load`).

The wire: `SessionInfo.archived_ms` is an appended field and `Load` an appended `ActionKind` (read through, rule 5;
the action's `session` is the archived session, its `request` the session the window's tab shows, for a refusal to
be said in). A window asks for archived sessions with the server command `nexus-server archived-page <ai> <before>`
(a bootstrap verb, as `history-page`; through the relay on Windows, relay version 3: frames `ArchivedAsk` and
`Archived`), which writes a state's whole diff of up to 20 of the AI's archived sessions with ids below `before` (0:
the newest), each with its info and, when it has no name, its first prompt. A window sends `Load` only for a session
such a page named: an older server has no `archived-page` (the command exits nonzero and the window says the server
lists no archived sessions), so it never reads a `Load`; were one to reach it, it reads the kind as None, counts it
and changes nothing. An older window skips `archived_ms` and never sends a load.

Rolling back to a build from before this one: an older reader skips `0xAC` as any trailing extension and reads the
session by `0xA5` alone: closed, kept whole, never written again, as any closed session there. Rolling forward again
it reads as archived, with its time. A loaded session carries neither tag and reads as open everywhere.
### Attention marks, the window's view and plain-language notices

Appended within format 5 (`schema/Nexus.schema`, `src/sync/attention.h`, `models/Attention.tla`):

- `SessionChange.attention` (`AttentionMark`: `level` NeedsYou (the wire's Unread, 1, was the tab dot's badge: no window
  draws a dot any more (Glenn, 2026-11-29), it is never sent, and a reader reads it as no mark), `reason` Question,
  Finished or Failed (Posted, 1, likewise never sent and read as no reason), `seq` the event that set it, rising within one server's run, and `text`, a short excerpt of at most 200
  bytes). Absent reads level None: no mark. A level or reason a reader does not know reads None (no mark, or a mark of
  no reason). The server keeps marks in memory only: a restart starts with none.
- `SessionsDiff.viewing`: the session the server holds this link's window to view, in that link's state alone
  (`Hub::stateFor`); 0 or absent, none. Never in a state file.
- `ActionKind.View`, with `session` the session the window now views (0: none). The server holds it per window (by
  its `--client` name), clears that session's mark, and forgets it when the window's link ends. A server from before
  it reads the kind as unknown and refuses it alone; a link of format 1 to 3 never carries it (written as a stop
  naming session 0, as the sign-in's kinds are).
- `EntryChange.detail_start` and `StoreEntry.detail_start` (`uint32`): in a Notice, the byte where its technical
  detail starts after its plain sentence (a driver's error, `src/server/driver_messages.h`). Zero or absent: no
  detail. An older window shows the whole text, sentence and detail. The store writes it in a Notice's tail after
  `account_email_end` (written as 0 when only the detail is set); a store reader from before it reads the email
  offset and counts the rest as skipped.

### An AI text that goes on its block

Appended within format 7 (`schema/Nexus.schema`, `src/server/supervisor.h` `Effect::continues`):

- `EntryChange.continues` (`bool`): an AI entry whose text goes on the AI's text block of the AI entry before it. The
  server closes the block still growing where a message is taken into the turn (the message stands below the text
  shown then) and where the text reaches the entry limit; the AI's text after either cut is marked, open and when it
  closes, so that the window draws the pieces as one text, with nothing cut out of a link, a code span, emphasis or a
  code block, where nothing it shows stands between them (hide mode hides the message). Absent reads false: an older
  window draws each piece by itself, as before. The store writes it as one byte, 1, in an AI entry's tail; a store
  reader from before it counts the byte as skipped.


### The removed delivery notice

Builds 1.0.54 and before put a Notice before reply text that reached the server while the person's latest message was
not yet confirmed: "This reply arrived while your latest message was still awaiting confirmation.", "Reply from
background work that began before your message." (and, briefly, "Reply started before delivery of your latest message
was confirmed."). The server writes none of them now (Glenn, 2026-12-07: "I don't want to see this"). Nothing of a
format changes, and everything an older build wrote still reads:

- Such a Notice already in a store is an ordinary Notice entry and loads as one. The shipped client profile hides it on
  read by `transcript_style.hidden_notice_fragments` (`policy/rules/config.json`), the durable history unchanged.
- A swap record from an older server may carry a session's `delivery-status-shown` and `person-waits` flags, last in
  its supervisor lines: they are read and set aside (`src/server/swap_record.cpp` `getSup`), never written again.
- A driver from before it may send `beforePrompt` on a `text`: a field this version does not define, ignored
  (docs/driver-protocol.md).

### A queue in frames

Format 7 (`src/sync/pacer.h`, `src/sync/sessions.cpp` `queueRun`, `models/QueueFrames.tla`). A session's queue holds
any number of prompts (Glenn, 2026-11-30: "There should be no limit of queued messages per-friend."), and mosh carries
a state as one diff whose instruction its receiver decompresses into 4 MiB and refuses past it (`codec::kMaxDiffBytes`).
The server's end of each link (`link::ServerSession`) hands mosh the pacer's step, not the hub's state: when a diff to
the state from any state mosh may diff from (those sent since the acknowledged one) would not fit one frame
(`kFrameDiffBytes`, 4 MiB less 4 KiB for mosh's own fields), the step is the state with each queue cut to a prefix:
what every such state holds already, then the prompts after it, in session order and queue order, while one frame
holds them. Each acknowledgement lets the next prompts through, so a queue of any length reaches a window whole and in
order, each prompt once, over as many frames as it needs (`sync_unit_queue_frames_*`: 10 MiB to a fresh window and to
one that reconnects). Its window shows the prompts it has so far, the oldest first.

- `SessionChange.queue_skip` (`uint64`) and `queue_keep` (`uint64`), on a link of 7 or later: the queue is the
  `queue_keep` prompts the state diffed from holds from its index `queue_skip`, then `queue`. A reader refuses a diff
  that keeps prompts its state does not hold (`BadDiff`, naming them), and a run on a queue the diff says did not
  change.
- A window of 6 or older takes a changed queue whole in every diff, so a queue past one frame cannot reach it: it gets
  the longest prefix that fits, and the server logs once, for that link, which session's queue it holds back and how
  much (`Pacer::problem`). A window of 7 shows it all.
- A state that does not fit one frame even with no queued prompt the window lacks is logged the same way, naming its
  size; it is sent as it is.

### Out of credits

Appended within format 6 (`schema/Nexus.schema`, `src/server/credits.h`, `models/OutOfCredits.tla`):

- `SessionChange.out_of_credits` (`bool`) and `SessionChange.credits_reset_at` (`uint64`): the session's AI is out of
  credits, and when its harness said they come back, in Unix seconds (0: it did not say; sent only while out). Absent
  reads not out: an older server never says it, and its window shows no bubble. An older window skips both and shows
  the red cursor alone. The server holds them in memory only, like the activity, and the store never writes them; a
  state file carries them as a link's state does.
- `SessionChange.credits_account` (`string`, appended after `queue_keep`): the account that ran out, as the bubble
  names it ("Out of credits on <account>"): its configured email, else its label, else its name, resolved by the
  server from its accounts (`Hub::setCredits`); sent only while out. Absent, as a server before it leaves it, the
  bubble says "Out of credits" alone; an older window skips it (schema's read rule) and its bubble says the same. It
  reads through: no format number moves (`sync::kSchemaBuild`). In memory only, like the rest.
- `EntryChange.answer` and `StoreEntry.answer` (`bool`, appended after `detail_start`): a Notice that answers the
  person's own command or act (`/info`, `/usage`, a setting, `/goal`'s status, a refusal; `client/window.star _COMMANDS`),
  which the window's hide mode shows (`Hub::applyMessage`, `Hub::set`). Absent, as an older server leaves it: an
  ordinary notice, which hide mode hides. An older window skips it (schema's read rule) and draws the notice as it
  always did. It reads through: no format number moves (`sync::kSchemaBuild`). The store writes it in a Notice's tail
  as one byte 1 after `detail_start` (written as 0 when only the answer is set); a store reader from before it reads
  the email offset and the detail and counts the byte as skipped.
- `EntryChange.peer` (`bool`, appended after `continues`) and `StoreEntry.peer` (after `answer`): peer talk (docs/peer-talk.md), an
  entry of a turn another AI's bus message opened (the bus message itself, the AI's text and its tool lines), which
  the window's hide mode shows as nothing (`Supervisor::peerTurn`, `Hub::receiveBus`). Absent, as an older
  server leaves it: not peer talk, drawn as it always was. An older window skips it (schema's read rule) and draws the
  entry as it always did. It reads through: no format number moves (`sync::kSchemaBuild`). The store writes it in
  the entry's tail as one byte 1: a tool line's tail is that byte alone, an AI text's is its `continues` byte (0
  or 1) then the byte, and a bus message's is its
  envelope (`bus_prompt`, written empty when only the mark is set) then the byte. A store reader from before it
  counts the byte as skipped. A supervisor's waiting marks are in memory only: after a swap or a restart, a waiting
  bus message opens a turn that shows in full, which claims least.

### Compaction

Appended within format 7 (`schema/Nexus.schema`, docs/compaction.md, `models/Compaction.tla`):

- `SessionChange.compacting` (`bool`, appended after `primary_name`): the session's harness compacts the AI's context
  now; the window shows the "Compacting…" bubble. Absent reads false: an older server never says it, and an older
  window skips it and shows nothing while it runs. The server holds it in memory only (`Hub::setCompacting`), like the
  activity, and the store never writes it; a state file carries it as a link's state does.
- `EntryChange.compaction` (`bool`, appended after `peer`) and `StoreEntry.compaction` (`bool`, appended after
  `peer`): a Notice that records a compaction that ended (the harness's; Nexus's own `/compact` writes no entry since
  2026-12-04, and one stored before then is marked `answer` too); the window draws it as the light blue "Compacted" bubble. Absent: an ordinary notice. An older
  window skips it and draws the notice as the text it carries ("Context compacted."). It reads through: no format
  number moves (`sync::kSchemaBuild`). The store writes it in a Notice's tail as one byte 1 after the answer byte (the
  detail written as 0 and the answer byte as 0 when they are not set); a notice never carries the `peer` byte, so the
  compaction byte is the last of its tail. A store reader from before it reads what it knows and counts the byte as
  skipped.

### An entry's time

Appended to the store's entry (docs/merge.md, `/merge`): `Entry.at_ms` (`store/store.h`), when the entry was stored,
in milliseconds of the server's wall clock; 0 when not known. The hub stamps every entry it commits
(`Hub::storeCommit`); `/merge` orders every merged session's entries by it (`sync/merge.h` `interleave`). It is the last
field of each kind's tail, written only when set, with the fields before it written at their defaults so that it
stands after them: a person's entry's tail is the time alone (u64); an AI text's is its `continues` byte, its `peer`
byte, then the time; a tool line's its `peer` byte, then the time; a bus message's its envelope (written empty when
unset), its `peer` byte, then the time; a notice's its email end, detail start, answer byte and compaction byte, then
the time. An entry of any other kind carries none. A store reader from before it reads what it knows and counts the
time as skipped; an entry from before it reads 0, which `/merge` orders after the entry above it in its own session.
It is the store's alone: the sessions state does not carry it, and the window never sees it. No format number moves.

### Capabilities in the Hello

Appended to the Hello (`schema/Nexus.schema` table `Hello`, `sync::Hello::capabilities`): words separated by single
spaces naming what an end does that an older end of the same proto may not. A server of this build says `merge`
(`sync::kCapMerge`: it carries out `/merge` and `/close all`, docs/merge.md) and `blank-slate` (`sync::kCapBlankSlate`:
it takes a stop whose text is `all`, the blank slate of `/stop all`, docs/policy.md; a window sends that stop only to a
server whose Hello names it, a plain stop of every session of the AI to one known to lack it, and both, the plain
stops first, when it knows no capabilities), and `stop-blank` (`sync::kCapStopBlank`: every plain stop of the person's
is the blank slate too, Glenn, 2026-12-10: "its a blank slate. tabula rasa."; so an archive's own stop says `archive`,
its session's turn alone, and a window sends it so to any server but one known to lack `stop-blank`, which gets the
plain stop as before; an older server refuses the marked stop and counts it, and the archive's close ends the driver
all the same), and `restart-ai` (`sync::kCapRestartAI`: it carries out `/restart`, what the tab's AI runs ended and
its driver started again, docs/continuity.md "Restarting an AI's driver"; a window sends "/restart" only to a
server whose Hello names it, and to one known to lack it says in one line under the prompt to update nexus-server, as
for `merge` below). A window sends either merge command only to a
server whose Hello names `merge`; a server whose Hello lacks it (an older one, which would hand "/merge" to the AI as
a prompt) is told in one line, under the prompt, to update nexus-server, and nothing is sent. A link that does not
read the server's Hello (the native window's relay) knows no capabilities, and the window then sends the command and
lets the server answer. It reads through (rule 5): an older reader skips and counts it; absent reads empty, which
claims least. `sync::kSchemaBuild` moved with it; no format number moved.


### The client UI bundle

Appended to the Hello and to the sessions diff (sync/ui_bundle.h; docs/ui-configuration.md "The UI comes from the
server"): a window that takes the server's client policy bundle names `ui-bundle` (`sync::kCapUiBundle`) among its
Hello's capabilities and says its own bundle's stamp in `Hello.ui_bundle` (empty: it has no bundle file); a server's
Hello names neither. The server's state for that window's link then carries `SessionsDiff.ui_bundle_stamp` and
`ui_bundle` (its bytes, as `*bytes`, never rewritten as text), in a diff only where the stamp changed from the state
diffed from, once the server's stamp differs from the Hello's and from then on for the link's life. A reader
recomputes the stamp from the bytes and refuses a diff whose stamp they do not make, as a malformed one. All read
through, and no number moves: an older server skips the Hello's field and sends nothing, and an older window states no
capability, so its link carries nothing (were it sent, it would skip both fields). Each keeps the window on its own
file. `sync_unit_ui_bundle` tests the diff and the Hello.
