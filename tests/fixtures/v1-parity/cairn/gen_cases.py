#!/usr/bin/env python3
"""Writes cases.json: the nexus_cairn calls whose v1 answers the fixture pins (synthetic data only).

Each scenario starts from empty stores. mode "session": nexus's per-session store (ais.json names no "cairns"),
the helper run as `nexus-cairn mcp-call <store>`. mode "own": the AI's own Cairn store, the helper run as
`nexus-cairn mcp-call <own> nexus-<id> <previous>`; a call with "store": "previous" runs on the previous
(per-session) store as `mcp-call <previous>`, to seed it as nexus's store held it before.
"layer": "helper" means v1's MCP schema passes the call and the helper's answer reaches the AI word for word;
"schema" means v1's inputSchema (tools.json nexus_cairn) refuses it first, so only isError is pinned (the helper's
own refusal, which it gives too, is recorded as text for reference).
{"$repeat": [s, n]} in an argument stands for s repeated n times.
"""
import json
import os

C = "tools/cairn/call.go"
I = "tools/cairn/inspect.go"
M = "tools/cairn/main.go"

LANTERN = "Amber lantern by the north quay.\n"
TIDE = "Spring tide at dawn; moorings checked twice."
FOG = "  fog signal\nη\t\n"
DOCS = {
    "notes/lantern.md": "# Lantern\n\nThe amber lantern hangs over the workshop bench.\n\nSee [[tides]].\n",
    "notes/tides.md": "# Tides\n\nSpring tides come twice a month; the quay floods at dawn.\n",
}
BROKEN = {"a.md": "# Note\n\n[[missing]]\n"}


def call(name, args, cite, layer="helper", store=None):
    c = {"name": name, "args": args, "layer": layer, "cite": cite}
    if store:
        c["store"] = store
    return c


session = [
    call("index-empty", {"action": "index"}, C + ":290-293"),
    call("search-empty-store", {"action": "search", "query": "lantern"}, C + ":301-346"),
    call("open", {"action": "open"}, C + ":225-230"),
    call("index-after-open", {"action": "index"}, C + ":290-293"),
    call("append-new", {"action": "append", "entry": "harbour-1", "text": LANTERN}, C + ":233-250"),
    call("append-same-again", {"action": "append", "entry": "harbour-1", "text": LANTERN}, C + ":245-249"),
    call("append-other-text", {"action": "append", "entry": "harbour-1", "text": "different words"}, C + ":239-242"),
    call("receipt-exact", {"action": "receipt", "entry": "harbour-1"}, C + ":251-260"),
    call("receipt-unknown", {"action": "receipt", "entry": "nope-9"}, C + ":256-258"),
    call("append-second", {"action": "append", "entry": "tide-2", "text": TIDE}, C + ":233-250"),
    call("append-whitespace-unicode", {"action": "append", "entry": "fog.3", "text": FOG}, C + ":233-250"),
    call("receipt-whitespace-unicode", {"action": "receipt", "entry": "fog.3"}, C + ":251-260"),
    call("index-all", {"action": "index"}, C + ":290-301"),
    call("index-limit-2", {"action": "index", "limit": 2}, C + ":295-299"),
    call("search-hit", {"action": "search", "query": "amber lantern quay"}, C + ":319-343"),
    call("search-limit-1", {"action": "search", "query": "tide lantern fog", "limit": 1}, C + ":327-343"),
    call("search-miss", {"action": "search", "query": "zebra"}, C + ":345"),
    call("import-session-store", {"action": "import"}, C + ":199-201"),
    call("append-max-text", {"action": "append", "entry": "big-4", "text": {"$repeat": ["a", 65536]}}, C + ":170-172"),
    call("append-text-too-long", {"action": "append", "entry": "big-5", "text": {"$repeat": ["a", 65537]}}, C + ":170-172"),
    call("append-empty-text", {"action": "append", "entry": "e-6", "text": ""}, C + ":170-172"),
    call("append-no-entry", {"action": "append", "text": "x"}, C + ":166-169"),
    call("append-dotdot-entry", {"action": "append", "entry": "../x", "text": "x"}, C + ":166-169; tools/cairn/store.go:46-58"),
    call("append-space-entry", {"action": "append", "entry": "a b", "text": "x"}, C + ":166-169; tools/cairn/store.go:51-55"),
    call("append-slash-entry", {"action": "append", "entry": "a/b", "text": "x"}, C + ":166-169; tools/cairn/store.go:47-48"),
    call("append-trailing-dot-entry", {"action": "append", "entry": "a.", "text": "x"}, C + ":166-169; tools/cairn/store.go:47-48"),
    call("append-device-entry", {"action": "append", "entry": "con.txt", "text": "x"}, C + ":166-169; tools/cairn/store.go:56-57"),
    call("append-long-entry", {"action": "append", "entry": {"$repeat": ["e", 129]}, "text": "x"}, C + ":166-169; tools/cairn/store.go:47"),
    call("append-128-entry", {"action": "append", "entry": {"$repeat": ["e", 128]}, "text": "x"}, C + ":166-169; tools/cairn/store.go:47"),
    call("receipt-no-entry", {"action": "receipt"}, C + ":166-169"),
    call("search-no-query", {"action": "search"}, C + ":173-176"),
    call("search-blank-query", {"action": "search", "query": "   "}, C + ":173-176"),
    call("index-final", {"action": "index"}, C + ":290-301"),
    call("unknown-action", {"action": "list"}, C + ":179-182", layer="schema"),
    call("unknown-field", {"action": "receipt", "entry": "x", "args": ["--text"]}, C + ":152-157", layer="schema"),
    call("limit-zero", {"action": "index", "limit": 0}, C + ":158-164", layer="schema"),
    call("limit-101", {"action": "search", "query": "x", "limit": 101}, C + ":158-164", layer="schema"),
    call("missing-action", {"entry": "x"}, C + ":179-182", layer="schema"),
]

inspect = [
    call("version", {"action": "version"}, M + ":147-156; " + C + ":177-178; tools/cairn/main.go:110 (version \"dev\": CMakeLists.txt:885-891 sets no -ldflags)"),
    call("stats-files", {"action": "stats", "files": DOCS}, I + ":37-126"),
    call("document-search-files", {"action": "document-search", "files": DOCS, "query": "amber lantern"}, I + ":78-93"),
    call("document-search-no-query", {"action": "document-search", "files": DOCS}, I + ":87-91"),
    call("check-files", {"action": "check", "files": DOCS, "text": "The amber lantern hangs over the bench."}, I + ":82-86"),
    call("verify-files", {"action": "verify", "files": DOCS}, I + ":94-108"),
    call("verify-broken-link", {"action": "verify", "files": BROKEN}, I + ":94-123"),
    call("verify-broken-link-info", {"action": "verify", "files": BROKEN, "links": "info"}, I + ":94-108"),
    call("self-talk", {"action": "self-talk", "text": "I think the lantern is lit. Maybe the tide will turn. I will check the quay."}, I + ":71-72; tools/cairn/selftalk.go"),
    call("stats-dotdot-name", {"action": "stats", "files": {"../outside.md": "Hello world"}}, I + ":137-140"),
    call("stats-absolute-name", {"action": "stats", "files": {"/absolute.md": "Hello world"}}, I + ":137-140"),
    call("stats-not-markdown", {"action": "stats", "files": {"notes.txt": "Hello world"}}, I + ":137-140"),
    call("stats-257-files", {"action": "stats", "files": {f"n{i}.md": "# N\n" for i in range(257)}}, I + ":40-42"),
    call("bad-links-value", {"action": "verify", "files": DOCS, "links": "other"}, I + ":94-98; tools.json links enum", layer="schema"),
    call("append-then-stats-store", {"action": "append", "entry": "harbour-1", "text": LANTERN}, C + ":233-250"),
    dict(call("stats-own-notes", {"action": "stats"}, C + ":231-232; " + I + ":37-126"),
         normalise=[[r"bytes=[0-9]+", "bytes=<n>"]]),
    call("document-search-own-notes", {"action": "document-search", "query": "amber lantern"}, C + ":231-232; " + I + ":78-93"),
]

own = [
    call("import-nothing-previous-empty", {"action": "import"}, C + ":68-80"),
    call("seed-previous-1", {"action": "append", "entry": "old-1", "text": "Kept by nexus before: the old lantern."}, C + ":233-250", store="previous"),
    call("seed-previous-2", {"action": "append", "entry": "old-2", "text": "Kept by nexus before: the old tide."}, C + ":233-250", store="previous"),
    call("seed-previous-clash", {"action": "append", "entry": "clash-3", "text": "Kept by nexus before: version A."}, C + ":233-250", store="previous"),
    call("own-index-shows-previous", {"action": "index"}, C + ":262-301"),
    call("own-receipt-falls-back-to-previous", {"action": "receipt", "entry": "old-1"}, C + ":251-260"),
    call("own-append-clash", {"action": "append", "entry": "clash-3", "text": "Written in the own store: version B."}, C + ":233-250"),
    call("own-append-same-as-previous", {"action": "append", "entry": "old-2", "text": "Kept by nexus before: the old tide."}, C + ":233-250"),
    call("own-import", {"action": "import"}, C + ":66-113"),
    call("own-import-again", {"action": "import"}, C + ":66-113"),
    call("own-receipt-clash-keeps-own", {"action": "receipt", "entry": "clash-3"}, C + ":251-260"),
    call("own-index-after-import", {"action": "index"}, C + ":262-301"),
    call("own-search", {"action": "search", "query": "old lantern"}, C + ":301-343"),
]

own_no_previous = [
    call("import-never-kept-elsewhere", {"action": "import"}, C + ":195-198"),
    call("index-empty-own", {"action": "index"}, C + ":268-270, 290-293"),
]

doc = {
    "tool": "nexus_cairn",
    "source": "release v1.0.80 (6f6b54693); lines cited at main 01058c7a5 (release 1.0.73)",
    # Applied to v1's answer and v2's alike before they are compared: a timing and a wall-clock stamp, and (per call)
    # a size that holds the stamp. Everything else is compared byte for byte.
    "normalise": [[r"build=[^ \n]+", "build=<t>"], [r"stamp=[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9:.]+Z", "stamp=<t>"]],
    "scenarios": [
        {"name": "session-notes", "mode": "session", "session_id": 4101, "calls": session},
        {"name": "inspection", "mode": "session", "session_id": 4102, "calls": inspect},
        {"name": "own-store-with-previous", "mode": "own", "session_id": 4103, "previous": True, "calls": own},
        {"name": "own-store-no-previous", "mode": "own", "session_id": 4104, "previous": False, "calls": own_no_previous},
    ],
}
here = os.path.dirname(os.path.abspath(__file__))
with open(os.path.join(here, "cases.json"), "w", encoding="utf-8") as f:
    json.dump(doc, f, ensure_ascii=False, indent=1)
    f.write("\n")
print(sum(len(s["calls"]) for s in doc["scenarios"]), "calls")
