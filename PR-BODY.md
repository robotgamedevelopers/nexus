A bad roster entry is set aside and the server still opens.

## What v1 does

v1.0.80 still starts when the committed roster files do not read. In src/server/server.cpp, that path prints that the committed accounts and AIs do not read, so the server holds none until a later config reload applies good ones. v1 does not keep the good entries. It holds none of the roster. (If the process is adopting, that same unreadable roster stops the start, because there is no AI list to hold the adopted work to.)

## What v2 does now

UnifiedServerEngine::open no longer closes because one roster mistake failed fill_roster_from_config. A separate open-path function, decide_open_roster in app/engine/roster_aside.cpp, reads the two file texts. parse_v1_accounts_json, parse_v1_ais_json, and validate_v1_registry are unchanged and stay strict for migration.

Given the two file texts:

- A file that is not a JSON object is named in one stderr notice and that file's list is empty. Open still succeeds.
- An account object that is not usable (bad name, bad provider, bad label or email, duplicate exact name) is named and skipped. The other accounts stay.
- Two accounts whose canonical_vault_secret_name(..., "verified-claude.json") collide: the first is kept, the later one is set aside, and the notice names both. Neither line is deleted from the file.
- An AI that is not a seat ("recovery", "a.b", any other name the vault or the bus will not seat), a duplicate, or a harness name in a mixed roster is named and skipped. create_seat_identity is not called for a set-aside name.
- admin is true only when that entry's admin field is the JSON boolean true. A missing field, false, a string, or a number is not admin. A non-bool admin field is noticed. Admin is never copied onto a different AI. If the only admin entry is set aside, nobody is admin.
- No admin among the kept AIs: open succeeds, the admin name is empty, every is_admin is false, and one notice says no AI is marked admin and none was made admin.
- An empty kept roster still succeeds.
- An AI that linked only to a set-aside account stays, without that account.
- The function does not write accounts.json or ais.json. One file missing, and an unsafe owner or mas_owner, still fail closed. Both files absent still returns an empty roster with files_present false.

Notices go to stderr and are returned on the decision so tests can read them. A line that names an entry also goes into the admin conversation, below. For example: nexus-server: ais.json: the AI "recovery" is set aside (seat name reserved); the other AIs stay.

## Mixed names

An AI named claude stops open only in the mixed roster, and this change does not stop open there either: claude is set aside and the named AI stays. A roster of only harness names (claude, codex, gemini, antigravity, opencode) does not hit that refusal. The only-harness case is not turned into a refusal. The test that loads only claude, with admin true, expects claude kept and no notices.

## Tests

The new tests are in app/engine/roster_aside_test.cpp. They were written red against a fail-closed decide_open_roster (commit 0140899d5bc0d6ecdcd684fa7ec80206c4119968) and left strict. They were not run here. Each one would catch the following:

- One bad account object beside a good account, with admin AI ada. Would catch open failing, the good account or ada being dropped, ada losing admin, the bad name being seated, or either file's bytes changing.
- ais.json is "{". Would catch open failing, an AI being loaded from that file, the good account being dropped, or the file bytes changing.
- No AI has admin true. Would catch open failing, or any seat being made admin.
- ada with admin false, and recovery with admin true. Would catch recovery being seated, or ada being made admin because recovery said admin.
- ada with admin false, and "a.b" with admin true. Would catch "a.b" being seated, or ada being made admin from that entry.
- ada with admin true, and claude with admin false. Would catch the mixed roster still refusing open, claude staying, or ada losing admin.
- Only claude, with admin true. Would catch an only-harness roster being refused or claude being set aside.
- Accounts "Main" and "main". Would catch both being refused, the later name being kept, the first being dropped, or a notice that does not name both. ada linked only to "main" stays, with no account.
- AI ada with "admin": "yes", and sibling pat with admin false. The owner in that file is "solo", so both seats remain (an owner named pat would set the seat pat aside). Would catch the string making ada admin, or that admin being copied onto pat.

app/engine/engine_bridge_test.cpp now expects open to succeed for an ais.json of "{", for a roster whose only AI has admin false, and for an empty ais array. The empty-array case is the same rule as an empty kept roster: open succeeds and no AI seat is created. Those checks were not weakened in the new test.

tests/v2_full_stack_e2e_test.cpp dry-run of a roster with no admin used to come back Refused only because load_configured_roster failed. The importer still does not require an admin. That dry run is now expected to succeed and to write nothing.

## Where the person sees an aside

stderr still gets every notice from decide_open_roster. The lines that name the file and the entry are also appended, one call each, with drivers::DriverSessionManager::append_mid_turn_notice. That is the conversation transcript. One session is told: the session the window shows first. A saved l6-roster-selection.bin names it when that session still belongs to a kept AI. With no saved conversation, it is the primary session of the first AI tab (the primary: record, in tab-order.txt order when that file names the AIs). A driver session that is not that one is not told. This runs at the end of open and at the end of a successful reload_configured_roster, and when a session is created later. A line already shown this open is not told again. A line that does not name an entry (the whole file, a top-level field, or "no AI is marked admin") stays on stderr only.

ProblemLines, the window sentence under a conversation, is not in this tree. It lives on rowan/port-line-4. It is not ported, and there is no new widget. UnifiedWindowEngine::prompt_notice only reaches the window shell. The server open path does not have that shell.

This is not a whole-file refusal. v1's config reload says "refused:" and that nothing was applied. An aside does not say that.

scripts/views/ai_readiness.star is the standing card for an AI that cannot run. Where v1 said to run `nexus-server config reload`, those words say "and restart nexus." This change does not use that card and does not mark a good AI not-ready.

## Empty kept roster

reload_configured_roster already demotes a non-server vault admin who is no longer in the kept roster. open used to skip that loop when the kept list was empty, and seat_is_admin then trusted the vault bit for the same reason. Both files present and nobody kept now demotes every non-server vault admin, and seat_is_admin returns false. Both files absent is not that case: open does not demote, and seat_is_admin still uses the vault bit.

A mended file is read again by reload_configured_roster or the next open. A set-aside entry that is valid again is seated. Admin is boolean true on that entry only. A bad admin entry does not make a different AI admin. Conversations that already exist are not deleted and not rewritten. The JSON files are not deleted by this path.

## Tests for the aside and an empty kept roster

The new checks are in app/engine/roster_aside_test.cpp. They were written against the previous open, which does not call append_mid_turn_notice and does not demote when the kept list is empty (commit 137a5c917788017c63c583382381d7a16056a52f). They were not run here.

- ada kept as admin, bee set aside for memory "not-a-path". driver-launch.json names a stand-in program so open provisions ada's primary driver session. The aside sentence must be in that session's transcript via drivers(), not only in decision.notices. Mending bee and calling reload_configured_roster seats bee, not as admin. ada stays admin. The transcript is unchanged text for text. The JSON files are the bytes the test wrote.
- ada was admin. The next ais.json sets ada and bee aside (bee's own admin field is boolean true, and the entry is still bad). No AI is kept. After open, ada's vault seat is not admin and seat_is_admin("ada") is false. bee is not admin. The JSON files are not deleted. Writing ada back as a valid entry with admin boolean true and reloading seats ada as admin again. bee is not made admin. The conversation that already existed is unchanged.
- Both files absent: the test opens with the files so ada is a vault admin, then removes both files and opens again. ada stays admin and seat_is_admin("ada") stays true. The harness can build that admin; it does not need a vault admin that never had the files.

## Model

app/engine/models/RosterAside.tla with RosterAside.cfg (Mode "aside") and witnesses/WRosterAsidePromote.cfg (Mode "promote"). Each entry is kept or set aside. "recovery" and "ab" (standing for "a.b") are set aside. "claude" is set aside only when a non-harness name is also present; a roster of only "claude" keeps claude. Admin in the aside mode comes only from an explicit true on a kept entry. Invariant NoBorrowedAdmin: no seat is admin unless its own kept entry said admin true. Invariant AsideNotLive: a set-aside name is not in the live list. The promote witness copies a set-aside entry's admin onto ada and must violate NoBorrowedAdmin.

TLC was not run. `command -v tlc` is empty, TLA2TOOLS_JAR is unset, and no tla2tools jar is on PATH.

## Bench

Not reached. /srv/ns-shared/nxb is not on this machine, so `nxb 16 v2p sync jo-aside johnny/v2-open-aside` and `v2p test jo-aside -R 'roster_aside|engine_bridge'` were not run. Nothing was compiled on the Studio, and no CI machine was contacted. The tests were not executed, so there is no pass result for them.

## Head

Branch johnny/v2-open-aside. The failing tests are 137a5c917788017c63c583382381d7a16056a52f. The delivery and the empty-roster demotion are the commit after that one.

## How often the person sees a line

One session gets each aside line once per open, and that session is the one the window shows first (the saved selection, or else the primary session of the first AI tab). A later tab does not get it. A reload that finds the same lines adds nothing. A reload that finds a new line adds that line once. At 359b14fe2 the line went to every admin session, and a new session made it run again, so a new tab received it. An unchanged reload did not add a second copy to a session that already had the exact text.
