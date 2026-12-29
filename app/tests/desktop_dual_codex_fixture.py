#!/usr/bin/env python3
"""Offline Codex app-server fixture for the dual-provider desktop test."""

import json
import os
from pathlib import Path
import sys
import uuid


REPLY_PREFIX = "codex desktop fixture: "
FIRST_PROMPT = "codex first turn"
RESTART_PROMPT = "codex after restart"


def send(**message):
    print(json.dumps({"jsonrpc": "2.0", **message}), flush=True)


def notify(method, **params):
    send(method=method, params=params)


def main():
    if sys.argv[1:3] != ["app-server", "--stdio"]:
        sys.exit("Codex desktop fixture expects app-server --stdio")

    cwd = Path.cwd()
    if cwd.name != "codex-seat":
        sys.exit("Codex desktop fixture must run in codex-seat")
    expected_home = cwd.parent.parent / "harness" / "codex" / "codex-seat"
    if (Path(os.environ["HOME"]).resolve() != expected_home or
            Path(os.environ["CODEX_HOME"]).resolve() != expected_home / ".codex"):
        sys.exit("Codex desktop fixture requires the isolated Codex account home")
    thread_id = str(uuid.uuid5(uuid.NAMESPACE_URL, f"nexus-desktop-codex:{cwd}"))
    phase = "initialize"
    opened_by = None
    answered = False

    for line in sys.stdin:
        request = json.loads(line)
        method = request.get("method")
        params = request.get("params", {})
        request_id = request.get("id")
        error_code = -32602

        if method == "initialize" and phase == "initialize" and request_id is not None:
            send(id=request_id, result={"userAgent": "nexus-desktop-codex-fixture"})
            phase = "initialized"
            continue
        if method == "initialized" and phase == "initialized" and request_id is None:
            phase = "ready"
            continue
        if phase != "ready":
            error = f"Expected {phase} before {method}"
        elif method == "account/read":
            # Signed in with a paid ChatGPT plan, as nexus reads it before the thread (v1 backends.py:1736-1745).
            send(id=request_id, result={"account": {"type": "chatgpt", "email": "fixture@example.com",
                                                    "planType": "plus"}})
            continue
        elif method in ("thread/start", "thread/resume"):
            if opened_by is not None:
                error = "Thread is already open in this fixture process"
            elif method == "thread/resume" and params.get("threadId") != thread_id:
                error = "thread/resume must use the original fixture thread ID"
            else:
                opened_by = method
                send(id=request_id, result={"thread": {"id": thread_id}})
                continue
        elif method == "turn/start":
            if answered:
                error = "Expected one turn in this fixture process"
            elif opened_by is None or params.get("threadId") != thread_id:
                error = "turn/start must use the open fixture thread ID"
            else:
                prompt = "".join(
                    part.get("text", "")
                    for part in params.get("input", [])
                    if part.get("type") == "text"
                )
                # Nexus can prepend recovery context before the original prompt.
                expected = RESTART_PROMPT if opened_by == "thread/resume" else FIRST_PROMPT
                if prompt.strip().splitlines()[-1:] != [expected]:
                    error = f"Expected {expected!r} after {opened_by}"
                else:
                    answered = True
                    stream_turn(request_id, thread_id, expected)
                    continue
        else:
            error_code = -32601
            error = f"Unsupported method {method}"

        if request_id is None:
            sys.exit(error)
        send(id=request_id, error={"code": error_code, "message": error})


def stream_turn(request_id, thread_id, prompt):
    turn_id = str(uuid.uuid4())
    item_id = f"{turn_id}-reply"
    turn = {"id": turn_id, "status": "inProgress", "items": [], "error": None}
    send(id=request_id, result={"turn": turn})
    notify("turn/started", threadId=thread_id, turn=turn)

    item = {"type": "agentMessage", "id": item_id, "text": ""}
    turn_scope = {"threadId": thread_id, "turnId": turn_id}
    notify("item/started", **turn_scope, item=item)
    for delta in (REPLY_PREFIX, prompt):
        notify("item/agentMessage/delta", **turn_scope, itemId=item_id, delta=delta)
    item["text"] = REPLY_PREFIX + prompt
    notify("item/completed", **turn_scope, item=item)
    notify("turn/completed", threadId=thread_id, turn={**turn, "status": "completed"})


if __name__ == "__main__":
    main()
