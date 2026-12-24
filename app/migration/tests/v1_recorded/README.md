# What v1.0.80 itself writes

The files here were written by v1.0.80's own code, never by hand, for the made-up state of `importer_v1_fixture.h`
(`make_v1_whole`). `importer_recorded_test.cpp` holds the fixtures to them. v2 compiles none of v1's files: `record_store.cpp` is
built apart, on a bench, by the command in its head, and only its output is kept. No real name, text or store is in them.

| file | writer (v1.0.80) |
|---|---|
| `store.snapshot`, `store.log` | `src/store/store.cpp` (`Store::commit`, `encode_snapshot`), `src/store/journal.cpp`; the keys of duty and own work `src/sync/ledger.cpp:105,133`; the prompt of a message `src/sync/bus_envelope.cpp` `busPrompt` |
| `notes` | `src/sync/notes.cpp` `encodeNotes` |
| `credits` | `src/server/credits_book.h` `CreditsBook::text` |
