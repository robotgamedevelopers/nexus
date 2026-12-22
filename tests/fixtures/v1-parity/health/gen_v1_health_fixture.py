#!/usr/bin/env python3
"""Writes the v1-parity fixture for nexus_health and nexus_version (card v2w-fix-health) from v1's own code.

v1 is release v1.0.80 (6f6b54693); the line numbers cited are main 01058c7a's (v1.0.73), where this was first
written, and the cited code is the same at v1.0.80. Its words for nexus_health are defined once, in tests/driver/health_cases.json and
tests/driver/slots_cases.json, and said by two drivers that the v1 suite holds word for word equal (the rpc driver's
nexus_rpc/health.py + spawn_slots.py, and the Claude driver's src/health.ts + src/slots.ts). This generator imports the
rpc driver's modules as main has them, answers every case with them, and refuses to write if any answer disagrees with
main's own corpus. nexus_version's reply is server C++ (src/server/server.cpp formatVersionReply); the generator
carries a line-for-line transliteration of it and refuses to write unless it reproduces the three expectations of
main's tests/link/link_unit.cpp version_helpers_and_client_hello_version.

Nothing here is secret or live: every name, id and number is invented.

    mkdir -p /tmp/v1-main && for f in drivers/rpc/nexus_rpc/health.py drivers/rpc/nexus_rpc/spawn_slots.py \
        drivers/rpc/nexus_rpc/tools.json tests/driver/health_cases.json tests/driver/slots_cases.json; do
        git show v1.0.80:$f > /tmp/v1-main/$(basename $f); done
    python3 -I tests/fixtures/v1-parity/health/gen_v1_health_fixture.py /tmp/v1-main tests/fixtures/v1-parity/health
"""

import importlib.util
import json
import os
import sys

MAIN = "01058c7a"  # where the cited line numbers are (v1.0.73)
RELEASE = "release v1.0.80, 6f6b54693"  # the v1 every answer is from


def load(src, name):
    spec = importlib.util.spec_from_file_location(name, os.path.join(src, name + ".py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


# ---- nexus_health ----

def capacity_text(slots, cap):
    """v1's capacity readout from a structured input: running_readout for every harness but Muse (driver.py
    Turn.capacity 1063-1091, with its stalled relabel at 1081-1085), SpawnSlots.readout for Muse."""
    if cap["kind"] == "muse":
        s = slots.SpawnSlots(cap["limit"])
        for i, (label, status, objective) in enumerate(cap["holders"]):
            s.holders[f"sub-{i}"] = (label, objective, status)
        s.occupied = cap.get("occupied")
        return s.readout()
    labels = list(cap["labels"])
    stalled = cap.get("stalled")
    if stalled:
        n = min(stalled["count"], len(labels))
        labels[-n:] = [f"stalled, no step for {round(stalled['seconds'] / 60)}m: {label or 'unlabelled'}"
                       for label in labels[-n:]]
    return slots.running_readout(cap["harness"], labels, cap.get("programs", 0), cap.get("limit"))


def running(harness, labels=(), programs=0, limit=1024, stalled=None):
    c = {"kind": "running", "harness": harness, "labels": list(labels), "programs": programs, "limit": limit}
    if stalled:
        c["stalled"] = stalled
    return c


def muse(limit, holders=(), occupied=None):
    return {"kind": "muse", "limit": limit, "holders": [list(h) for h in holders], "occupied": occupied}


Q0 = {"kind": "query", "error": False, "text": "Waiting 0"}
NONE_RUNNING = running("claude")

# Main's shared corpus, case by case, with the capacity string it gives written as the structured input that makes it.
CORPUS_CAPACITY = {
    "claude, the bus delivering, nothing waiting": running("claude"),
    "claude, one message waiting": running("claude", ["Audit the sprint store"]),
    "claude, the bus not answering": running("claude"),
    "claude, a server that answers no bus query": running("claude"),
    "claude, sending over the message bus": running("claude"),
    "claude, no bus": running("claude"),
    "claude, status meter with context, cached tokens, cost, and quotas": running("claude"),
    "codex, messages held in the driver": running("codex", ["/root/a", "/root/b"]),
    "codex, status meter with context, uncached tokens, and quotas": running("codex"),
    "muse, its tools dropped twice": muse(8, [("main/a/1", "running", "build a")]),
    "muse, status meter without context window and zero cost": muse(8),
    "grok, its tools dropped once, the bus not answering": running("grok"),
    "grok, status meter with sub-cent cost and monthly zero quota": running("grok"),
    "antigravity, no bus": running("antigravity", ["nexus-worker"], limit=None),
    "antigravity, status meter with context, cached tokens, and tiny cost":
        running("antigravity", limit=None),
}

# Main's slots corpus: each readout, as the capacity of a whole nexus_health answer (bus none, no meter).
def slots_capacity(c):
    if c["harness"] == "muse":
        return muse(c["limit"], c["holders"], c["occupied"])
    return running(c["harness"], c["labels"], c["programs"], c.get("max_subagents"))


# Edge cases main's corpus does not name, answered by main's own code. Each says which rule it pins.
EXTRA = [
    ("bus: a count of one is singular, the server's where-clause kept",
     {"bus": {"kind": "query", "error": False, "text": "Waiting 1 (1 in driver, oldest 3m)\nNexus message from ivo"}},
     "health.py bus_line 215-234"),
    ("bus: a reply without the Waiting prefix is taken as the count",
     {"bus": {"kind": "query", "error": False, "text": "7"}}, "health.py bus_line 225-227"),
    ("bus: an error's first line only, its trailing dots trimmed to one",
     {"bus": {"kind": "query", "error": True, "text": "the bus host is restarting...\nsecond line never shown"}},
     "health.py bus_line 221-223"),
    ("drops: one drop, the last cause named",
     {"drops": [["the driver was replaced", "reconnected"]]}, "health.py health_text 236-243"),
    ("drops: three drops, only the last cause named",
     {"drops": [["a", "reconnected"], ["b", "reconnected"], ["the socket closed", "reconnected"]]},
     "health.py health_text 236-243"),
    ("capacity: a stalled sub-agent named so, unlabelled where its harness gave none",
     {"capacity": running("codex", ["/root/a", ""], stalled={"count": 1, "seconds": 600})},
     "driver.py Turn.capacity 1081-1085"),
    ("capacity: two stalled of three, the newest two",
     {"capacity": running("grok", ["Check the bench", "Port the walk", "Read the log"],
                          stalled={"count": 2, "seconds": 1290})},
     "driver.py Turn.capacity 1081-1085"),
    ("capacity: one background program, singular",
     {"capacity": running("claude", ["Port the walk"], programs=1, limit=5)}, "spawn_slots.py running_readout 99-113"),
    ("capacity: muse holder objective cut at 120 characters, holder without objective",
     {"capacity": muse(8, [("main/a/1", "running", "x" * 130), ("main/b/1", "starting", "")])},
     "spawn_slots.py SpawnSlots.readout 182-195"),
    ("capacity: muse occupied no more than used says nothing more",
     {"capacity": muse(8, [("main/a/1", "running", "build a")], occupied=2)}, "spawn_slots.py SpawnSlots.readout 186-188"),
    ("capacity: muse with seventeen holders, sixteen named",
     {"capacity": muse(64, [(f"main/h/{i}", "running", "") for i in range(17)])}, "spawn_slots.py SpawnSlots.readout 189-192"),
    ("meter: context window only",
     {"meter": {"context_window": 200000}}, "health.py meter_line 175-176"),
    ("meter: context used only, under a thousand",
     {"meter": {"context_used": 999}}, "health.py meter_line 173-174"),
    ("meter: a zero or absent window is no window",
     {"meter": {"context_used": 12000, "context_window": 0}}, "health.py meter_line 166-176"),
    ("meter: token rounding at the k/M boundary",
     {"meter": {"tokens": {"input": 999949, "output": 999950}}}, "health.py fmt_tokens 14-24"),
    ("meter: tokens rounding to a whole M and to 1.1M",
     {"meter": {"tokens": {"input": 1049999, "output": 1050000, "cached_read": 0, "cached_write": 0}}},
     "health.py fmt_tokens 14-24"),
    ("meter: cached tokens are read plus write",
     {"meter": {"tokens": {"input": 10, "output": 1, "cached_read": 999, "cached_write": 1}}}, "health.py meter_line 178-189"),
    ("meter: a negative cached count is taken as none",
     {"meter": {"tokens": {"input": 10, "output": 1, "cached_read": -5, "cached_write": 3}}}, "health.py meter_line 185"),
    ("meter: tokens with a negative input are left out",
     {"meter": {"tokens": {"input": -1, "output": 5}, "cost_usd": 1.0}}, "health.py meter_line 184"),
    ("meter: cost rounds to the cent at a cent or more",
     {"meter": {"cost_usd": 1234.567}}, "health.py fmt_cost 27-40"),
    ("meter: cost under a cent keeps at least two places, trailing zeros trimmed",
     {"meter": {"cost_usd": 0.005}}, "health.py fmt_cost 34-40"),
    ("meter: cost under a cent with four places",
     {"meter": {"cost_usd": 0.0015}}, "health.py fmt_cost 34-40"),
    ("meter: cost that rounds to a ten-thousandth",
     {"meter": {"cost_usd": 0.00005}}, "health.py fmt_cost 34-40"),
    ("meter: a negative cost is left out",
     {"meter": {"context_used": 5, "cost_usd": -0.5}}, "health.py meter_line 191-193"),
    ("meter: quota spans in minutes, hours and days, sorted by span then model",
     {"meter": {"quota": [{"minutes": 10080, "model": "Zeta", "used_percent": 1},
                          {"minutes": 90, "used_percent": 50},
                          {"minutes": 10080, "model": "Alpha", "used_percent": 2},
                          {"minutes": 120, "used_percent": 0}]}}, "health.py meter_line 195-208, _quota_text 43-47"),
    ("meter: quota percent rounds half up and clamps at 100",
     {"meter": {"quota": [{"minutes": 300, "used_percent": 99.5}, {"minutes": 1440, "used_percent": 150},
                          {"minutes": 60, "used_percent": 0.4}]}}, "health.py _quota_text 43-47"),
    ("meter: invalid quota rows are dropped",
     {"meter": {"quota": [{"minutes": 0, "used_percent": 10}, {"minutes": 300, "used_percent": -1},
                          {"minutes": 10080, "used_percent": 20}]}}, "health.py meter_line 198-205"),
    ("meter: only invalid quota rows is no usage",
     {"meter": {"quota": [{"minutes": 0, "used_percent": 10}]}}, "health.py meter_line 206-211"),
    ("meter: an empty snapshot is no usage",
     {"meter": {}}, "health.py meter_line 163-164"),
]


def health_cases(health, slots, src):
    corpus = json.load(open(os.path.join(src, "health_cases.json")))["cases"]
    slots_corpus = json.load(open(os.path.join(src, "slots_cases.json")))["cases"]
    out = []

    def add(name, origin, drops, bus, cap, meter, want=None):
        cap_text = capacity_text(slots, cap)
        answer = health.health_text(drops, bus, cap_text, meter)
        if want is not None and answer != want:
            sys.exit(f"{name}: main's code answers {answer!r}, main's corpus says {want!r}")
        case = {"name": name, "source": origin, "drops": drops, "bus": bus, "subagents": cap}
        if meter is not None:
            case["meter"] = meter
        case["capacity_text"] = cap_text
        case["answer"] = answer
        out.append(case)

    for c in corpus:
        cap = CORPUS_CAPACITY[c["name"]]
        if capacity_text(slots, cap) != c["capacity"]:
            sys.exit(f"{c['name']}: structured capacity gives {capacity_text(slots, cap)!r}, corpus {c['capacity']!r}")
        add(c["name"], f"{MAIN}:tests/driver/health_cases.json", c["drops"], c["bus"], cap, c.get("meter"), c["answer"])
    for c in slots_corpus:
        cap = slots_capacity(c)
        if capacity_text(slots, cap) != c["readout"]:
            sys.exit(f"slots {c['name']}: gives {capacity_text(slots, cap)!r}, corpus {c['readout']!r}")
        add("capacity: " + c["name"], f"{MAIN}:tests/driver/slots_cases.json", [], {"kind": "none"}, cap, None)
    for name, over, cite in EXTRA:
        add(name, f"{MAIN}:drivers/rpc/nexus_rpc/{cite}", over.get("drops", []), over.get("bus", Q0),
            over.get("capacity", NONE_RUNNING), over.get("meter"))
    names = [c["name"] for c in out]
    if len(set(names)) != len(names):
        sys.exit("duplicate case names")
    return out


# ---- nexus_version ----

def format_version_reply(server_version, build, commit, active, swapped, installed):
    """src/server/server.cpp formatVersionReply (4146-4175 at 01058c7a), transliterated."""
    server_line = "server: " + (server_version or "unknown") + " (build " + (build or "none")
    if commit:
        server_line += ", commit " + commit
    server_line += ")"

    def describe(clients):
        out = ""
        for cid, version in clients:
            if out:
                out += ", "
            out += version if version else "unknown (before 1.0.27)"
            if cid:
                out += " (" + cid + ")"
        return out

    client_line = "client: "
    if active:
        client_line += describe(active)
    elif swapped:
        client_line += "none connected (last before swap: " + describe(swapped) + ")"
    else:
        client_line += "none connected"
    if installed:
        client_line += "; installed Nexus.app " + installed
    return server_line + "\n" + client_line


LINK_UNIT = "tests/link/link_unit.cpp version_helpers_and_client_hello_version 487-497"
SERVER_CPP = "src/server/server.cpp formatVersionReply 4146-4174, Server::versionCall 2236-2248"

# (name, server_version, build, commit, active links, swapped links, installed Nexus.app, main's expectation or None)
VERSION = [
    ("connected links, one before 1.0.27", "1.0.27", "", "", [["win-1", "1.0.27"], ["legacy", ""]], [], "",
     "server: 1.0.27 (build none)\nclient: 1.0.27 (win-1), unknown (before 1.0.27) (legacy)", LINK_UNIT),
    ("none connected, last before swap, installed app", "1.0.27", "abc123", "deadbeef", [], [["win-1", "1.0.26"]],
     "1.0.27",
     "server: 1.0.27 (build abc123, commit deadbeef)\nclient: none connected (last before swap: 1.0.26 (win-1)); "
     "installed Nexus.app 1.0.27", LINK_UNIT),
    ("none connected, nothing known", "1.0.27", "", "", [], [], "",
     "server: 1.0.27 (build none)\nclient: none connected", LINK_UNIT),
    ("no server version is unknown", "", "b7", "", [], [], "", None, SERVER_CPP),
    ("build without commit", "1.0.56", "f1bec90e6", "", [["studio-a", "1.0.56"]], [], "", None, SERVER_CPP),
    ("commit without build", "1.0.56", "", "0123abcd", [["studio-a", "1.0.56"]], [], "", None, SERVER_CPP),
    ("active links win over swapped ones, installed app after", "1.0.56", "b1", "c1",
     [["mac-a", "1.0.56"], ["mac-b", "1.0.55"]], [["old-1", "1.0.40"]], "1.0.56", None, SERVER_CPP),
    ("several swapped, one before 1.0.27", "1.0.56", "b1", "", [], [["mac-a", "1.0.55"], ["mac-b", ""]], "", None,
     SERVER_CPP),
    ("a link with no client id", "1.0.56", "b1", "", [["", "1.0.56"]], [], "", None, SERVER_CPP),
    ("installed app with nothing connected", "1.0.56", "b1", "", [], [], "1.0.57", None, SERVER_CPP),
]


def version_cases():
    out = []
    for name, sv, build, commit, active, swapped, installed, want, cite in VERSION:
        answer = format_version_reply(sv, build, commit, active, swapped, installed)
        if want is not None and answer != want:
            sys.exit(f"version {name}: transliteration says {answer!r}, main's test {want!r}")
        out.append({"name": name, "source": f"{MAIN}:{cite}", "server_version": sv, "build": build, "commit": commit,
                    "active_links": [{"client": c, "version": v} for c, v in active],
                    "swapped_links": [{"client": c, "version": v} for c, v in swapped],
                    "installed_app": installed, "answer": answer})
    return out


def main():
    src, dest = sys.argv[1], sys.argv[2]
    health = load(src, "health")
    slots = load(src, "spawn_slots")
    tools = json.load(open(os.path.join(src, "tools.json")))
    listed = [{"name": n, "description": tools[n]["description"], "inputSchema": tools[n]["inputSchema"]}
              for n in ("nexus_health", "nexus_version")]
    calls = [
        {"name": "nexus_health takes no arguments and ignores any it is given", "tool": "nexus_health",
         "arguments": {"verbose": True}, "isError": False, "answer_of_health_case": "claude, the bus delivering, nothing waiting",
         "source": f"{MAIN}:drivers/rpc/nexus_rpc/project_tools.py 1211-1212 (arguments never read)"},
        {"name": "nexus_version refuses an unknown field by name", "tool": "nexus_version",
         "arguments": {"verbose": True}, "isError": True, "text": 'Unknown field "verbose".',
         "source": f"{MAIN}:drivers/rpc/nexus_rpc/house_tool.py 287-290; drivers/claude/test/unit/house.test.ts 186"},
        {"name": "nexus_version refuses naming another AI", "tool": "nexus_version",
         "arguments": {"ai": "other"}, "isError": True, "text": None,
         "v1_text": 'Unknown field "ai".',
         "note": "v1 says the house tool's words; v2 refuses identity fields at the MCP surface with its own words "
                 "(app/broker/mcp_server.cpp has_caller_spoof_key). Parity is the refusal, not the wording.",
         "source": f"{MAIN}:drivers/claude/test/unit/house.test.ts 186; drivers/rpc/test_house_tool.py 143"},
    ]
    files = {
        "health_cases.json": {"about": "nexus_health's answer in v1 (" + RELEASE + "): inputs -> exact text. "
                              "Written by gen_v1_health_fixture.py from main's own driver code; see README.md.",
                              "cases": health_cases(health, slots, src)},
        "version_cases.json": {"about": "nexus_version's answer in v1 (" + RELEASE + "): what the server knows -> "
                               "exact text. See README.md.", "cases": version_cases()},
        "tools_cases.json": {"about": "How v1 lists and refuses the two tools (" + RELEASE + "): tools/list entries "
                             "and argument handling. See README.md.", "listed": listed, "calls": calls},
    }
    for fname, doc in files.items():
        with open(os.path.join(dest, fname), "w", encoding="utf-8") as f:
            json.dump(doc, f, indent=1, ensure_ascii=False)
            f.write("\n")
    print(f"health {len(files['health_cases.json']['cases'])}, version {len(files['version_cases.json']['cases'])}, "
          f"listed {len(listed)}, calls {len(calls)}")


if __name__ == "__main__":
    main()
