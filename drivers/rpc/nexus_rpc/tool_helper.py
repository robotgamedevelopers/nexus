"""Call a helper shipped with the running server build."""
import json
import os
import re
import subprocess
import sys


# The calls that run a command, and how long the driver waits for each (s): the helper's own limit and a margin.
# "*" is every action of a helper: nexus-sprint ends any nova-sprint verb itself at 10 minutes (tools/sprint kDeadline).
# nexus-secrets ssh (nexus_ssh) ends ssh or scp itself at 10 minutes (tools/secrets/ssh.go sshTimeout).
LONG_CALLS = {"nexus-reserve": {"run": 10815, "sandbox": 10815},
              "nexus-secrets": {"exec": 615, "registry": 615, "ssh": 615},
              "nexus-sprint": {"*": 615}}


def log_line(helper, arguments, code):
    """The server log's line for one tool call: the helper, its action and its exit, never an argument's value."""
    action = arguments.get("action") if isinstance(arguments, dict) else None
    action = action if isinstance(action, str) and re.fullmatch(r"[a-z][a-z -]{0,39}", action) else "-"
    return f"nexus-mcp: {os.path.basename(str(helper))} {action} exit {code}"


# nova-secrets exec's own line (seat, key count, command; never a value). A helper that runs a command through it puts
# the line on its standard error: it goes to the server's log, never to the AI. nexus-sprint does (tools/sprint).
STARTED = "SECRETS EXEC STARTING "


def started_lines(helper, stderr):
    """stderr without nova-secrets exec's lines, which are written to the server's log, each after the helper's name."""
    kept = []
    for line in stderr.splitlines(keepends=True):
        if line.startswith(STARTED):
            print(f"nexus-mcp: {os.path.basename(str(helper))} {line.rstrip()}", file=sys.stderr, flush=True)
        else:
            kept.append(line)
    return "".join(kept)


def call(helper, arguments, *context, env=None):
    """One call of a helper, which starts with no environment but `env` (nexus_ssh hands on the login's ssh agent)."""
    body = json.dumps(arguments, ensure_ascii=False, separators=(",", ":")).encode()
    if len(body) > 1024 * 1024:
        return {"isError": True, "content": [{"type": "text", "text": "Tool request exceeds 1 MiB"}]}
    calls = LONG_CALLS.get(os.path.basename(str(helper)), {})
    timeout = calls.get(arguments.get("action"), calls.get("*", 15))
    proc = subprocess.run([helper, "mcp-call", *context], input=body, env=env or {}, capture_output=True, timeout=timeout)
    # The driver's standard error is the server's log (src/server/drivers.cpp spawns it inheriting descriptor 2).
    print(log_line(helper, arguments, proc.returncode), file=sys.stderr, flush=True)
    stderr = proc.stderr.decode()
    if os.path.basename(str(helper)) == "nexus-sprint":  # nexus_secrets exec reports the line to the AI on purpose
        stderr = started_lines(helper, stderr)
    result = stderr.strip() if proc.returncode else proc.stdout.decode()
    return {"isError": bool(proc.returncode), "content": [{"type": "text", "text": result}]}
