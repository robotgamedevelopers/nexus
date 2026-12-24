# What v1.0.80 itself writes

The files here were written by v1.0.80's own code, never by hand, for the made-up state of `importer_v1_fixture.h`
(`make_v1_whole`). `importer_recorded_test.cpp` holds the fixtures to them. v2 compiles none of v1's files: `record_store.cpp` is
built apart, on a bench, by the command in its head, and only its output is kept. No real name, text or store is in them.

| file | writer (v1.0.80) |
|---|---|
| `store.snapshot`, `store.log` | `src/store/store.cpp` (`Store::commit`, `encode_snapshot`), `src/store/journal.cpp`; the keys of duty and own work `src/sync/ledger.cpp:105,133`; the prompt of a message `src/sync/bus_envelope.cpp` `busPrompt` |
| `notes` | `src/sync/notes.cpp` `encodeNotes` |
| `credits` | `src/server/credits_book.h` `CreditsBook::text` |

## `hub/`: a whole server directory

`hub/v1` is what v1.0.80's own `Drivers`, `Supervisor`, `Hub`, `Store` and `NoteStore` leave behind, driven by `record_hub.cpp`
through five vendors' stand-in drivers (v1's own test rig, `tests/server/drivers_swap_rig.h`); `hub/sent.tsv` is what was sent
in it: id, sender, its session, recipient, when, what became of it, what it answers, subject, body (`\n` for a new line). Six AIs
with instances, one of them then taken off the roster, 13 tabs on 11 accounts, every state of mail (`returned` too,
`Hub::returnCutMail`), notes with a file, timers, duty, own work, a conversation cleared, tabs archived.
`importer_v1_hub_test.cpp` imports it and holds each message to `sent.tsv`.

`hub` is a server that died (its store is what a kill or a loss of power leaves: turns open, drivers nobody saw end).
`hub_stopped` is the same one stopped in the ordinary way, `Server::endDrivers`, which is what the switch does.

What this proves and what it does not: `record_store.cpp` hands v1's store a state made by hand, so it shows how v1 writes a
state and not that v1 reaches it. `record_hub.cpp` reaches its states by v1's own steps. In `sent.tsv` the state `moved` is a
message that waited in the driver of a tab that was then archived: v1 has it as delivered, and gives it to nobody.

How it was made, on a Linux machine with this repository and clang:

    git worktree add --detach v1tree v1.0.80
    cp app/migration/tests/v1_recorded/record_hub.cpp v1tree/tests/server/drivers_swap_test.cpp   # its target has what is needed
    cmake -S v1tree -B v1 -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
    ninja -C v1 drivers_swap_test
    ORDINARY_STOP=1 v1/tests/server/drivers_swap_test /tmp/stopped
    v1/tests/server/drivers_swap_test /tmp/garden          # and `... /tmp/garden 88` for one of the size of a real one

The note store draws its epoch, and the bus each message's mark, at random: another run differs in those.
