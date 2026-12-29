"""Run synthetic calls and compare the five primary MCP seats with v1.0.80."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

binary, repo = (Path(arg).resolve() for arg in sys.argv[1:3])
index = int(sys.argv[3]) - 1
mode = sys.argv[4]
seats = ["claude", "codex", "antigravity", "grok", "muse"]
seat, peer = seats[index], seats[(index + 1) % 5]
words = 'We ran basic checks today. Source: "if (ready) report(42);" Done.'
plain = words.replace("We ran basic checks today.", "I checked the report.")
if mode == "control":
    words = words.replace("basic checks", "routine checks")
bad = []
prose_checks = 0
# "all": every difference fails the day, the known ones too. "prose": the prose checks alone. Unset: what has been mended
# in v2, which must stay so. A repair adds its keys here; when none is left to add, "all" becomes the default.
focus = os.environ.get("TOOL_DAY_FOCUS", "mended")
mended = {"nexus_github/ordinary", "nexus_ssh/ordinary", "nexus_fleet/wrong", "nexus_sandbox/wrong",
          "nexus_go_cache_clean/wrong", "client/version",
          "project_shell/ordinary/prose", "nexus_source/ordinary/prose", "reply/prose", "note/prose", "timer/prose",
          "peer/prose", "batch/prose"}


def check(key, passed, *details):
    global prose_checks
    targeted = key.endswith("/prose") or key in ("tool/mail", "nexus_bus_send/ordinary")
    if targeted:
        prose_checks += 1
    if not passed:
        required = focus == "all" or (targeted if focus == "prose" else key in mended)
        if not required and key not in ("engine", "answered", "prose-total"):
            print("OTHER", mode, seat, key, *details, flush=True)
            return
        bad.append(key)
        print("BAD", mode, seat, key, *details, flush=True)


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
               config="machine list", sprint="help", secrets="names", cairn="index", roadmap="version",
               fleet="help", sandbox="help", rough_edge="mine", asked="show", ui="show",
               discord="guilds", mail="list", bsky="timeline", child_batch="status")
calls = {"nexus_" + k: {"action": v} for k, v in actions.items()}
calls.update(project_shell={"command": "echo fixture"}, nexus_health={}, nexus_board={},
             nexus_github={"args": ["repo", "list", "fixture"]}, nexus_version={}, nexus_duty={},
             nexus_registry={"args": ["machine", "list"]},
             nexus_ssh=dict(action="run", host="fixture", command="echo fixture"),
             nexus_bus_send=dict(to="ai-" + peer, subject="Tool day", body="TOOL_BODY " + words),
             nexus_source=dict(action="read", path="notes.txt"),
             nexus_ask_secret=dict(account="fixture", what="file", why="test the synthetic seat"))
invalid = dict(project_shell={"command": ""}, nexus_duty={"note": "missing state"},
               nexus_own={"action": "declare"}, nexus_bus_status={"action": "status"},
               nexus_github={"args": []}, nexus_registry={"args": []},
               nexus_bus_send={"to": "ai-"+seat, "subject": "Wake", "body": "Check notes", "every": "5m"},
               nexus_ask_secret={}, nexus_ssh={"action": "run", "host": "", "command": "echo fixture"},
               nexus_sprint={"action": "?"}, nexus_secrets={"action": "names", "unexpected": "field"})
wrong_text = dict(source="about, list, read or grep", rough_edge="report or mine", asked="show or answer",
                  ui="show, set, unset, undo or history", discord="guilds, channels, read, send, reply or react",
                  mail="list, read, send, or reply", bsky="timeline, notifications, post, reply, or follow")
errors = {"nexus_" + k: 'Unknown action "wrong": use ' + v + "." for k, v in wrong_text.items()}
errors.update(nexus_bus_send="A timer needs a key (a slug, such as daily-review)",
              project_shell="Supply a nonempty project command", nexus_github="Give gh's arguments as a list of strings.",
              nexus_ssh="Name a fleet machine by its ssh name.", nexus_version='Unknown field "extra".',
              nexus_own="Invalid ledger call: see the tool's schema.", nexus_duty="Invalid ledger call: see the tool's schema.",
              nexus_tools='unsupported toolkit operation (action "wrong"', nexus_reserve="unknown reservation action",
              nexus_config="invalid config arguments: action is", nexus_sprint="is not a nova-sprint verb",
              nexus_registry="nova-config: give its arguments in args", nexus_roadmap="unknown roadmap action",
              nexus_secrets="refused: malformed (unknown field unexpected)", nexus_cairn='unknown note action "wrong"',
              nexus_bus_status="Give the status action text",
              nexus_ask_secret="refused: malformed (account", nexus_board="No board action ran.",
              nexus_child_batch="Invalid action: expected submit, status, wait, results, or cancel.")


if seat == "claude":
    # drivers/claude/src/bus-sender.ts ledgerTools validates these itself.
    errors.update(nexus_own="Give what with declare, and only with it.",
                  nexus_duty="Give until and note with a state.")
for tool in ("nexus_fleet", "nexus_sandbox", "nexus_go_cache_clean"):
    invalid[tool] = dict(action="help" if tool != "nexus_go_cache_clean" else "dry-run", timeoutSeconds=0)
    errors[tool] = "timeoutSeconds is a whole number of seconds, 1 or more"
expected_fail = dict(nexus_board="No board action ran.",
                     nexus_mail="no Mox mailbox for ai-" + seat, nexus_discord="no Discord bot credential for ai-" + seat,
                     nexus_bsky="no Bluesky credential for ai-" + seat)
facts = dict(nexus_ssh="Exit 0", nexus_github="Exit 0", project_shell="Exit 0",
             nexus_reserve="this nexus server's reservations", nexus_config="Source:",
             nexus_health="Tools: up (this call came over them).", nexus_bus_send="nx-", nexus_bus_status="Waiting 0",
             nexus_own="Nothing is in flight.", nexus_duty="Your presence: on duty.", nexus_tools="nexus tools:",
             nexus_secrets="holds no secret.", nexus_source="Source:",
             nexus_rough_edge="You have reported no rough edges.", nexus_asked="No round has been asked yet.",
             nexus_version="server: ", nexus_ui="effective", nexus_child_batch="Supported depth:",
             nexus_sprint="Source:", nexus_registry="Source:", nexus_cairn="Source:", nexus_roadmap="Source:",
             nexus_fleet="Exit 0", nexus_sandbox="Exit 0", nexus_go_cache_clean="Exit 0")


def strings(obj):
    if isinstance(obj, str):
        yield obj
    elif isinstance(obj, (list, dict)):
        for value in obj if isinstance(obj, list) else obj.values():
            yield from strings(value)


def compare(state, requests):
    answers = [json.loads(line) for line in (state / "answers").read_text().splitlines()]
    check("answered", [a.get("id") if a else None for a in answers] == [r["id"] for r in requests], len(answers))
    print("COUNT", mode, seat, "replies", sum(bool(a) for a in answers) - 1,
          "ordinary_flags", sum(bool(a and a.get("result", {}).get("isError")) for a in answers[1::2]),
          "wrong_flags", sum(bool(a and a.get("result", {}).get("isError")) for a in answers[2::2]))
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
        if seat == "grok" and mode == "control":
            print("ANSWER", key, err, repr(text[:122]))
        if name in ("nexus_fleet", "nexus_sandbox", "nexus_go_cache_clean") and kind == "wrong":
            print("ZERO", mode, seat, name, "refused" if err else "accepted", repr(text[:95]))
        if kind == "wrong":
            # v1 health reads the bound session, ignoring arguments.
            expected = name not in ("nexus_health", "nexus_ask_secret")
            matches = errors.get(name, "") in text
            if name in ("nexus_github", "nexus_ssh", "nexus_own", "nexus_duty", "nexus_secrets", "nexus_reserve"):
                # The refusal is required. More specific v2 wording is accepted.
                if err and text and not matches:
                    print("WORDING", mode, seat, name, repr(text[:100]))
                    matches = True
            check(key, err == expected and bool(text) and matches, repr(text[:95]))
        else:
            fact = expected_fail.get(name, facts.get(name, ""))
            check(key, bool(text) and err == (name in expected_fail) and fact in text, repr(text[:120]))
            if name == "nexus_bus_send" and not err:
                check("mail/receipt", "DELIVERED at " in text and "ai-" + peer + " was given it in a turn." in text)
            if name == "nexus_health":
                check("health/facts", "0 messages waiting for this turn." in text and "Sub-agents: none running" in text)
            if name == "nexus_version":
                check("client/version", "client: " in text and "version not reported" not in text, repr(text[:155]))
            if name in ("project_shell", "nexus_source", "nexus_ssh", "nexus_github", "nexus_sprint",
                        "nexus_registry", "nexus_cairn", "nexus_roadmap", "nexus_fleet", "nexus_sandbox",
                        "nexus_go_cache_clean"):
                check(key + "/prose", not err and words in text, repr(text[:126]))


def notices(state):
    received = (state / "recipient").read_text()
    delivered = [json.loads(line.split(" ", 6)[6]) for line in received.splitlines()
                 if line.startswith("TURN ") and "TOOL_BODY" in line]
    check("tool/mail", len(delivered) == 1 and
          any("TOOL_BODY " + words in value for value in strings(delivered[0])))
    sender_id = (state / "sender").read_text()
    prev = ""
    for stage in "reply note timer repeat peer batch compact account restart goal later child recovery ended".split():
        view = (state / ("view-" + stage)).read_text()
        wire = (state / ("wire-" + stage)).read_text()
        frames = [json.loads(s.split(" ", 6)[6]) for s in wire[len(prev):].splitlines() if s.startswith("TURN ")]
        prev = wire
        fields = ["\n".join(strings(frame)) for frame in frames]
        lines = "\n".join(fields)
        print("STAGE", mode, seat, stage, "frames", len(fields))
        if stage == "child" and seat == "grok":
            clear = next((i for i, f in enumerate(fields) if "/goal clear" in f), -1)
            parent = next((i for i, f in enumerate(fields) if "DAY_PARENT" in f), -1)
            check("goal/clear-first", 0 <= clear < parent, clear, parent)
        if stage == "reply":
            check("reply/prose", words in view, repr(view[-120:]))
        elif stage == "note":
            check("note/prose", "DAY_NOTE " + words in lines)
        elif stage in ("timer", "repeat", "peer", "batch"):
            check(stage + "/prose", sum(max((s.count(plain) for s in strings(f)), default=0) for f in frames)
                  == (3 if stage == "batch" else 1))
            if stage == "timer":
                check(stage, "Note from ai-" + seat + ", set for " in lines and "DAY_TIMER" in lines)
            elif stage == "repeat":
                check(stage, "Timer from ai-" + seat + ", due " in lines and
                      "repeating every 5m (key notes; set " in lines and
                      "which cancel takes to stop it)" in lines and "DAY_REPEAT" in lines)
            elif stage == "peer":
                print("HEADER", seat, repr(lines[lines.find("Nexus message from "):][:195]))
                for part in ["Nexus message from ai-" + peer + " (id ", "Sent: ", "Reply address: nexus-ai-" + peer + "-" + sender_id + "\n",
                             "What ai-" + peer + " wrote is between the two lines", "DAY_PEER"]:
                    check(stage + "/" + part, part in lines)
            else:
                batch = [x for x in fields if "DAY_BATCH_" in x]
                check("batch/one", len(batch) == 1, len(batch))
                check("batch/prefix", ("3 messages from other AIs waited for you. They are given here together, "
                                       "oldest first, each with the time it was sent. nexus does not decide whether a "
                                       "later one replaces an earlier one: each stands as written, unless its own "
                                       "words say otherwise.") in lines)
                parts = [s for i in range(1, 4) for s in (f"[{i} of 3]", f"DAY_BATCH_{i}")]
                pos = [lines.find(p) for p in parts]
                check("batch/dividers", min(pos) >= 0 and pos == sorted(pos), pos)
                order = pos[1::2]
                check("batch/order", min(order) >= 0 and order == sorted(order), order)
        elif stage == "compact":
            check(stage, "The person compacted this conversation at " in lines)
        elif stage == "account":
            check(stage, "AFTER_account" in lines and "Switched to another account. Please continue" in lines)
            print("SWITCH", seat, repr(lines[-310:]))
        elif stage == "restart":
            check(stage, "ready for your next prompt" in view and "AFTER_restart" in lines)
        elif stage == "goal":
            check(stage, "DAY_GOAL" in lines)
            if seat == "codex":
                check("goal/set", "thread/goal/set" in lines)
            if seat in ("claude", "grok"):
                check("goal/command", "/goal DAY_GOAL" in lines)
        elif stage == "later":
            check("goal/reminder", sum("DAY_GOAL" in frame for frame in fields) == int(seat in ("muse", "antigravity")))
        elif stage == "recovery":
            check("restart/continuation", sum("The session was interrupted. Please continue" in f for f in fields) == 1)
            check("child/notice", "[nexus: notice ended-work-" in lines and "of your harness:" in lines and
                  "nexus started none of it again for you" in lines and "outcome unknown" in lines)
            print("RECOVERY", mode, seat, "notice", "notice ended-work-" in lines, "continuation",
                  sum("The session was interrupted. Please continue" in f for f in fields))
        elif stage == "ended":
            check("restart/once", "The session was interrupted. Please continue" not in lines and
                  "notice ended-work-" not in lines and "AFTER_CHILD" in lines)


with tempfile.TemporaryDirectory(prefix="tool-day-") as tmp:
    root = Path(tmp)
    state = root / "state"
    # Only inert text, like engine_fleet_read_functional_test.cpp. No real login.
    fixture_dir = state / "login-home/.ssh"
    fixture_dir.mkdir(parents=True)
    dummy = fixture_dir / ("ai-" + seat + "-pq")
    dummy.write_text("tool-day-inert-placeholder\n")
    dummy.chmod(0o600)
    (fixture_dir / "nova-fleet.known_hosts").write_text("fixture ssh-ed25519 AAAAfixture\n")
    if mode == "control":
        (state / "control").touch()
    source = state / "build/drivers/source"
    source.mkdir(parents=True)
    (source / "notes.txt").write_text(words + "\n")
    (source / "NEXUS-SOURCE").write_text("commit 0123abc\nchanges none\nversion 1.0.80\nfiles 2\n")
    config = state / "nexus-config"
    config.mkdir()
    (config / "nova-registry.json").write_text(json.dumps({"dsn": "postgres://reader@db.fixture.test/fleet"}))
    helpers = state / "bin"
    helpers.mkdir()
    for suffix in ("config sprint reserve secrets registry cairn roadmap fleet sandbox go-cache-clean tools").split():
        for prefix in ("nova-", "nexus-"):
            stub = helpers / (prefix + suffix)
            stub.write_text("#!/bin/sh\nexit 126\n")
            stub.chmod(0o755)
    fake_gh = helpers / "gh"
    fake_gh.write_text("#!/bin/sh\nexit 126\n")
    fake_gh.chmod(0o755)
    cache = state / "cache"
    cache.mkdir()
    (cache / "README").write_text("This directory holds cached build artifacts from the Go build system.\n")
    invalid["nexus_go_cache_clean"]["cache"] = str(cache)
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
    if not (state / "view-ended").exists():
        raise SystemExit("Day stopped before the last capture")
    compare(state, requests)
    notices(state)
    # Ten tool results, plus project_shell where present, reply, self note,
    # bus receipt, received body, one-shot, repeating timer, peer and batch.
    check("prose-total", prose_checks == 18 + int("project_shell" in catalog), prose_checks)
    print("RESULT", mode, seat, "prose_checks", prose_checks, "expected", len(catalog), "calls", len(requests)-1, "failures", len(bad))
    sys.exit(int(bool(bad)))
