"""nova-tools commands as nexus MCP tools: nexus_fleet, nexus_sandbox and nexus_go_cache_clean, each run by the
nexus-nova helper (tools/nova), which calls the nova-* command itself: its messages and exit codes pass through.

A call's output streams back as it comes (an MCP progress notification per line, when the caller sent a
progressToken), and its result is "Exit N" and the output, an error when N is not 0, as project_shell's is.
"""
from . import served
import asyncio
import json
import os
import signal
import sys

from .tool_helper import log_line

# A play or a sandboxed build can run for hours: the call's own timeoutSeconds, tools.json's timeoutArg (default and
# ceiling) for each of these tools (roadmap t-fh-own-timeout). The helper never sees the argument.
NAMES = ("nexus_fleet", "nexus_sandbox", "nexus_go_cache_clean")
TIMEOUT = max(served.lever(name)[0] for name in NAMES)
# What the result keeps: the end of a long play (its recap and its failure) matters most.
KEEP = 131072

FLEET = served.tool("nexus_fleet")
SANDBOX = served.tool("nexus_sandbox")
GO_CACHE_CLEAN = served.tool("nexus_go_cache_clean")

# MCP tool name -> nexus-nova's tool
TOOLS = {"nexus_fleet": ("fleet", FLEET), "nexus_sandbox": ("sandbox", SANDBOX),
         "nexus_go_cache_clean": ("go-cache-clean", GO_CACHE_CLEAN)}


def listed(sandbox):
    """The tools this driver serves: nexus_sandbox only with the server's packaged sandbox."""
    return [spec for name, (tool, spec) in TOOLS.items() if tool != "sandbox" or sandbox]


def fleet_context(admin, fleet_config):
    """nexus_fleet's context for the helper: ["--admin"] for ais.json's admin (the driver's --no-sandbox), then the
    fleet-config directory and the AI's name from the server's fleet binding (config, store, principal, ...)."""
    return [*(["--admin"] if admin else []), *(list(fleet_config[1:3]) if fleet_config else [])]


def argv(helper, name, sandbox, fleet=(), work_dir=None):
    """fleet: nexus_fleet's context from the server, never the AI: "--admin" for ais.json's admin, then the server's
    fleet-config directory and the AI's name, whose tool-grants may hold fleet.run (tools/nova fleetAllowed).
    work_dir: the AI's work directory, after the sandbox, where a run that names no directory runs read only (tools/nova
    main.go; t-fa-sandbox-probe)."""
    tool = TOOLS[name][0]
    sandboxed = [sandbox, *([str(work_dir)] if work_dir else [])] if tool == "sandbox" else []
    return [helper, "mcp-call", tool, *sandboxed, *(fleet if tool == "fleet" else [])]


async def _run(command, body, progress, timeout=TIMEOUT):
    """Run nexus-nova; each output line to progress as it comes. Returns (exit, output kept)."""
    proc = await asyncio.create_subprocess_exec(
        *command, env=dict(os.environ), start_new_session=True, stdin=asyncio.subprocess.PIPE,
        stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.STDOUT)
    proc.stdin.write(body)
    proc.stdin.close()
    kept, cut = bytearray(), False
    try:
        async with asyncio.timeout(timeout):
            while line := await proc.stdout.readline():
                kept.extend(line)
                if len(kept) > KEEP:
                    del kept[:len(kept) - KEEP]
                    cut = True
                if progress:
                    await progress(line.decode(errors="replace").rstrip("\n"))
            code = await proc.wait()
    finally:
        if proc.returncode is None:
            try:
                os.killpg(proc.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            await proc.wait()
    text = kept.decode(errors="replace")
    return code, ("[earlier output cut]\n" + text if cut else text)


async def call(helper, sandbox, name, arguments, progress=None, run=_run, fleet=(), work_dir=None):
    """One call of a nova tool. run is the process runner (tests give a fake)."""
    arguments = dict(arguments) if isinstance(arguments, dict) else arguments
    seconds = arguments.pop("timeoutSeconds", None) if isinstance(arguments, dict) else None
    if seconds is None:
        seconds = served.lever(name)[0]
    if isinstance(seconds, bool) or not isinstance(seconds, int) or not 1 <= seconds <= served.lever(name)[1]:
        return {"isError": True, "content": [{"type": "text", "text": f"timeoutSeconds is a whole number of seconds "
                                                                      f"from 1 to {served.lever(name)[1]}."}]}
    body = json.dumps(arguments, ensure_ascii=False, separators=(",", ":")).encode()
    if len(body) > 1024 * 1024:
        return {"isError": True, "content": [{"type": "text", "text": "Tool request exceeds 1 MiB"}]}
    try:
        code, text = await run(argv(helper, name, sandbox, fleet, work_dir), body, progress, seconds)
    except TimeoutError:
        code, text = "timeout", (f"Timed out: nexus-nova {TOOLS[name][0]} was ended when its timeoutSeconds of {seconds} s "
                                 f"ran out. Run it again with a higher timeoutSeconds (up to {served.lever(name)[1]}).\n")
    # The driver's standard error is the server's log: the helper, its tool and action, and the exit, never a value.
    print(log_line(f"{helper} {TOOLS[name][0]}", arguments, code), file=sys.stderr, flush=True)
    return {"isError": code != 0, "content": [{"type": "text", "text": f"Exit {code}\n{text}"}]}
