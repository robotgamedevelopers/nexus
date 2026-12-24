# v1 parity fixture: nexus_bus_status who, status, delivery, pending, scheduled, cancel

What v1 (release v1.0.80, `6f6b54693`) answers for these `nexus_bus_status` actions, byte for byte, for v2 to match. Every
expected answer in `expected/` was written by v1's own code, not typed by hand: `gen_v1_who_fixture.cpp`
runs `sync::Hub::busStatus` (src/sync/hub.cpp) and the notes functions `sync::scheduledText` and
`sync::cancelWake` (src/sync/notes.cpp) on invented data with a fixed clock. It was first built from
e7a726da4, whose v1 tree is main 01058c7a, and built again on 2026-12-24 on captain-ci from the v1 tree on v2, whose
`src/sync`, `src/store` and `src/server` are v1.0.80's: two runs, both byte for byte the files in `expected/`. No case is
stalled and no message is held in a running turn, the two states v1.0.80 added to these actions (below).

All data is synthetic. Nexus AIs: ada, bo, cy, dee, eli (roster), fay, gus (credits). Outside nexus:
ember, bo-code. Accounts: acct-*. Session ids are small integers. The clock starts at
1796000000000 ms (2026-11-30T00:53:20Z).

## Files

- `expected/<case>.out`: the answer's exact bytes. Fields are separated by TAB (0x09) and lines by
  LF. No trailing newline is added, and an empty file means an empty answer.
- `expected/cases.tsv` has one row per case. The columns are `case`, `caller_ai`, `caller_session`,
  `hub_action` and `mcp_arguments`. `hub_action` is the line the v1 driver sends the server (see
  `status_line` in drivers/rpc/nexus_rpc/bus_tool.py). In `hub_action`, a tab in a status text shows
  as a space, and a long text shows shortened. `mcp_arguments` are the tool's arguments as an AI
  gives them. `"x"*300` is shorthand for 300 x's, not JSON.
- `gen_v1_who_fixture.cpp` is the generator. Regenerate with it, and diff to check.

## How v1 serves these actions (what v2 must keep)

- The MCP tool turns arguments into one action line: `who`, `who <name>` (where `name` may be
  `live` or `offline`), `status [open|busy|clear] [text <words>]`, `delivery <nx-id>` and
  `pending`. `scheduled` and `cancel` take `id`.
- An empty answer from the server becomes a tool error with the text `Bus status unavailable.` (see
  the BusQuery branch in src/server/drivers.cpp). For example, `status-invalid` is empty because v1's
  tool refuses `status maybe` before the server sees it.
- A refused cancel is a tool error carrying sync::cancelWake's reason. The fixture writes it with an
  `ERROR: ` prefix; the prefix is the fixture's, not v1's. A successful cancel answers
  `Cancelled <id>.`
- `who-all-waiting-wake` adds the `waiting until` overlay that Drivers puts on `who`. Its logic is
  copied from drivers.cpp into `driversWho()` in the generator. Take an AI's own line whose state
  is idle, working, configured or down. If none of that AI's sessions shows activity and it has a
  pending one-shot wake it set for itself, the line becomes `<name>\twaiting\tuntil <YYYY-MM-DD HH:MM UTC>`.
  Every field after the state is kept.

## who line grammar (src/sync/hub.cpp busStatus and friends())

First line: `As of <YYYY-MM-DDTHH:MM:SSZ>`. An unknown name gives a single line with no `As of`.

Online AIs come first, then offline AIs. The order is stable: ais.json order within each group.

- Online: `<name>\t<working|idle|stopped>\tpips <n>[\tfor <s>s][\tblocked on prompt][\t<presence>]`
- v1.0.80 adds the state `stalled` (86902f63b): `<name>\tstalled\tpips <n>[\tfor <s>s]\t<quiet since|not taken in since> <time>\tunconsumed <n>…`
  (v1.0.80 `src/sync/hub.cpp:1101-1103`). No case here is stalled (the generator never calls `setStalled`).
- Offline: `<name>\toffline\t<why>\t<last online <time>|not online since this server started <time>>[\tstopped][\tblocked on prompt][\t<presence>]`
- `<presence>` appears only when the AI is not plainly on duty. Its form is
  `<on duty|available|off duty>[ until <time>| (said until <time>)][ ("<note>")]`.
- The offline `<why>` is one of:
  - `never started`
  - `driver down since <time>[: <cause>][ (0% credits left)]`, or `driver down` when the time is unknown
  - `signed out of <account email|label|name>` (not exercised here)
  - `out of credits, back <YYYY-MM-DD HH:MM UTC | no reset time known>`
  - `0% credits left (<window list>)`
- Child lines follow their AI's line. Sessions come in the order they were opened, with one line
  per label in first-seen order:
  - `<name>\tchild\t<label>[ (<n> running)]\tin nexus-<name>-<sid>`
  - `<name>\tchild\tunlabelled\tin …`
  - `<name>\tchild\t<n> unlabelled: background programs, or sub-agents their harness gave no label\tin …`
  - The primary conversation has no `\tin …` part.
- AIs outside nexus come last. These are the caller's bus roster minus this nexus's AIs, in set
  order, and `who live` and `who offline` leave them out. Each is
  `<name>\toutside nexus[; nexus holds no status for it]` (the bracketed part only with a name), plus
  `\t<ai>'s own session outside nexus` for a name of the form `<ai>-code`.
- With a name, the AI's head line is followed by these lines, in this order:
  - `stopped` (only when stopped)
  - `goal`
  - `model` / `effort`
  - one `session` line per open tab: `<addr>\t<title>\tmodel …\teffort …\tpip <blue|grey|red>[ since <time>][: <why>]`
  - `account` / `credits`
  - `tool` [`for <s>s`]
  - `waiting`
  - `restarts today`
  - `last driver end`
  - `says` / taking
  - `seat`
  - `sub-agents`
  - up to 5 `from you` lines, shown only to the sender
  - its child lines
- If nothing is left after `who live` or `who offline` filters the roster, the line after `As of` is
  `No nexus AI is online.` or `No nexus AI is offline.`

- `pending` is `Waiting <n>[ (<k> in driver[, oldest <age>])]`. After it comes one line per message, `Nexus message from <ai> (id <nx-id>)  <subject>[  (held in the driver[, <age>])]`, up to 100, then `Showing the first 100.` if there are more. Here the stub driver keeps no waiting prompts, so `pending-ada` reads `Waiting 0`. `pending-held-in-driver` passes the mail as held, the way Drivers does.

## Not exercised here (wording from source, for v2 to keep)

- `delivery` has other stages besides the one captured (`QUEUED at …: given to <ai>'s driver, for
  its next turn.`):
  - `DELIVERED <t>: <ai> was given it in a turn.`
  - `QUEUED since <sent>: nexus holds it. <reason | It goes to <ai> now.>`
  - v1.0.80 (9aa0d3be4): `WRITTEN <t> into <ai>'s running turn, but <ai>'s harness has not taken it in …` for a
    message written into a running turn its harness has not taken in, and a held count added to the `QUEUED … given`
    line while such messages wait (v1.0.80 `src/sync/hub.cpp:2314-2318`, `:2333-2336`). No case here holds one.
  - suffixes ` STOPPED: …`, ` A restart of nexus cut the turn …` and ` WAKE FAILED <t>: …`
  - `RETURNED: <ai> is no longer an AI of this nexus, …`

  All of these are in Hub::busDelivery and Hub::returnedLine.
- `signed out of …` needs a sign-in provider, and `blocked on prompt` needs a claimed prompt. Both
  need machinery the fixture does not stand up. Their formats are in the grammar above.

## Regenerate

This must not run on the Studio. Use a fleet bench with a v1 build: configure with
`-DNEXUS_V1_LEGACY=ON -DNEXUS_LINK=OFF -DNEXUS_WINDOW=OFF`, clang (Prax does not build with gcc) and cargo on PATH. On
the bench only, add this to tests/store/CMakeLists.txt:

    add_executable(gen_v1_who_fixture ${CMAKE_SOURCE_DIR}/tests/fixtures/v1-parity/who/gen_v1_who_fixture.cpp)
    target_link_libraries(gen_v1_who_fixture PRIVATE nexus_durable)

Then build and diff:

    ninja -j4 gen_v1_who_fixture && mkdir out && ./tests/store/gen_v1_who_fixture out && diff -r out <this dir>/expected

Two runs gave identical output, so the generator is deterministic.
