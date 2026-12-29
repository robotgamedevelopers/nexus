#!/usr/bin/env python3
"""Synthetic Claude stream-json subprocess for the dual-harness desktop test."""

import argparse
import json
import os
from pathlib import Path
import sys


SESSION_ID = "5dddc49a-57ae-4427-8d37-673db56f4129"
FIRST_PROMPT = "claude first turn"
RESUMED_PROMPT = "claude after restart"


def emit(**message):
    print(json.dumps(message), flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--print", action="store_true", required=True)
    parser.add_argument("--verbose", action="store_true", required=True)
    parser.add_argument("--input-format", choices=["stream-json"], required=True)
    parser.add_argument("--output-format", choices=["stream-json"], required=True)
    parser.add_argument("--resume", choices=[SESSION_ID])
    parser.add_argument("--model")
    # Row 1.13 (app/drivers/wall_spec.cpp claude_turn_flags): partial messages, no settings file, no prompt left
    # waiting, and, the seats here being admin, the permission bypass.
    parser.add_argument("--include-partial-messages", action="store_true", required=True)
    parser.add_argument("--setting-sources", choices=[""], required=True)
    parser.add_argument("--permission-prompts", choices=["none"], required=True)
    parser.add_argument("--permission-mode", choices=["bypassPermissions"], required=True)
    parser.add_argument("--allow-dangerously-skip-permissions", action="store_true", required=True)
    parser.add_argument("--mcp-config")
    args = parser.parse_args()

    if args.mcp_config:
        mcp_doc = json.loads(Path(args.mcp_config).read_text(encoding="utf-8"))
        nexus_srv = (mcp_doc.get("mcpServers") or {}).get("nexus") or {}
        if nexus_srv.get("type") != "stdio" or not nexus_srv.get("command"):
            parser.error("fixture --mcp-config must define stdio mcpServers.nexus")

    cwd = Path.cwd()
    if cwd.name != "claude-seat":
        parser.error("fixture must run in the claude-seat project")

    state = cwd.parent.parent
    expected_config = state / "harness" / "claude" / "claude-seat" / ".claude"
    if (Path(os.environ["HOME"]).resolve() != state / "login-home" or
            Path(os.environ["CLAUDE_CONFIG_DIR"]).resolve() != expected_config):
        parser.error("fixture requires the login HOME and the selected Claude account config")

    expected = RESUMED_PROMPT if args.resume else FIRST_PROMPT
    initialized = False
    answered = False
    for line in sys.stdin:
        request = json.loads(line)
        if request.get("type") == "control_request" and not initialized:
            if request["request"]["subtype"] != "initialize":
                parser.error("expected Claude initialize request")
            initialized = True
            # A guarded seat's hook fails closed (the admin AI's shell guards, app/drivers/hook_calls.h).
            for matcher in request["request"].get("hooks", {}).get("PreToolUse", []):
                if matcher.get("onFailure") != "block" or not matcher.get("timeout"):
                    parser.error("expected the guards' hook to fail closed")
            emit(type="control_response", response={
                "subtype": "success", "request_id": request["request_id"], "response": {},
            })
            # A real Claude says its version in init; the guards' version gate reads it.
            emit(type="system", subtype="init", session_id=SESSION_ID, claude_code_version="2.1.322")
            continue

        if request.get("type") != "user" or not initialized:
            parser.error("expected a Claude user message after initialization")
        if answered:
            parser.error("expected one turn in this fixture process")
        answered = True
        message = request["message"]
        # A resumed turn may include a restart notice before the user's text.
        if message["role"] != "user" or message["content"].strip().splitlines()[-1:] != [expected]:
            parser.error(f"expected the {expected!r} prompt for this launch")

        reply = f"claude desktop fixture: {expected}"
        emit(type="assistant", parent_tool_use_id=None, session_id=SESSION_ID, message={
            "id": "claude-fixture-resumed" if args.resume else "claude-fixture-first",
            "content": [{"type": "text", "text": reply}],
        })
        emit(type="result", subtype="success", is_error=False, result=reply, session_id=SESSION_ID)


if __name__ == "__main__":
    main()
