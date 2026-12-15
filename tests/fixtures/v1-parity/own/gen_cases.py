#!/usr/bin/env python3
"""Writes cases.json: v1's nexus_own behaviour as data (see README.md for the main source lines of each case).

cases.json is the contract; this script is how it was written, so the strings are built once from the v1 formats
(src/sync/ledger.cpp renderLedger, src/sync/hub.cpp Hub::ledgerAsk, src/server/drivers.cpp Drivers::releaseEndedWork,
src/server/supervisor.cpp Supervisor::endedWorkBlock). Synthetic data only: invented AIs (wren, pike), sessions and times.
Run: python3 -I gen_cases.py > cases.json
"""
import datetime
import json

T0 = 1797336000000  # 2026-12-15T12:00:00Z, the fixture's wall clock (Unix ms)
MIN, HOUR = 60_000, 3_600_000


def utc(ms):
    return datetime.datetime.fromtimestamp(ms / 1000, datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


HEAD = "[nexus: your ledger]"
PRESENCE = "Your presence: on duty."
NOTHING = HEAD + "\nNothing is in flight.\n" + PRESENCE
UNTIL_WHY = "Give until as +<n>m or +<n>h from now, or a UTC time after now such as 2026-12-01T18:00:00Z."
WHAT_WHY = "Say what you own in what: one line of at most 200 bytes."
STOP_WHY = "Give how_to_stop as one line of at most 400 bytes."
CAP_WHY = "You hold 32 declarations, the most there may be; release one first (nexus_own list shows them)."
# The two v1 harness drivers word their own checks differently: the Claude driver (drivers/claude/src/bus-sender.ts
# ledgerTools) and the RPC drivers (drivers/rpc/nexus_rpc/driver.py ask_ledger). Either is v1's behaviour.
RPC_WHY = "Invalid ledger call: see the tool's schema."
WHAT_ONLY = ["Give what with declare, and only with it.", RPC_WHY]
ID_ONLY = ["Give id with release, and only with it.", RPC_WHY]


def receipt(own_id, what, until_ms=None):
    text = ("Declared " + own_id + ": " + what + ". It stays on your ledger, across restarts, until you release it "
            "(nexus_own release " + own_id + ")")
    if until_ms:
        text += "; at " + utc(until_ms) + " your next turn asks you about it"
    return text + "."


def own_line(own_id, what, since, until=None, now=T0, stop=None):
    line = "- " + own_id + ": " + what + " (declared " + utc(since)
    if until:
        line += (", past its until time " + utc(until)) if until <= now else (", until " + utc(until))
    return (line + "). To stop: " + (stop or "not given") +
            ". Its state now: unknown to nexus, which cannot see it; check it before starting it again")


def ledger(owned=(), ended=()):
    out = HEAD
    if ended:
        out += "\nWhat became of your previous drivers' background work, not yet confirmed received:"
        for conversation, notice, lines in ended:
            out += "\n- notice ended-work-" + str(notice) + ", conversation " + str(conversation) + ":"
            for line in lines:
                out += "\n  - " + line
    if owned:
        out += "\nWhat you left running:"
        for line in owned:
            out += "\n" + line
    if not owned and not ended:
        out += "\nNothing is in flight."
    return out + "\n" + PRESENCE


def released_notice(parts):
    return "\n".join("Released ended-work-" + str(notice) + ", conversation " + str(conversation) +
                     ". What it said, now off your ledger:" + "".join("\n- " + l for l in lines)
                     for conversation, notice, lines in parts)


def no_notice(n):
    return "No notice ended-work-" + str(n) + " of yours waits. nexus_own list shows what does."


def call(args, expect, ai="wren", session="7"):
    return {"as": ai, "session": session, "call": args, "expect": expect}


def ok(text):
    return {"isError": False, "text": text}


def err(text=None, any_of=None):
    e = {"isError": True}
    if text is not None:
        e["text"] = text
    if any_of is not None:
        e["text_any_of"] = any_of
    return e


def declare(what, until=None, stop=None):
    a = {"action": "declare", "what": what}
    if until is not None:
        a["until"] = until
    if stop is not None:
        a["how_to_stop"] = stop
    return a


LIST = {"action": "list"}


def release(i):
    return {"action": "release", "id": i}


def clock(ms):
    return {"clock_ms": ms}


UPDATE = " (an update: newer evidence than an earlier notice gave)"
ZSH_ASKED = "zsh (pid 4102): nexus asked it to stop at 2026-12-15T11:58:00Z (SIGTERM); outcome unknown"
ZSH_ENDED = "zsh (pid 4102): ended: nexus asked it to stop at 2026-12-15T11:58:00Z, and it was gone at 2026-12-15T11:58:05Z"
SLEEP_DONE = "sleep (pid 4110): finished on its own before 2026-12-15T11:58:00Z"
SUBAGENT = "sub-agent or task \"lint sweep\" of your harness: nexus ended its driver at 2026-12-15T11:58:00Z; outcome unknown"
DAEMON = ("rsync (pid 4120): unknown: still running at 2026-12-15T11:58:00Z, left running by nexus (it left its job's "
          "group, or is nexus's own); check it before starting it again")
CRASH = ("your previous driver, and the background programs and sub-agents it ran: unknown. nexus did not see that "
         "driver end (the server ended without ending it: a crash, a kill, a power loss or a failed swap), so it cannot "
         "say whether any of it still runs, or how it ended; check before starting anything again")

V1_SCHEMA = {
    "type": "object",
    "properties": {
        "action": {"type": "string", "enum": ["declare", "release", "list"]},
        "id": {"type": "string", "pattern": "^(?:own|ended-work)-[1-9][0-9]*$"},
        "what": {"type": "string", "minLength": 1, "maxLength": 200},
        "until": {"type": "string",
                  "pattern": "^(?:\\+[1-9][0-9]{0,5}[mh]|[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z)$"},
        "how_to_stop": {"type": "string", "minLength": 1, "maxLength": 400},
    },
    "required": ["action"],
    "additionalProperties": False,
}
V1_DESCRIPTION = (
    "Your ledger of work in flight (docs/coming-back.md). declare: say you own work nexus cannot see (a benchmark in a "
    "code cell, a job on another machine), with what, optional until (+90m, +2h or a UTC time 2026-12-01T18:00:00Z) and "
    "how_to_stop; it stays across restarts until you release it. release: by its id (own-<n>), or a notice of ended "
    "work by the id list shows (ended-work-<n>), whose lines the answer gives. list: everything in flight for you: your "
    "conversations at work, what you declared, messages you sent not yet given, messages waiting for you oldest first, "
    "and your presence.")

E200 = "x" * 200
EURO67 = "€" * 67            # 67 characters, 201 bytes: within the schema's 200 characters, over the 200 bytes
EURO66AB = "€" * 66 + "ab"   # 68 characters, exactly 200 bytes
STOP400 = "s" * 400
STOP_EURO134 = "€" * 134     # 134 characters, 402 bytes

scenarios = []


def scenario(name, source, steps, note=None):
    s = {"name": name, "source": source, "steps": [clock(T0)] + steps}
    if note:
        s["note"] = note
    scenarios.append(s)


scenario("tool-schema", "drivers/rpc/nexus_rpc/tools.json:295-332", [
    {"tools_list": {"name": "nexus_own", "description": V1_DESCRIPTION, "inputSchema": V1_SCHEMA}},
], note="The schema every v1 harness serves (drivers/claude reads the same tools.json through served()).")

scenario("list-empty", "src/sync/hub.cpp:6327-6340; src/sync/ledger.cpp:239-317", [
    call(LIST, ok(NOTHING)),
])

scenario("declare-minimal-then-list", "src/sync/hub.cpp:6341-6376; src/sync/ledger.cpp:281-294", [
    call(declare("bench run on box-a"), ok(receipt("own-1", "bench run on box-a"))),
    call(LIST, ok(ledger([own_line("own-1", "bench run on box-a", T0)]))),
])

scenario("declare-full-relative-until", "src/sync/hub.cpp:6350-6375; src/sync/ledger.cpp:157-209,281-294", [
    call(declare("fleet build benchmark on box-a", "+90m", "ssh box-a pkill -f fleet-bench, then collect ~/bench/out"),
         ok(receipt("own-1", "fleet build benchmark on box-a", T0 + 90 * MIN))),
    call(LIST, ok(ledger([own_line("own-1", "fleet build benchmark on box-a", T0, T0 + 90 * MIN,
                                   stop="ssh box-a pkill -f fleet-bench, then collect ~/bench/out")]))),
    clock(T0 + 90 * MIN - 1000),
    call(LIST, ok(ledger([own_line("own-1", "fleet build benchmark on box-a", T0, T0 + 90 * MIN, now=T0 + 90 * MIN - 1000,
                                   stop="ssh box-a pkill -f fleet-bench, then collect ~/bench/out")]))),
    clock(T0 + 90 * MIN),
    call(LIST, ok(ledger([own_line("own-1", "fleet build benchmark on box-a", T0, T0 + 90 * MIN, now=T0 + 90 * MIN,
                                   stop="ssh box-a pkill -f fleet-bench, then collect ~/bench/out")]))),
    clock(T0 + 5 * HOUR),
    call(LIST, ok(ledger([own_line("own-1", "fleet build benchmark on box-a", T0, T0 + 90 * MIN, now=T0 + 5 * HOUR,
                                   stop="ssh box-a pkill -f fleet-bench, then collect ~/bench/out")]))),
], note="until is never acted on: at and past it the declaration stays, marked 'past its until time'.")

abs_until = 1797408000000  # 2026-12-16T08:00:00Z
scenario("declare-absolute-until", "src/sync/ledger.cpp:157-185", [
    call(declare("overnight soak on box-b", "2026-12-16T08:00:00Z"),
         ok(receipt("own-1", "overnight soak on box-b", abs_until))),
    call(LIST, ok(ledger([own_line("own-1", "overnight soak on box-b", T0, abs_until)]))),
])

scenario("until-bounds", "src/sync/ledger.cpp:157-185; src/sync/hub.cpp:6351-6358", [
    call(declare("week h", "+168h"), ok(receipt("own-1", "week h", T0 + 168 * HOUR))),
    call(declare("week m", "+10080m"), ok(receipt("own-2", "week m", T0 + 10080 * MIN))),
    call(declare("over a week h", "+169h"), err(UNTIL_WHY)),
    call(declare("over a week m", "+10081m"), err(UNTIL_WHY)),
    call(declare("most digits", "+999999h"), err(UNTIL_WHY)),
    call(declare("now exactly", "2026-12-15T12:00:00Z"), err(UNTIL_WHY)),
    call(declare("one second on", "2026-12-15T12:00:01Z"), ok(receipt("own-3", "one second on", T0 + 1000))),
    call(declare("in the past", "2020-01-01T00:00:00Z"), err(UNTIL_WHY)),
    call(declare("no such day", "2027-02-29T00:00:00Z"), err(UNTIL_WHY)),
    call(declare("no such month", "2026-13-01T00:00:00Z"), err(UNTIL_WHY)),
    call(declare("no such hour", "2026-12-16T24:00:00Z"), err(UNTIL_WHY)),
    call(declare("years ahead", "2030-01-01T00:00:00Z"), ok(receipt("own-4", "years ahead", 1893456000000))),
    call(declare("zero", "+0m"), err()),
    call(declare("no plus", "90m"), err()),
    call(declare("days", "+2d"), err()),
    call(declare("offset zone", "2026-12-16T08:00:00+00:00"), err()),
], note="A refused declare takes no id. An absolute until has no week cap; a relative one is at most 7 days. "
        "Cases with no text are refused by the schema's pattern before nexus sees them (the harness words those).")

scenario("what-bounds", "src/sync/hub.cpp:6342-6345; src/sync/ledger.cpp:201-209; src/sync/ledger.h:56", [
    call(declare(E200), ok(receipt("own-1", E200))),
    call(declare(EURO66AB), ok(receipt("own-2", EURO66AB))),
    call(declare(EURO67), err(WHAT_WHY)),
    call(declare("   "), err(WHAT_WHY)),
    call(declare("a\tb"), err(WHAT_WHY)),
    call(declare("a\nb"), err(WHAT_WHY)),
    call(declare("a\u007fb"), err(WHAT_WHY)),
    call(declare("x" * 201), err()),
    call(declare(""), err()),
], note="200 is bytes, not characters: 67 euro signs pass the schema's maxLength and are refused by nexus.")

scenario("how-to-stop-bounds", "src/sync/hub.cpp:6346-6349; src/sync/ledger.h:57", [
    call(declare("a", stop=STOP400), ok(receipt("own-1", "a"))),
    call(declare("b", stop="line one\nline two"), err(STOP_WHY)),
    call(declare("c", stop=STOP_EURO134), err(STOP_WHY)),
    call(declare("d", stop="  "), err(STOP_WHY)),
    call(declare("e", stop=""), err()),
    call(LIST, ok(ledger([own_line("own-1", "a", T0, stop=STOP400)]))),
])

scenario("field-pairing", "drivers/claude/src/bus-sender.ts:103-111; drivers/rpc/nexus_rpc/bus_tool.py:203-221", [
    call({"action": "declare"}, err(any_of=WHAT_ONLY)),
    call({"action": "list", "what": "stray"}, err(any_of=WHAT_ONLY)),
    call({"action": "release", "what": "stray", "id": "own-1"}, err(any_of=WHAT_ONLY)),
    call({"action": "release"}, err(any_of=ID_ONLY)),
    call({"action": "declare", "what": "x", "id": "own-1"}, err(any_of=ID_ONLY)),
    call({"action": "list", "id": "own-1"}, err(any_of=ID_ONLY)),
    call({}, err()),
    call({"action": "duty"}, err()),
    call({"action": "drop", "id": "own-1"}, err()),
    call({"action": "declare", "what": 5}, err()),
    call({"action": "list", "owner": "pike"}, err()),
    call(LIST, ok(NOTHING)),
], note="Checked before nexus is asked; nothing is declared by any of them.")

scenario("release-own", "src/sync/hub.cpp:6377-6395", [
    call(declare("bench run"), ok(receipt("own-1", "bench run"))),
    call(release("own-1"), ok("Released own-1: bench run.")),
    call(release("own-1"), ok("own-1 was released already.")),
    call(release("own-7"), err("No declaration own-7 of yours. nexus_own list shows what you hold.")),
    call(LIST, ok(NOTHING)),
    call(declare("second bench"), ok(receipt("own-2", "second bench"))),
    call(LIST, ok(ledger([own_line("own-2", "second bench", T0)]))),
    call(release("own-0"), err()),
    call(release("own-01"), err()),
    call(release("job-1"), err()),
], note="A second release is an answer, not an error. Ids are never reused: the next after own-1 is own-2.")

scenario("per-ai-ids", "src/sync/hub.cpp:6359-6367,6382; src/sync/ledger.cpp:101-120", [
    call(declare("wren one"), ok(receipt("own-1", "wren one"))),
    call(declare("wren two"), ok(receipt("own-2", "wren two"))),
    call(declare("pike one"), ok(receipt("own-1", "pike one")), ai="pike", session="9"),
    call(release("own-2"), err("No declaration own-2 of yours. nexus_own list shows what you hold."), ai="pike", session="9"),
    call(LIST, ok(ledger([own_line("own-1", "pike one", T0)])), ai="pike", session="9"),
    call(release("own-1"), ok("Released own-1: pike one."), ai="pike", session="9"),
    call(LIST, ok(ledger([own_line("own-1", "wren one", T0), own_line("own-2", "wren two", T0)]))),
], note="Each AI numbers its own declarations from own-1; one AI never sees or releases another's.")

scenario("any-conversation-of-the-ai", "docs/coming-back.md:56-58; src/sync/hub.cpp:6079-6087", [
    call(declare("started in conversation 7"), ok(receipt("own-1", "started in conversation 7"))),
    call(LIST, {"isError": False, "contains": [own_line("own-1", "started in conversation 7", T0)]}, session="8"),
    call(release("own-1"), ok("Released own-1: started in conversation 7."), session="8"),
    call(LIST, ok(NOTHING)),
], note="A declaration belongs to the AI, not to the conversation. From conversation 8, v1's list also names "
        "conversation 7 under 'Your other conversations' when 7 has had a turn, so only the declaration line is checked.")

cap_steps = []
for i in range(1, 33):
    cap_steps.append(clock(T0 + i * 1000))
    cap_steps.append(call(declare("job " + str(i)), ok(receipt("own-" + str(i), "job " + str(i)))))
cap_steps += [
    clock(T0 + 40_000),
    call(declare("one too many"), err(CAP_WHY)),
    call(LIST, {"isError": False, "contains": [own_line("own-1", "job 1", T0 + 1000),
                                               own_line("own-32", "job 32", T0 + 32_000)]}),
    call(release("own-5"), ok("Released own-5: job 5.")),
    call(declare("room again"), ok(receipt("own-33", "room again"))),
    call(declare("full again"), err(CAP_WHY)),
]
scenario("cap-32", "src/sync/hub.cpp:6359-6367; src/sync/ledger.h:59", cap_steps,
         note="32 held at a time; the next id counts every declaration ever made, released ones included.")

scenario("survives-restart", "docs/coming-back.md:56-58; src/sync/ledger.h:5-11", [
    call(declare("soak on box-c", "+2h", "ssh box-c pkill soak"), ok(receipt("own-1", "soak on box-c", T0 + 2 * HOUR))),
    {"restart": True},
    call(LIST, ok(ledger([own_line("own-1", "soak on box-c", T0, T0 + 2 * HOUR, stop="ssh box-c pkill soak")]))),
    call(declare("after restart"), ok(receipt("own-2", "after restart"))),
], note="The ledger is in the server's store: a restart (here, a new MCP server over the same state) keeps it and "
        "keeps the numbering.")

scenario("release-ended-work-none", "src/server/drivers.cpp:2563-2586,2691-2702", [
    call(release("ended-work-5"), err(no_notice(5))),
    call(release("ended-work-0"), err()),
    call(release("ended-work-007"), err()),
    call(release("ended-work-"), err()),
])

plant_7 = {"plant_ended_work": {"as": "wren", "session": "7", "notice": 12,
                                "lines": [ZSH_ASKED, SLEEP_DONE, SUBAGENT, DAEMON], "later": [], "next_turn": 15}}
scenario("release-ended-work", "src/sync/hub.cpp:6327-6339; src/server/drivers.cpp:2563-2586; "
         "src/server/supervisor.cpp:2804-2816; src/sync/ledger.cpp:275-278", [
    plant_7,
    call(LIST, ok(ledger(ended=[(7, 12, [ZSH_ASKED, SLEEP_DONE, SUBAGENT, DAEMON])]))),
    call(release("ended-work-11"), err(no_notice(11))),
    call(release("ended-work-12"), ok(released_notice([(7, 12, [ZSH_ASKED, SLEEP_DONE, SUBAGENT, DAEMON])]))),
    call(release("ended-work-12"), err(no_notice(12))),
    call(LIST, ok(NOTHING)),
], note="A notice waits from the driver's end until a turn confirms it; release takes it off, giving every line.")

scenario("ended-work-with-newer-evidence", "src/sync/ledger.cpp:219-232; src/server/supervisor.cpp:2752-2816", [
    {"plant_ended_work": {"as": "wren", "session": "7", "notice": 12, "lines": [ZSH_ASKED, SLEEP_DONE],
                          "later": [ZSH_ENDED], "next_turn": 15}},
    call(LIST, ok(ledger(ended=[(7, 12, [ZSH_ENDED + UPDATE, SLEEP_DONE])]))),
    call(release("ended-work-12"), ok(released_notice([(7, 12, [ZSH_ASKED, SLEEP_DONE])]))),
    call(LIST, ok(ledger(ended=[(7, 15, [ZSH_ENDED + UPDATE])]))),
    call(release("ended-work-15"), ok(released_notice([(7, 15, [ZSH_ENDED + UPDATE])]))),
    call(LIST, ok(NOTHING)),
], note="Newer evidence shows over the line it supersedes in list; release gives the notice as it was sent, and the "
        "evidence becomes the next notice (its id the conversation's next turn), marked as an update.")

scenario("ended-work-shared-number", "src/server/drivers.cpp:2563-2586", [
    {"plant_ended_work": {"as": "wren", "session": "7", "notice": 12, "lines": [ZSH_ASKED], "later": [], "next_turn": 15}},
    {"plant_ended_work": {"as": "wren", "session": "8", "notice": 12, "lines": [CRASH], "later": [], "next_turn": 13}},
    {"plant_ended_work": {"as": "pike", "session": "9", "notice": 12, "lines": [SLEEP_DONE], "later": [], "next_turn": 13}},
    call(LIST, {"isError": False, "contains": [
        "What became of your previous drivers' background work, not yet confirmed received:\n"
        "- notice ended-work-12, conversation 7:\n  - " + ZSH_ASKED + "\n"
        "- notice ended-work-12, conversation 8:\n  - " + CRASH]}),
    call(release("ended-work-12"), ok(released_notice([(7, 12, [ZSH_ASKED]), (8, 12, [CRASH])]))),
    call(LIST, ok(ledger(ended=[(9, 12, [SLEEP_DONE])])), ai="pike", session="9"),
], note="A notice's id is its conversation's turn number, so two conversations of one AI can share it: release takes "
        "every one of the AI's with that id, conversation by conversation, and never another AI's.")

scenario("ended-work-and-declared", "src/sync/ledger.cpp:275-296", [
    plant_7,
    call(declare("bench run"), ok(receipt("own-1", "bench run"))),
    call(LIST, ok(ledger([own_line("own-1", "bench run", T0)], ended=[(7, 12, [ZSH_ASKED, SLEEP_DONE, SUBAGENT, DAEMON])]))),
], note="The ended-work part comes before what the AI left running.")

# The notice that opens the AI's next prompt (Supervisor::endedWorkBlock): not an MCP answer, kept here as the format
# release and list refer to. `notice` is v1's id; a v2 test may give its own id, the rest is exact.
def block(notice, lines, repeat=0):
    text = ("[nexus: notice ended-work-" + str(notice) + ", what became of your previous driver's background work")
    if repeat == 1:
        text += "; possibly repeated (nexus restarted before it was confirmed)"
    if repeat == 2:
        text += "; possibly repeated (its driver ended before it was confirmed)"
    text += (". nexus started none of it again for you, and reading this starts nothing; start again only what you "
             "still need, after checking that it is not still running:")
    for line in lines:
        text += "\n- " + line
    return text + "]\n\n"


overflow = ["4 more, earlier: in nexus-server's log"] + [
    "job%d (pid %d): finished on its own before 2026-12-15T11:58:00Z" % (i, 5000 + i) for i in range(5, 20)]

notices = [
    {"name": "fresh", "source": "src/server/supervisor.cpp:2818-2829; src/server/driver_jobs.cpp:106-123",
     "notice": 12, "repeat": 0,
     "structured": [
         {"label": "zsh", "pid": 4102, "outcome": "asked_unknown", "at_unix": 1797335880},
         {"label": "sleep", "pid": 4110, "outcome": "finished_on_own", "at_unix": 1797335880},
         {"label": "rsync", "pid": 4120, "outcome": "left_running", "at_unix": 1797335880}],
     "lines": [ZSH_ASKED, SLEEP_DONE, DAEMON]},
    {"name": "ended-seen", "source": "src/server/drivers.cpp:556-566",
     "notice": 12, "repeat": 0,
     "structured": [{"label": "zsh", "pid": 4102, "outcome": "ended", "at_unix": 1797335880,
                     "verified_unix": 1797335885}],
     "lines": [ZSH_ENDED]},
    {"name": "repeated-after-restart", "source": "src/server/supervisor.cpp:197-200,2822-2823",
     "notice": 12, "repeat": 1,
     "structured": [{"label": "zsh", "pid": 4102, "outcome": "asked_unknown", "at_unix": 1797335880}],
     "lines": [ZSH_ASKED]},
    {"name": "repeated-after-driver-end", "source": "src/server/supervisor.cpp:1859-1861,2822-2824",
     "notice": 12, "repeat": 2,
     "structured": [{"label": "zsh", "pid": 4102, "outcome": "asked_unknown", "at_unix": 1797335880}],
     "lines": [ZSH_ASKED]},
    {"name": "driver-no-server-saw-end", "source": "src/server/supervisor.cpp:197-207",
     "notice": 3, "repeat": 0,
     "structured": [{"label": "", "pid": 0, "outcome": "driver_unknown", "at_unix": 1797335880}],
     "lines": [CRASH]},
    {"name": "sub-agent", "source": "src/server/supervisor.cpp:1840-1859", "notice": 12, "repeat": 0,
     "lines": [SUBAGENT,
               "2 unnamed sub-agents or tasks of your harness: its driver exited by itself at 2026-12-15T11:58:00Z; "
               "outcome unknown"]},
    {"name": "overflow-16", "source": "src/server/supervisor.cpp:2752-2771; src/server/supervisor.h:137",
     "notice": 12, "repeat": 0,
     "structured": [{"label": "job%d" % i, "pid": 5000 + i, "outcome": "finished_on_own", "at_unix": 1797335880}
                    for i in range(1, 20)],
     "lines": overflow},
]
for n in notices:
    n["block"] = block(n["notice"], n["lines"], n["repeat"])

print(json.dumps({"clock_ms": T0, "clock_utc": utc(T0), "scenarios": scenarios, "notices": notices},
                 indent=1, ensure_ascii=False))
