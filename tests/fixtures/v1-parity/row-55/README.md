# v1 parity fixture: PORTS row 55, an entry's stored time (`at_ms`)

Row: PORTS 55 (docs: the sync's PORTS.md) | v1 1.0.59 | aa0bcece4 (inside #1209) | "Every store entry keeps when it was
stored (`at_ms`), stamped by the hub, so `/merge` can order sessions' entries by time" | v2 home A2 `app/store`
(entries live in kind `session_transcript`, `app/sync/session_cursor.{h,cpp}`; v1 stores are read by
`app/migration/v1_parsers.cpp`) | done check: two entries read back with increasing `at_ms`; a 1.0 store without it
still loads.

Everything here is synthetic (invented AI names `wren`, `moss`, `ada@example.invalid`, invented times).

## Source (main 01058c7a, the same at v1.0.80, `6f6b54693`; introduced by aa0bcece4)

- `src/store/store.h:87-89`: `Entry.at_ms`, ms of the server's wall clock, 0 when not known.
- `src/store/store.cpp:18-58` (`put_entry`): `at_ms` is the last field of each kind's tail, written only when non-zero,
  the fields before it written at their defaults so it stands after them:
  person (0): u64 alone; AI (1): `continues` u8, `peer` u8, u64; notice (2): email end u32, detail start u32,
  answer u8, compaction u8, u64; tool (3): `peer` u8, u64; bus (5): envelope str, `peer` u8, u64; other kinds: none.
- `src/store/store.cpp:61-90` (`get_entry`): kinds 0-3 and 5 read a trailing u64 when bytes remain; an older frame
  reads 0; anything after is counted as skipped (an older reader skips the time the same way).
- `src/store/codec.cpp:40-75`: little-endian; a string or byte run is a u32 length then its bytes; an entry is a
  length-prefixed frame.
- `src/store/store.h:69-70`: record format 3, reader 3 (unchanged by this row: "No format number moves").
- `src/sync/hub.cpp` `Hub::storeCommit` (line 3214): every commit stamps each entry whose `atMs` is 0 with
  the hub clock (`goalClock_()`), one stamp per commit; an already-stamped entry keeps its time; a zero clock stamps
  nothing.
- `src/sync/hub.cpp:150-170` (`applyStoredChange`) and `src/server/durable.cpp:95-106`: the per-entry times are kept beside the
  transcript (`entryMs`), cleared with it by a Cleared entry.
- `docs/formats.md` "An entry's time" (main): the same rules in prose; the sessions state and the window never see it.

## Files

- `entries.tsv`: 16 cases, one v1 entry each: its fields, `at_ms_written` (the field set before `put_entry`),
  `at_ms_read` (what `get_entry` reads back) and `frame_hex` (the entry frame's bytes, without the u32 frame length,
  exactly as v1 writes them). Cases: every kind with and without a time, the default-filled tails (AI 00 00, tool 00,
  bus empty envelope + 00, notice 0/0/0/0), an open (unclosed) AI entry, a kind-4 entry whose set time is never written
  (reads 0), and entries from before 1.0.59 (no time). The first two (`person_timed` T0, `ai_timed` T1 > T0) are the
  done check's two entries.
- `synced-transcript-pre-at-ms.hex`: v2's own `session_transcript` record as written at 2542e007f
  (`app/sync/session_cursor.cpp:1276-1294`, version byte 1, session 7, two sealed entries): the "older store" that
  must still load after v2 adds the stamp.
- `gen_fixture.py`: regenerates both (`python3 -I gen_fixture.py <this dir>`); its `put_entry` is a line-for-line
  transcription of v1's, and `src/store/store.cpp` is the same at v1.0.80. Run again on 2026-12-22 (hulk), it wrote both files byte
  for byte the same.

Driven by `tests/behaviour/v1-parity/row-55/row55_entry_time_test.cpp`.
