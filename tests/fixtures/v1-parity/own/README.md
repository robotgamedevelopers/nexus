# v1 parity fixture: `nexus_own` and the ended-work notice (card `own`)

v1's behaviour as data, from release v1.0.80 (`6f6b54693`). `cases.json` is the contract; `gen_cases.py` is how it
was written (`python3 -I gen_cases.py > cases.json`). The behaviour test that drives v2 with it is
`tests/behaviour/v1-parity/own/`.

Line numbers cited here are main `01058c7a`'s (v1.0.73), where the cases were first written; the cited code gives the
same answers at release v1.0.80 (`6f6b54693`), against which the fixture was checked again on 2026-12-22.

Synthetic data only: two invented AIs (`wren`, `pike`), conversations `7`, `8`, `9`, invented hosts and processes, and
a fixed wall clock, `clock_ms` 1797336000000 = 2026-12-15T12:00:00Z.

v1 PRs: the ledger and `nexus_own` (#597, "Coming back", `22b5c01b2`); ended-work notices (#1015, #1072); `nexus_own
release ended-work-<n>` (#1168, `bddd49889`, rough edge 25). Docs: `docs/coming-back.md` lines 42-58 and 228-262.

## Format of `cases.json`

- `scenarios`: each a fresh server, its `steps` in order. A step is one of
  - `{"clock_ms": n}`: the wall clock from here on;
  - `{"as", "session", "call", "expect"}`: AI `as`, in conversation `session`, calls `nexus_own` with arguments
    `call`. `expect.isError` is always compared. `expect.text` is the whole answer, exact; `text_any_of` is a list of
    answers v1 gave (its two harness drivers word their own checks differently); `contains` is a list of parts the
    answer must hold. No text means v1's harness refused it against the tool's schema before nexus saw it: only
    `isError` is v1's, the words are the harness's;
  - `{"restart": true}`: the server starts again over the same state;
  - `{"plant_ended_work": {...}}`: a notice of ended work waits for conversation `session` of AI `as`, as a driver's
    end leaves it: its id `notice`, its `lines` as sent, newer evidence seen while it was in flight (`later`), and the
    conversation's `next_turn` (the id of the notice that evidence becomes on release);
  - `{"tools_list": {...}}`: `tools/list` serves `nexus_own` with this description and input schema.
- `notices`: the block that opens the AI's next prompt (`Supervisor::endedWorkBlock`), `block` exact for v1's id
  `notice` and `repeat` (0 first time, 1 after a server restart, 2 after its driver ended before confirming it);
  `lines` its lines as v1 words them; `structured` the same lines as v2's `app/jobs` `EndedWorkLine` takes them (label,
  pid, outcome, Unix seconds), where v2 has a form for them.

The context every `list` answer assumes: the AI's only conversations are the ones named in the scenario; no messages
wait for it or from it; no friend is unavailable; it never set a presence (so `Your presence: on duty.`). Those parts of
the ledger belong to other cards (`duty`, the bus, who); here they are absent.

## Cases and their source (paths and lines at `01058c7a`, the same at v1.0.80)

| Scenario | What it pins | Source |
|---|---|---|
| tool-schema | description and input schema (enum, id and until patterns, byte-free length bounds) | `drivers/rpc/nexus_rpc/tools.json:295-332` |
| list-empty | `[nexus: your ledger]`, `Nothing is in flight.`, presence line | `src/sync/hub.cpp:6327-6340`; `src/sync/ledger.cpp:239-317`, `ledger.h:144` |
| declare-minimal-then-list | receipt wording; list line, "To stop: not given", "unknown to nexus" | `src/sync/hub.cpp:6341-6376`; `src/sync/ledger.cpp:281-294` |
| declare-full-relative-until | `+90m`; "your next turn asks you about it"; until, at until and past it ("past its until time") | `src/sync/hub.cpp:6350-6375`; `src/sync/ledger.cpp:157-209,281-294` |
| declare-absolute-until | UTC until | `src/sync/ledger.cpp:157-185` |
| until-bounds | 7-day cap on relative (`+168h`, `+10080m` pass; `+169h`, `+10081m`, `+999999h` refused); not after now refused; invalid dates (29 Feb 2027, month 13, hour 24); absolute has no cap; schema-refused forms | `src/sync/ledger.cpp:157-185`; `src/sync/hub.cpp:6351-6358` |
| what-bounds | 200 bytes not characters; blank, tab, newline, DEL refused | `src/sync/hub.cpp:6342-6345`; `src/sync/ledger.cpp:201-209`; `ledger.h:56` |
| how-to-stop-bounds | 400 bytes; one line; blank refused | `src/sync/hub.cpp:6346-6349`; `ledger.h:57` |
| field-pairing | what only with declare, id only with release; wrong action, types, extra keys | `drivers/claude/src/bus-sender.ts:103-111`; `drivers/rpc/nexus_rpc/bus_tool.py:203-221`, `driver.py:1117-1126` |
| release-own | "Released own-1: ...", second release an answer not an error, unknown id, ids never reused | `src/sync/hub.cpp:6377-6395`; `tests/store/durable_test.cpp:2265-2267` |
| per-ai-ids | each AI numbers from own-1; never sees or releases another's | `src/sync/hub.cpp:6359-6367,6382`; `src/sync/ledger.cpp:101-120` |
| any-conversation-of-the-ai | declared in one conversation, listed and released from another | `docs/coming-back.md:56-58`; `src/sync/hub.cpp:6079-6087` |
| cap-32 | 32 held; refusal wording; the next id counts released ones (own-33) | `src/sync/hub.cpp:6359-6367`; `ledger.h:59` |
| survives-restart | kept across a restart, numbering kept | `src/sync/ledger.h:5-11`; `docs/coming-back.md:56-58` |
| release-ended-work-none | "No notice ended-work-5 of yours waits. ..."; schema-refused ids | `src/server/drivers.cpp:2563-2586,2691-2702` |
| release-ended-work | list block, release answer with every line, wrong id, second release | `src/sync/hub.cpp:6327-6339`; `src/server/drivers.cpp:2563-2586`; `src/server/supervisor.cpp:2804-2816`; `src/sync/ledger.cpp:275-278` |
| ended-work-with-newer-evidence | update shown over the line it supersedes; release gives the lines as sent; the evidence becomes the next notice | `src/sync/ledger.cpp:219-232`; `src/server/supervisor.cpp:2752-2816` |
| ended-work-shared-number | two conversations of one AI with the same notice id both released, in conversation order; another AI's untouched | `src/server/drivers.cpp:2563-2586` |
| ended-work-and-declared | ended-work part before "What you left running" | `src/sync/ledger.cpp:275-296` |

| Notice | What it pins | Source |
|---|---|---|
| fresh | head, tail, "- " lines: asked/outcome unknown, finished on its own, left running | `src/server/supervisor.cpp:2818-2829`; `src/server/driver_jobs.cpp:106-123` |
| ended-seen | "ended: ... and it was gone at ..." | `src/server/drivers.cpp:556-566` |
| repeated-after-restart | "possibly repeated (nexus restarted before it was confirmed)" | `src/server/supervisor.cpp:197-200,2822-2823` |
| repeated-after-driver-end | "possibly repeated (its driver ended before it was confirmed)" | `src/server/supervisor.cpp:1859-1861,2822-2824` |
| driver-no-server-saw-end | the crash line | `src/server/supervisor.cpp:197-207` |
| sub-agent | named and unnamed sub-agents of the harness | `src/server/supervisor.cpp:1840-1859` |
| overflow-16 | 16 lines kept, the oldest counted in a first line | `src/server/supervisor.cpp:2752-2771`; `src/server/supervisor.h:137` |

Counts: 19 scenarios (196 steps, 133 of them `nexus_own` calls) and 7 notices: 26 cases.

## Decisions

- **Driver wording.** Where v1's two harness drivers refuse a call before the server sees it, both wordings are
  accepted (`text_any_of`); where the harness's schema validation refuses it, only `isError` is pinned.
- **Left out, v1 is not one behaviour.** `until` or `how_to_stop` with `list` or `release`: the RPC drivers refuse it,
  the Claude driver passes it and the server ignores it. Not a case until one is chosen.
- **Left out, not this surface.** The return summary (a turn's prompt prefix, `Hub::returnSummary`), the pip held blue
  by a declaration, and the blank slate that drops every declaration: other cards (`notices`, `stop`). The rest of the
  ledger (mail waiting and sent, other conversations, presence other than on duty, unavailable friends): other cards.
- **Notice ids.** v1's notice id is its conversation's turn number. The `notices` cases compare the block exactly
  with the id v2 gives in place of v1's; the `scenarios` plant v1's id and expect it back in `list` and `release`.
- **Ordering quirk, not pinned.** v1 sorts declarations by declared time then id as text, so two made in the same
  millisecond list `own-10` before `own-2`. The cases advance the clock between declarations instead.
