"""Run synthetic calls and compare the five primary MCP seats with v1.0.80."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

binary, repo = (Path(arg).resolve() for arg in sys.argv[1:3])
index = int(sys.argv[3]) - 1
seats = ["claude", "codex", "antigravity", "grok", "muse"]
seat, peer = seats[index], seats[(index + 1) % 5]
words = 'We ran basic checks today. Source: "if (ready) report(42);" Done.'
bad = []


def check(key, passed, *details):
    if not passed:
        bad.append(key)
        print("BAD", seat, key, *details, flush=True)


# drivers/rpc/nexus_rpc/served.py and project_tools.py, with all bindings.
raw = (repo / "tests/fixtures/v1-parity/tool-schemas/tools.json").read_bytes()
if hashlib.sha1(raw).hexdigest() != "c860b9cd118f336ace28f61bf2f147e3d26d5836":
    raise ValueError("Expected the v1.0.80 tools.json fixture")
catalog = json.loads(raw)
for spec in catalog.values():
    if "timeoutFrom" in spec:
        spec["timeoutArg"] = catalog[spec["timeoutFrom"]]["timeoutArg"]
    if "timeoutArg" in spec and "timeoutSeconds" not in spec:
        field = spec["inputSchema"]["properties"]["timeoutSeconds"]
        field["description"] = field["description"].replace("{default}", str(spec["timeoutArg"]["default"]))
del catalog["nexus_bus_send.peer"]
if seat != "grok":
    del catalog["nexus_board"], catalog["nexus_child_batch"]
if seat in ("claude", "codex"):
    del catalog["project_shell"]

actions = dict(bus_status="pending", own="list", tools="help", reserve="status",
               config="help", sprint="help", secrets="names", cairn="index", roadmap="version",
               fleet="help", sandbox="help", rough_edge="mine", asked="show", ui="show",
               discord="guilds", mail="list", bsky="timeline", child_batch="status")
calls = {"nexus_" + k: {"action": v} for k, v in actions.items()}
calls.update(project_shell={"command": "echo fixture"}, nexus_health={}, nexus_board={},
             nexus_github={"args": ["--version"]}, nexus_version={}, nexus_duty={},
             nexus_registry={"args": ["help"]},
             nexus_ssh=dict(action="run", host="fixture", command="echo fixture"),
             nexus_bus_send=dict(to="ai-" + peer, subject="Tool day", body="TOOL_BODY " + words),
             nexus_source=dict(action="read", path="notes.txt"),
             nexus_ask_secret=dict(account="fixture", what="file", why="test the synthetic seat"))
invalid = dict(project_shell={"command": ""}, nexus_duty={"state": "wrong"},
               nexus_github={"args": []}, nexus_registry={"args": []},
               nexus_bus_send={}, nexus_ask_secret={}, nexus_ssh={"action": "wrong", "host": "fixture"})
wrong_text = dict(source="about, list, read or grep", rough_edge="report or mine", asked="show or answer",
                  ui="show, set, unset, undo or history", discord="guilds, channels, read, send, reply or react",
                  mail="list, read, send, or reply", bsky="timeline, notifications, post, reply, or follow")
errors = {"nexus_" + k: 'Unknown action "wrong": use ' + v + "." for k, v in wrong_text.items()}
errors.update(nexus_bus_send="Invalid bus send: Invalid message.", nexus_bus_status="Invalid status query:",
              nexus_ask_secret="refused: malformed (account", nexus_board="No board action ran.",
              nexus_child_batch="Invalid action: expected submit, status, wait, results, or cancel.")


def strings(obj):
    if isinstance(obj, str):
        yield obj
    elif isinstance(obj, (list, dict)):
        for value in obj if isinstance(obj, list) else obj.values():
            yield from strings(value)


def compare(state, requests):
    answers = [json.loads(line) for line in (state / "answers").read_text().splitlines()]
    check("answered", len(answers) == len(requests), len(answers))
    offered = answers[0].get("result", {}).get("tools", [])
    named = {t["name"]: t for t in offered}
    check("unique", len(offered) == len(named))
    check("membership", named.keys() == catalog.keys(), "missing", sorted(catalog.keys() - named.keys()),
          "extra", sorted(named.keys() - catalog.keys()))
    for field in ("description", "inputSchema"):
        changed = sorted(k for k in catalog.keys() & named.keys() if catalog[k][field] != named[k].get(field))
        check(field, not changed, ",".join(changed))
    for req, answer in zip(requests[1:], answers[1:]):
        name = req["params"]["name"]
        kind = "ordinary" if req["id"] % 2 == 0 else "wrong"
        key = name + "/" + kind
        if not answer or answer.get("id") != req["id"]:
            check(key, False, "missing or wrong id")
            continue
        result = answer.get("result", {})
        err = bool(answer.get("error") or result.get("isError"))
        text = "\n".join(c.get("text", "") for c in result.get("content", []))
        if not text:
            text = answer.get("error", {}).get("message", "")
        if seat == "grok":
            print("ANSWER", key, err, repr(text[:122]))
        if kind == "wrong":
            # v1 health and version read the bound session, ignoring arguments.
            expected = name not in ("nexus_health", "nexus_version")
            check(key, err == expected and bool(text) and errors.get(name, "") in text, repr(text[:95]))
        else:
            check(key, bool(text) and not err, repr(text[:95]))
            if name in ("project_shell", "nexus_source"):
                check(key + "/prose", words in text, repr(text[:126]))


def notices(state):
    prev = ""
    for stage in "reply timer peer batch compact account restart goal later child ended".split():
        view = (state / ("view-" + stage)).read_text()
        wire = (state / ("wire-" + stage)).read_text()
        frames = [json.loads(s.split(" ", 6)[6]) for s in wire[len(prev):].splitlines() if s.startswith("TURN ")]
        prev = wire
        fields = ["\n".join(strings(frame)) for frame in frames]
        lines = "\n".join(fields)
        print("TRACE", seat, stage, repr(lines[:185]), repr(view[-100:]))
        if stage == "reply":
            check("reply/prose", words in view, repr(view[-120:]))
        elif stage in ("timer", "peer", "batch"):
            check(stage + "/prose", lines.count(words) == (3 if stage == "batch" else 1))
            if stage == "timer":
                check(stage, "Note from ai-" + seat + ", set for " in lines and "DAY_TIMER" in lines)
            elif stage == "peer":
                for part in ["Nexus message from ai-" + peer + " (id ", "Sent: ", "Reply address: nexus-ai-" + peer,
                             "What ai-" + peer + " wrote is between the two lines", "DAY_PEER"]:
                    check(stage + "/" + part, part in lines)
            else:
                batch = [x for x in fields if "DAY_BATCH_" in x]
                check("batch/one", len(batch) == 1, len(batch))
                check("batch/prefix", "3 messages from other AIs waited for you." in lines)
                parts = [s for i in range(1, 4) for s in (f"[{i} of 3]", f"DAY_BATCH_{i}")]
                pos = [lines.find(p) for p in parts]
                check("batch/order", min(pos) >= 0 and pos == sorted(pos), pos)
        elif stage == "compact":
            check(stage, "The person compacted this conversation at " in lines)
        elif stage == "account":
            check(stage, "alt" + seat in view and "AFTER_account" in lines)
        elif stage == "restart":
            check(stage, "ready for your next prompt" in view and "AFTER_restart" in lines)
        elif stage == "goal":
            check(stage, "DAY_GOAL" in lines)
        elif stage == "ended":
            check(stage, "of your harness:" in lines and "outcome unknown" in lines)


with tempfile.TemporaryDirectory(prefix="tool-day-") as tmp:
    root = Path(tmp)
    state = root / "state"
    source = state / "build/drivers/source"
    source.mkdir(parents=True)
    (source / "notes.txt").write_text(words + "\n")
    (source / "NEXUS-SOURCE").write_text("commit 0123abc\nchanges none\nversion 1.0.80\nfiles 2\n")
    helpers = state / "bin"
    helpers.mkdir()
    for suffix in ("config sprint reserve secrets registry cairn roadmap fleet sandbox go-cache-clean tools").split():
        for prefix in ("nova-", "nexus-"):
            stub = helpers / (prefix + suffix)
            stub.write_text("#!/bin/sh\nexit 126\n")
            stub.chmod(0o755)
    cache = state / "cache"
    cache.mkdir()
    calls["nexus_go_cache_clean"] = dict(action="dry-run", cache=str(cache))
    requests = [dict(jsonrpc="2.0", id=1, method="tools/list")]
    for name, spec in catalog.items():
        wrong = {"action": "wrong"} if "action" in spec["inputSchema"]["properties"] else {"extra": 1}
        for args in (calls[name], invalid.get(name, wrong)):
            requests.append(dict(jsonrpc="2.0", id=len(requests)+1, method="tools/call",
                                 params=dict(name=name, arguments=args)))
    (state / "requests").write_text("".join(json.dumps(r) + "\n" for r in requests))
    env = dict(HOME=tmp, TMPDIR=tmp, PATH=str(helpers), LANG="C", XDG_CONFIG_HOME=str(root / "config"))
    status = subprocess.run([binary, repo, state, str(index + 1), "first"], cwd=root, env=env, timeout=100)
    check("engine", status.returncode == 0, status.returncode)
    compare(state, requests)
    notices(state)
    print("RESULT", seat, "expected", len(catalog), "calls", len(requests)-1, "failures", len(bad))
    sys.exit(int(bool(bad)))
