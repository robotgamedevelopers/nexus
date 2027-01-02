"""Offline functional-test peer. Refuses a wrong prompt, identity, route or session."""

import json
import os
import signal
import subprocess
import sys
import threading
import time
from pathlib import Path

mode = Path(sys.argv[0]).name
home = Path(os.environ["HOME"])
assert home.name in {"sample", "second"} and home.parent.name == mode
# The server's environment never reaches a harness: the driver gives it its own (account_runtime.process_env).
assert not {"META_API_KEY", "OPENAI_API_KEY", "GEMINI_API_KEY", "XAI_API_KEY", "SSH_AUTH_SOCK",
            "OPENAI_BASE_URL", "NEXUS_SIGNIN_SOCKET", "NEXUS_TEST_SECRET", "ANTHROPIC_API_KEY", "GH_TOKEN",
            "GITHUB_TOKEN", "AWS_ACCESS_KEY_ID", "AWS_SECRET_ACCESS_KEY", "AWS_SESSION_TOKEN", "NOVA_SECRETS_PASSPHRASE",
            "DATABASE_PASSWORD", "NEXUS_SERVER_ONLY"}.intersection(os.environ)
assert os.environ["XDG_CONFIG_HOME"] == str(home / ".config")
if sys.argv[1:] == ["--version"]:
    # The driver's --check starts the harness this way only. The account home's version-mode file, written by the
    # test, chooses how the start goes wrong; absent, the harness answers as a working one does.
    version_mode = (home / "version-mode").read_text() if (home / "version-mode").exists() else ""
    if version_mode == "signal":
        os.kill(os.getpid(), signal.SIGTERM)
    elif version_mode == "status":
        sys.exit(3)
    elif version_mode == "slow":
        time.sleep(30)
    print("grok 1.0.88 (2fe3608f7398)" if mode == "grok" else mode + " 1.0.0", flush=True)
    sys.exit(0)
if sys.argv[1:2] == ["sandbox"]:
    # The driver's --check asks Codex's sandbox whether the AI can write its checkout's .git: a profile that names .git
    # writable can, as Codex itself decides; the commit-mode file, written by the test, says the sandbox refuses.
    assert mode == "codex" and "--" in sys.argv
    if (home / "commit-mode").exists():
        print("touch: .git/nexus-check.lock: Operation not permitted", file=sys.stderr)
        sys.exit(1)
    profile = " ".join(sys.argv[2:sys.argv.index("--")])
    if '.git"="write"' not in profile:
        sys.exit(1)
    os.execv(sys.argv[sys.argv.index("--") + 1], sys.argv[sys.argv.index("--") + 1:])
if mode == "codex":
    assert os.environ["CODEX_HOME"] == str(home / ".codex")
elif mode == "grok":
    assert os.environ["GROK_HOME"] == str(home / ".grok") and os.environ["GROK_AGENT"] == "nexus-conversation"
    # Grok's own memory switch (--no-memory), for a test to see.
    if "GROK_MEMORY" in os.environ:
        (home / "grok-memory").write_text(os.environ["GROK_MEMORY"])
elif mode == "muse":
    assert os.environ["TBH_CREDENTIAL_BACKEND"] == "file"
elif mode == "antigravity":
    assert os.environ["TMPDIR"] == str(home / "tmp")
# The sub-agent limit as the driver handed it (nexus_rpc.subagent_limit): each -c setting of it on the command line and
# each variable of it in the environment, for a test to read.
_limit_args = [part for i, part in enumerate(sys.argv[1:], 1)
               if any(k in part for k in ("max_concurrent_threads_per_session", "execution_capacity"))
               or (part == "-c" and i + 1 < len(sys.argv)
                   and any(k in sys.argv[i + 1] for k in ("max_concurrent_threads_per_session", "execution_capacity")))]
(home / "subagent-limit.json").write_text(json.dumps({
    "args": _limit_args, "env": {k: v for k, v in os.environ.items() if k.endswith("MAX_CONCURRENT_SUBAGENTS")}}))
session = "provider-session" if home.name == "sample" else "provider-second-session"
if (home / "session-id").exists():
    # A test's own session id, where the driver reads the id's form (Muse's session log is found by a UUID).
    session = (home / "session-id").read_text().strip()
pending = []
held = None         # a steered turn's end, until its steers came (turn/steer)
steers_left, refuse = 0, False
acp_held = None     # the id of an ACP prompt held open until its steers came
agy_lock = threading.Lock()
agy_generating_id = None
agy_cancelled = set()
session_open = False
began = False      # this process began the conversation, and no prompt has gone to it yet
bad = (home / "signed-out").exists()


def check_context(instructions):
    # Each startup text the harness is given, for a test to read what it said (the AI's memory among it).
    with open(home / "instructions.jsonl", "a") as f:
        f.write(json.dumps(instructions) + "\n")
    if (home / "primary-instructions").exists():
        # The primary context, then the file-access rule every session carries (nexus_rpc/file-access-rule.txt).
        primary, rule = instructions.rstrip("\n").split("\n\n", 1)
        assert primary == (home / "primary-instructions").read_text()
        assert rule.startswith("File access (nexus, a standing rule):") and "\n\n" not in rule
        return
    assert instructions.startswith("Standing instructions from a synthetic home.\n\n")
    assert "If they choose Nova Seed" in instructions
    assert "https://github.com/mas-bandwidth/nova and its docs/SEED-CORE.md" in instructions


def write_out(obj):
    with agy_lock:
        print(json.dumps(obj), flush=True)


def event(method, **params):
    write_out({"method": method, "params": params})


def agy_async_step(req_id, label, delay_s, finish_when_done):
    global agy_generating_id, acp_held
    step_s = max(delay_s / 3.0, 0.01)
    event("session/update", sessionId=session,
          update={"sessionUpdate": "agent_thought_chunk", "content": {"type": "text", "text": f"think:{label}"}})
    time.sleep(step_s)
    with agy_lock:
        if req_id in agy_cancelled:
            return
    tc_id = f"parent-tc-{req_id}"
    event("session/update", sessionId=session,
          update={"sessionUpdate": "tool_call", "toolCallId": tc_id, "name": "nexus_bus_send", "status": "in_progress"})
    time.sleep(step_s)
    with agy_lock:
        if req_id in agy_cancelled:
            return
    event("session/update", sessionId=session,
          update={"sessionUpdate": "tool_call_update", "toolCallId": tc_id, "name": "nexus_bus_send", "status": "completed"})
    time.sleep(step_s)
    with agy_lock:
        if req_id in agy_cancelled:
            return
        print(json.dumps({"method": "session/update", "params": {
            "sessionId": session,
            "update": {"sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": f"ack:{label}\n"}},
        }}), flush=True)
        if agy_generating_id == req_id:
            agy_generating_id = None
        if finish_when_done and acp_held == req_id:
            print(json.dumps({"id": acp_held, "result": {"stopReason": "end_turn"}}), flush=True)
            acp_held = None


# Antigravity's ACP lists the effort levels of the session's current model only.
LEVELS = {"gemini-4-neon": ["low", "medium", "high", "xhigh"], "gemini-4-carbon": ["low", "medium", "high"],
          "gemini-pro-orchestrator": []}
model, effort = "gemini-4-neon", None


def config_options():
    options = [{"id": "model", "category": "model", "currentValue": model,
                "options": [{"value": name, "name": name} for name in LEVELS]}]
    if LEVELS[model]:
        options.append({"id": "thought_level", "category": "thought_level", "currentValue": effort or LEVELS[model][0],
                        "options": [{"value": level, "name": level} for level in LEVELS[model]]})
    return options


def record(call):
    with open(home / "config-calls.jsonl", "a") as f:
        f.write(json.dumps(call) + "\n")


def chose(model):
    """A model the driver selected on the session (Muse's setModel, ACP's set_model) or gave with a Codex turn."""
    with open(home / "model-calls.jsonl", "a") as f:
        f.write(json.dumps(model) + "\n")


# Grok lists its model as a config option (fixtures/grok-1.0.88-*.json); with this file it lists the levels above too.
acp_options = mode == "antigravity" or (home / "acp-config-options").exists()


# What Go's regexp (RE2) does not have: Antigravity compiles every pattern with it as it builds the toolbox, and one it
# refuses fails the whole toolbox (2026-12-01). The full check is tools/schemacheck's; this is the fake's stand-in.
NOT_RE2 = (r"\(\?[=!]", r"\(\?<[=!]", r"\(\?>", r"(?<!\\)(?:\\\\)*\\[1-9]", r"(?<!\\)[*+?}]\+")


def patterns_of(schema):
    if isinstance(schema, dict):
        if isinstance(schema.get("pattern"), str):
            yield schema["pattern"]
        yield from schema.get("patternProperties", {}) or {}
        for key, value in schema.items():
            if key in ("properties", "patternProperties", "$defs"):
                for sub in value.values():
                    yield from patterns_of(sub)
            elif key in ("items", "additionalProperties", "anyOf", "allOf", "oneOf"):
                for sub in value if isinstance(value, list) else [value]:
                    yield from patterns_of(sub)


HELD = []


def toolbox():
    """The harness's toolbox, built as a session opens, as each harness does: the driver's MCP server (the socket the
    driver gave the harness, recorded in mcp-socket by test_driver.run_fixture) asked initialize and tools/list, and
    each tool's schema taken or refused. Returns the error a harness ends the session with, or None. The tools listed
    go to toolbox.json for the test."""
    named = home / "mcp-socket"
    if not named.exists():
        return None
    import re
    import socket as sockets
    # Held open for the life of the process, as a harness holds its MCP server's connection: one that ends while the
    # harness runs on is a drop the driver brings back (tool_link.ToolLink.closed).
    s = sockets.socket(sockets.AF_UNIX)
    HELD.append(s)
    s.connect(named.read_text())
    stream = s.makefile("rw")
    HELD.append(stream)

    def call(n, method, params):
        stream.write(json.dumps({"jsonrpc": "2.0", "id": n, "method": method, "params": params}) + "\n")
        stream.flush()
        answer = json.loads(stream.readline())
        assert answer.get("id") == n and "result" in answer, answer
        return answer["result"]
    call(1, "initialize", {"protocolVersion": "2025-06-18", "capabilities": {},
                           "clientInfo": {"name": mode, "version": "1"}})
    stream.write(json.dumps({"jsonrpc": "2.0", "method": "notifications/initialized"}) + "\n")
    stream.flush()
    tools = call(2, "tools/list", {})["tools"]
    (home / "toolbox.json").write_text(json.dumps([t["name"] for t in tools]))
    for tool in tools:
        schema = tool.get("inputSchema")
        bad = not isinstance(schema, dict) or schema.get("type") != "object"
        if mode == "antigravity" and not bad:
            bad = any(re.search(construct, p) for p in patterns_of(schema) for construct in NOT_RE2)
        if bad:
            return ("agent executor error: building toolbox: tool mcp_nexus_project_" + tool["name"] +
                    " advertises an invalid parameter schema")
    return None


# A held step in a test's notifications: wait until the file it names exists (fake_harness's own, never a method).
AWAIT = "fake/await-file"


def wait_for(path):
    while not os.path.exists(path):
        time.sleep(0.02)


prompts = 0
for line in sys.stdin:
    msg = json.loads(line)
    if "method" not in msg:
        continue    # the answer to a request of the fake's (an approval a script sent)
    m = msg["method"]
    p = msg.get("params", {})
    if "id" not in msg:
        continue
    with open(home / "methods.log", "a") as f:
        f.write(m + "\n")
    result = {}
    if (home / "auth-required").exists() and m in {"account/read", "session/new", "session/start"}:
        # The answer a harness gives when its login could not be checked, a lost login or a network that is not there
        # (reach.py); the file's text, if any, is what it wrote to stderr first (agy: "token may still be valid").
        said = (home / "auth-required").read_text()
        if said:
            print(said, file=sys.stderr, flush=True)
        print(json.dumps({"id": msg["id"], "error": {"code": -32000, "message": "Authentication required"}}), flush=True)
        continue
    if m == "initialize":
        result = {
            "authMethods": [{"id": "cached_token"}] if not bad else [],
            "agentCapabilities": {
                "promptCapabilities": {"embeddedContext": True, "image": True},
                "_meta": {"antigravity": {"systemPrompt": {"append": True}}},
            },
        }
    elif m == "model/list":
        result = {"models": [{"modelId": "one", "variants": ["high"], "isDefault": True}]} if mode == "muse" else {
            "data": [{"id": "one", "supportedReasoningEfforts": [{"reasoningEffort": "high"}], "isDefault": True}]}
    elif m == "account/read":
        if (home / "temporary-auth-error").exists():
            print(json.dumps({"id": msg["id"], "error": {"code": -32000, "message": "auth server timed out"}}), flush=True)
            continue
        result = {"account": {"type": "apiKey" if bad else "chatgpt", "planType": "plus"}}
        if mode == "muse":
            result = {"state": "loggedOut" if bad else "accountLogin", "credentialRequired": True}
    elif m == "account/rateLimits/read":
        result = {"rateLimits": {"primary": {"windowDurationMins": 300, "usedPercent": 37}, "credits": {"hasCredits": True}}}
    elif m == "_x.ai/billing":
        # grok 1.0.88's BillingConfigResponse: the tier and, in config, the plan's BillingConfig, whose
        # creditUsagePercent is the included credits used in currentPeriod (xai-grok-shell extensions/billing.rs).
        result = {"config": {}}
        if session_open:
            result = {"subscription_tier": "free" if bad else "SuperGrok", "on_demand_enabled": False,
                      "config": {"creditUsagePercent": 37.4, "isUnifiedBillingUser": True,
                                 "currentPeriod": {"start": "2026-11-30T00:00:00Z", "end": "2026-12-07T00:00:00Z"}}}
    elif m == "usage/refresh":
        result = {"subscriptionActive": not bad, "tierName": "test-subscription"}
    elif m == "usage/read":
        result = {"usage": {"weekly": {"usedPercent": 112}}}
    elif m in {
        "thread/start",
        "thread/resume",
        "session/new",
        "session/start",
        "session/load",
        "session/resume",
    }:
        if (home / "session-refused").exists():
            print(json.dumps({"id": msg["id"], "error": {"code": -32602, "message": "workspace root is not allowed"}}),
                  flush=True)
            continue
        resume = p.get("threadId") or p.get("sessionId")
        if resume == "missing":
            print(json.dumps({"id": msg["id"], "error": {"message": "session not found"}}), flush=True)
            continue
        assert resume in (None, session)
        refused = toolbox()
        if refused:
            print(json.dumps({"id": msg["id"], "error": {"code": -32603, "message": refused}}), flush=True)
            continue
        session_open = True
        began = m in {"session/new", "session/start"}
        # What the harness holds of the conversation, as a resume would give it back (test_driver
        # test_context_survives_a_stop): the prompts of this session so far, kept across the fake's processes.
        transcript = home / "transcript.jsonl"
        history = [json.loads(line)["prompt"] for line in transcript.read_text().splitlines()] if transcript.exists() else []
        with open(home / "resumes.jsonl", "a") as f:
            f.write(json.dumps({"method": m, "id": resume, "history": history}) + "\n")
        if mode == "codex":
            assert p["approvalPolicy"] == "never" and p["permissions"] == "nexus-chat"
            assert "sandbox" not in p
            check_context(p["developerInstructions"])
            assert p["modelProvider"] == "openai"
        if mode in {"antigravity", "grok"}:
            # The account's room, or with the driver's tools a room of the conversation's own inside it.
            room = (home / "room").resolve()
            assert Path.cwd() in (room, *room.iterdir()) and Path(p["cwd"]).resolve() == Path.cwd()
        if mode == "muse":
            assert Path.cwd() == (home / "room").resolve()
            if m == "session/start":
                assert Path(p["workspaceRoot"]) == home / "room"
            else:
                # A pasted image Muse can no longer read is a marker on resume, never a lost conversation.
                assert p.get("missingInputAssets") == "report"
        if mode == "antigravity" and not (home / "catalog-only").exists():
            # A catalog refresh (refresh_catalog.account_catalog) opens a session for its models alone, with no AI.
            check_context(p["_meta"]["antigravity"]["systemPrompt"]["append"])
            # Where each conversation runs, and whether its room holds the sub-agent type, for the test to compare.
            with open(home / "rooms.jsonl", "a") as f:
                worker = Path(p["cwd"]) / ".agents/agents/nexus-worker/agent.md"
                f.write(json.dumps({"method": m, "cwd": p["cwd"], "worker": worker.is_file()}) + "\n")
        result = {
            "approvalPolicy": "never",
            "activePermissionProfile": {"id": "other" if (home / "wrong-profile").exists() else "nexus-chat"},
            "cwd": p.get("cwd"),
            "runtimeWorkspaceRoots": p.get("runtimeWorkspaceRoots"),
            "sessionId": session,
            "thread": {"id": session},
            "session": {"sessionId": session},
            "viewCursor": "0",
            "_meta": {"antigravity": {"tier": {"name": "free" if bad else "Google AI Pro"}}},
        }
        if mode == "codex" and m == "thread/resume" and p.get("excludeTurns") is not True:
            # Codex 0.167 sends a resumed thread's whole history in this one response line unless excludeTurns is
            # set: past 4 MiB for Stella's thread on 2026-11-30, the driver's old line limit.
            result["thread"]["turns"] = [{"id": "old", "items": [{"type": "agentMessage", "text": "x" * (5 << 20)}]}]
        if mode in {"antigravity", "grok"} and m == "session/load":
            # ACP load replays the conversation's history as session/update notifications before its answer: past
            # 4096 for Johnny's Grok conversation on 2026-12-01, which the driver once buffered and then refused.
            for i in range(5000):
                print(json.dumps({"method": "session/update", "params": {"sessionId": session, "update": {
                    "sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": f"old {i}"}}}}),
                      flush=False)
        if acp_options:
            model, effort = "gemini-4-neon", None
            result["configOptions"] = config_options()
    elif m == "session/set_config_option" and acp_options:
        assert p["sessionId"] == session
        record({"on": model, p["configId"]: p["value"]})
        if p["configId"] == "model":
            assert p["value"] in LEVELS
            model, effort = p["value"], None
        else:
            assert p["configId"] == "thought_level" and p["value"] in LEVELS[model]
            effort = p["value"]
            if (home / "revert-once").exists() or (home / "revert-always").exists():
                (home / "revert-once").unlink(missing_ok=True)
                model, effort = "gemini-4-carbon", "high"
            elif (home / "ignore-effort").exists():
                effort = "high"
        result = {"configOptions": config_options()}
    elif m == "subagent/list" and mode == "muse":
        # The driver reads the roster at each host's start (backends.muse_sweep): a test's roster, else none.
        assert p["sessionId"] == session
        roster = home / "muse-roster.json"
        result = {"subagents": json.loads(roster.read_text()) if roster.exists() else []}
    elif m == "subagent/close" and mode == "muse":
        assert p["sessionId"] == session and isinstance(p["commandId"], str) and isinstance(p["reason"], str)
        with open(home / "closed.jsonl", "a") as f:
            f.write(json.dumps(p["subagentId"]) + "\n")
        with open(home / "close-reasons.jsonl", "a") as f:
            f.write(json.dumps(p["reason"]) + "\n")
        result = {"commandId": p["commandId"], "status": "accepted"}
    elif m == "mcpServer/reconnect" and mode == "muse":
        # The driver's answer to a forfeit (tool_link): recorded for the test; refused while reconnect-refuse exists.
        assert p["sessionId"] == session and p["server"] == "nexus"
        with open(home / "reconnects.jsonl", "a") as f:
            f.write(json.dumps(p) + "\n")
        if (home / "reconnect-refuse").exists():
            print(json.dumps({"id": msg["id"], "error": {"code": -32000, "message": "server failed to start"}}),
                  flush=True)
            continue
        result = {"reconnected": True}
    elif m == "session/setModel":
        # Muse takes a WireModelTarget struct ({"modelId", ...}, schema ModelSelection), never a bare string: 1.4.7 and
        # 1.4.25 both refuse one with -32602 (probed 2026-12-08, Aurora down on muse-spark-1.3).
        if not isinstance(p.get("model"), dict) or not isinstance(p["model"].get("modelId"), str):
            print(json.dumps({"id": msg["id"], "error": {"code": -32602, "message": "Invalid params: session/setModel "
                  f"invalid params: invalid type: {json.dumps(p.get('model'))}, expected struct WireModelTarget"}}),
                  flush=True)
            continue
        chose(p["model"]["modelId"])
    elif m == "session/set_model":
        chose(p.get("modelId", p.get("model")))
    elif acp_held is not None and (m == "_x.ai/interject" or (m == "session/prompt" and mode == "antigravity")):
        # Into the running prompt, recorded for the test: Grok's interject answers at once
        # (fixtures/grok-1.0.88-interject-wait.json); a second prompt makes Antigravity answer the first one and run
        # on in this one, which it answers when that turn ends
        # (fixtures/antigravity-1.5.16-subagent-prompt-during.json). The held prompt ends once the expected steers came.
        assert p["sessionId"] == session
        said = p["text"] if m == "_x.ai/interject" else [x["text"] for x in p["prompt"] if x.get("type") == "text"]
        if m == "session/prompt":
            imgs = [f"{x.get('mimeType')};{x.get('data')}" for x in p["prompt"] if x.get("type") == "image"]
            if imgs:
                with open(home / "steered-images.jsonl", "a") as f:
                    f.write(json.dumps(imgs) + "\n")
        if m == "session/prompt" and mode == "antigravity" and (home / "agy-inflight-ms").exists():
            delay_s = int((home / "agy-inflight-ms").read_text()) / 1000.0
            with agy_lock:
                if agy_generating_id is not None:
                    agy_cancelled.add(agy_generating_id)
                    with open(home / "preempted.jsonl", "a") as pf:
                        pf.write(json.dumps(agy_generating_id) + "\n")
                    print(json.dumps({"id": agy_generating_id,
                                      "error": {"code": -32603, "message": "prompt cancelled mid-flight"}}), flush=True)
                else:
                    print(json.dumps({"id": acp_held, "result": {"stopReason": "end_turn"}}), flush=True)
                with open(home / "steered.jsonl", "a") as f:
                    f.write(json.dumps(said) + "\n")
                acp_held = msg["id"]
                agy_generating_id = msg["id"]
                steers_left -= 1
                done_after = steers_left <= 0
            threading.Thread(target=agy_async_step, args=(msg["id"], said[0], delay_s, done_after), daemon=True).start()
            continue
        with open(home / "steered.jsonl", "a") as f:
            f.write(json.dumps(said) + "\n")
        if m == "_x.ai/interject":
            assert mode == "grok" and isinstance(p["interjectionId"], str)
            write_out({"id": msg["id"], "result": {"result": {"status": "queued"}}})
        else:
            write_out({"id": acp_held, "result": {"stopReason": "end_turn"}})
            acp_held = msg["id"]
        steers_left -= 1
        if steers_left == 0:
            event("session/update", sessionId=session,
                  update={"sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": "Steered ✅"}})
            write_out({"id": acp_held, "result": {"stopReason": "end_turn"}})
            acp_held = None
        continue
    elif m == "turn/steer" and mode in {"codex", "muse"}:
        # Into the running turn, naming it; recorded for the test. A refusal is as for a turn that ended first
        # (fixtures/codex-0.167.2-steer-late.json, fixtures/muse-1.4.25-steer-late.json).
        assert p["expectedTurnId"] == "t" and p.get("threadId" if mode == "codex" else "sessionId") == session
        assert held is not None
        with open(home / "steered.jsonl", "a") as f:
            f.write(json.dumps([x["text"] for x in p["input"] if x.get("type") == "text"]) + "\n")
        steers_left -= 1
        if steers_left == 0:
            pending, held = held, None
        if refuse:
            print(json.dumps({"id": msg["id"], "error": {"code": -32600, "message": "no active turn to steer"}}),
                  flush=True)
            for method, params in pending:
                event(method, **params)
            pending = []
            continue
        result = {"turnId": "t"}
        if mode == "muse":
            result = {"commandId": p["commandId"], "status": "accepted", "turnId": "t"}
    elif m in {"session/prompt", "turn/start"}:
        parts = p.get("input", p.get("prompt"))
        # The AI's standing instructions go to Grok and Muse with the first prompt of a conversation the driver began,
        # and with no other: each prompt says whether it carried them, for the test to compare.
        carried = False
        if mode == "grok" and parts[0].get("type") == "resource":
            check_context(parts[0]["resource"]["text"])
            carried = True
        if mode == "muse" and len(parts) > 1:
            check_context(parts[0]["text"])
            carried = True
        if mode in {"grok", "muse"}:
            with open(home / "contexts.jsonl", "a") as f:
                f.write(json.dumps({"began": began, "carried": carried}) + "\n")
            began = False
        texts = [x["text"] for x in parts if x.get("type") == "text"]
        prompt = texts[-1].split(" incoming/")[0]
        if prompt.startswith("(nexus: if Antigravity told you"):
            # The driver's note on agy's restart notice (backends.reload_note), ahead of the server's prompt.
            prompt = prompt.split("\n\n", 1)[1]
        assert prompt in ("Example?", "hold", "hold-tool", "steer-wait", "steer-refuse") or (home / "any-prompt").exists()
        prompts += 1
        with open(home / "transcript.jsonl", "a") as f:
            f.write(json.dumps({"session": session, "prompt": prompt}) + "\n")
        # The pasted images given with the prompt, as the harness took them, and the text it read.
        (home / "images.json").write_text(json.dumps({"text": texts[-1], "images": [
            x.get("url") or (f"{x['mediaType']};{x['width']}x{x['height']};{x['base64Data']}" if mode == "muse"
                             else x.get("mimeType") + ";" + x.get("data"))
            for x in parts if x.get("type") == "image"]}))
        (home / "sent").touch()
        if mode == "codex" and "model" in p:
            chose(p["model"])
        if mode in {"codex", "muse"} and m == "turn/start":
            with open(home / "turn-efforts.jsonl", "a") as f:
                f.write(json.dumps(p.get("effort", p.get("reasoningEffort"))) + "\n")
        if acp_options:
            record({"prompt": model, "effort": effort})
        scenario = home / "prompt-errors.json"
        if scenario.exists():
            fault = json.loads(scenario.read_text())
            for notification in fault.get("events", []):
                event(notification["method"], **notification["params"])
            # Approval requests the harness makes in the prompt, as Grok asks before a tool call: each answer the
            # driver gives is kept for the test.
            for n, ask in enumerate(fault.get("permissions", []), 1):
                write_out({"jsonrpc": "2.0", "id": f"perm-{n}", "method": "session/request_permission", "params": ask})
                answer = json.loads(sys.stdin.readline())
                with open(home / "permission-answers.jsonl", "a") as f:
                    f.write(json.dumps(answer) + "\n")
            for notification in fault.get("after_permission", []):
                event(notification["method"], **notification["params"])
            # The harness dies in the prompt, with no result.
            if "exit" in fault:
                os._exit(fault["exit"])
            # No response: the harness holds the prompt open, as agy may after its agent executor error.
            if "response" in fault:
                print(json.dumps({"id": msg["id"], **fault["response"]}), flush=True)
                for notification in fault.get("after_response", []):
                    event(notification["method"], **notification["params"])
            continue
        if prompt == "hold-tool":
            # A tool command started in a process group of its own, as Codex starts a shell command.
            tool = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(60)"], start_new_session=True)
            (home / "tool-pid").write_text(str(tool.pid))
        if prompt in ("hold", "hold-tool"):
            time.sleep(50)
        if m == "session/prompt":
            if prompt == "steer-wait":
                # The prompt stays open until the steers the test expects come (above), after the test's notifications
                # for it (an Antigravity sub-agent started, say, which keeps agy's prompt open while it runs).
                scripted = home / "acp-events.json"
                for e in json.loads(scripted.read_text()) if scripted.exists() else []:
                    event(e["method"], **e["params"])
                steers_left = int((home / "steers").read_text()) if (home / "steers").exists() else 1
                if mode == "antigravity" and (home / "agy-inflight-ms").exists():
                    delay_s = int((home / "agy-inflight-ms").read_text()) / 1000.0
                    with agy_lock:
                        acp_held = msg["id"]
                        agy_generating_id = msg["id"]
                    threading.Thread(target=agy_async_step, args=(msg["id"], "P0", delay_s, False), daemon=True).start()
                    continue
                acp_held = msg["id"]
                continue
            # A test's notifications for the prompt (a Grok turn's sub-agents, say), sent before its result.
            scripted = home / "acp-events.json"
            for e in json.loads(scripted.read_text()) if scripted.exists() else []:
                event(e["method"], **e["params"])
            event(
                "session/update",
                sessionId=session,
                update={
                    "sessionUpdate": "agent_message_chunk",
                    "content": {"type": "text", "text": "Reply ✅"},
                },
            )
            result = {"stopReason": "end_turn"}
            # A test's fields of the prompt's result (its usage, say).
            extra = home / "prompt-result.json"
            if extra.exists():
                result.update(json.loads(extra.read_text()))
        elif mode == "codex":
            reply = ("item/completed", {"threadId": session, "turnId": "t",
                                        "item": {"type": "agentMessage", "text": "Reply ✅"}})
            pending = []
            held_turn = home / "turn-hold.json"
            if held_turn.exists():
                # A test's turn held open (link_e2e swap_keeps_work): the turn's start answered, its "before"
                # notifications sent (a sub-agent started, a first reply), then nothing until the file "await" names
                # exists, then the reply and the turn's end. Taken once: a later process (a driver started again)
                # answers as ever.
                spec = json.loads(held_turn.read_text())
                held_turn.rename(home / "turn-hold.used")
                pending = [(e["method"], e["params"]) for e in spec["before"]] + [(AWAIT, spec["await"]), reply]
            else:
                event(reply[0], **reply[1])
            # A test's notifications for the turn (its agents, say), sent before the turn completes.
            scripted = home / "codex-events.json"
            if scripted.exists():
                pending += [(e["method"], e["params"]) for e in json.loads(scripted.read_text())]
            pending.append(("turn/completed", {"threadId": session, "turn": {"id": "t", "status": "completed"}}))
            result = {"turn": {"id": "t"}}
        else:
            event(
                "item/completed",
                sessionId=session,
                item={"turnId": "t", "kind": "agentMessage", "text": "Reply ✅"},
            )
            # A test's notifications for the turn (its subagent items, say), sent before the turn completes.
            scripted = home / "muse-events.json"
            pending = [(e["method"], e["params"]) for e in json.loads(scripted.read_text())] if scripted.exists() else []
            pending.append(("turn/completed", {"sessionId": session, "turnId": "t", "terminal": "completed"}))
            result = {"turnId": "t"}
        if prompt in ("steer-wait", "steer-refuse"):
            # The turn stays open until the steers the test expects come (turn/steer, above), as a turn waiting on a
            # sub-agent does (fixtures/codex-0.167.2-steer-wait.json, fixtures/muse-1.4.25-steer-wait.json).
            held, pending = pending, []
            steers_left = int((home / "steers").read_text()) if (home / "steers").exists() else 1
            refuse = prompt == "steer-refuse"
    # A test's answers to the usage reads (usage/read, usage/refresh, account/rateLimits/read, _x.ai/billing): each
    # method's fields replace those above.
    answers = home / "usage-answers.json"
    if answers.exists() and m in json.loads(answers.read_text()):
        result = {**result, **json.loads(answers.read_text())[m]}
    print(json.dumps({"id": msg["id"], "result": result}), flush=True)
    for method, params in pending:
        if method == AWAIT:
            wait_for(params)
        else:
            event(method, **params)
    pending = []
    # A test's notifications after the first turn has ended, with the harness kept: sub-agents that outlived it.
    later = home / "after-turn.json"
    if m in {"session/prompt", "turn/start"} and prompts == 1 and later.exists():
        gate = home / "after-turn-await"
        if gate.exists():
            # Held until the file it names exists (the test's own moment for the sub-agent to finish), and taken once.
            wait_for(gate.read_text().strip())
            later = later.rename(home / "after-turn.used")
        for e in json.loads(later.read_text()):
            event(e["method"], **e["params"])
