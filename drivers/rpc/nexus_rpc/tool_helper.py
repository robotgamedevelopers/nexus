"""Call a helper shipped with the running server build."""
import json
import os
import re
import subprocess
import sys

from . import served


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


def helper_env():
    """Minimal environment forwarded to helper binaries: empty by default, keeping only process-wall bounds (and TMPDIR
    inside that wall) when nexus-server set them."""
    wall_vars = ("NEXUS_WALL_READ", "NEXUS_WALL_WRITE", "NEXUS_WALL_DENY")
    env = {k: os.environ[k] for k in wall_vars if k in os.environ}
    if "NEXUS_WALL_WRITE" in env and "TMPDIR" in os.environ:
        env["TMPDIR"] = os.environ["TMPDIR"]
    return env


def call(helper, arguments, *context, tool):
    """One call of `tool` (its key in tools.json, whose timeoutSeconds bounds how long the driver waits for it: the
    helper's own limit and a margin, or the call's own timeoutSeconds and the tool's margin when that is longer,
    served.wait; nexus-sprint ends any nova-sprint verb itself at 10 minutes, tools/sprint kDeadline) through
    `helper`."""
    body = json.dumps(arguments, ensure_ascii=False, separators=(",", ":")).encode()
    if len(body) > 1024 * 1024:
        return {"isError": True, "content": [{"type": "text", "text": "Tool request exceeds 1 MiB"}]}
    # The call's own timeoutSeconds, when the tool takes one (nexus_secrets exec, nexus_registry), raises the wait.
    timeout = served.wait(tool, arguments)
    try:
        proc = subprocess.run([helper, "mcp-call", *context], input=body, env=helper_env(), capture_output=True, timeout=timeout)
    except subprocess.TimeoutExpired:
        # A timeout is said as one, with its limit: never a failure.
        print(log_line(helper, arguments, "timeout"), file=sys.stderr, flush=True)
        return {"isError": True, "content": [{"type": "text", "text": f"Timed out after {timeout} s (the limit), killed: "
                                                                      f"{os.path.basename(str(helper))} did not answer "
                                                                      f"in time."}]}
    # The driver's standard error is the server's log (src/server/drivers.cpp spawns it inheriting descriptor 2).
    print(log_line(helper, arguments, proc.returncode), file=sys.stderr, flush=True)
    stderr = proc.stderr.decode()
    if os.path.basename(str(helper)) == "nexus-sprint":  # nexus_secrets exec reports the line to the AI on purpose
        stderr = started_lines(helper, stderr)
    result = stderr.strip() if proc.returncode else proc.stdout.decode()
    return {"isError": bool(proc.returncode), "content": [{"type": "text", "text": result}]}
