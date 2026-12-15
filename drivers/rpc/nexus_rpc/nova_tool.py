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

# A play or a sandboxed build can run for hours: tools.json's bound for these tools (timeoutSeconds).
TIMEOUT = max(served.timeout(name) for name in ("nexus_fleet", "nexus_sandbox", "nexus_go_cache_clean"))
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


def argv(helper, name, sandbox, fleet=()):
    """fleet: nexus_fleet's context from the server, never the AI: "--admin" for ais.json's admin, then the server's
    fleet-config directory and the AI's name, whose tool-grants may hold fleet.run (tools/nova fleetAllowed)."""
    tool = TOOLS[name][0]
    return [helper, "mcp-call", tool, *([sandbox] if tool == "sandbox" else []), *(fleet if tool == "fleet" else [])]


async def _run(command, body, progress):
    """Run nexus-nova; each output line to progress as it comes. Returns (exit, output kept)."""
    proc = await asyncio.create_subprocess_exec(
        *command, env=dict(os.environ), start_new_session=True, stdin=asyncio.subprocess.PIPE,
        stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.STDOUT)
    proc.stdin.write(body)
    proc.stdin.close()
    kept, cut = bytearray(), False

    def keep(chunk):
        nonlocal cut
        kept.extend(chunk)
        if len(kept) > KEEP:
            del kept[:len(kept) - KEEP]
            cut = True

    async def stream_chunked(read_fn):
        pending = bytearray()
        while chunk := await read_fn(65536):
            keep(chunk)
            if not progress:
                continue
            pending.extend(chunk)
            while True:
                nl = pending.find(b"\n")
                if nl < 0:
                    break
                await progress(bytes(pending[:nl]).decode(errors="replace"))
                del pending[:nl + 1]
            if len(pending) >= KEEP:
                await progress(bytes(pending).decode(errors="replace"))
                pending.clear()
        if progress and pending:
            await progress(bytes(pending).decode(errors="replace"))

    try:
        async with asyncio.timeout(TIMEOUT):
            read_fn = getattr(proc.stdout, "read", None)
            if callable(read_fn):
                await stream_chunked(read_fn)
            else:
                while line := await proc.stdout.readline():
                    keep(line)
                    if progress:
                        await progress(line.decode(errors="replace").rstrip("\n"))
            code = await proc.wait()
    finally:
        if proc.returncode is None:
            try:
                os.killpg(proc.pid, signal.SIGKILL)
            except (ProcessLookupError, PermissionError):
                pass
            await proc.wait()
    text = kept.decode(errors="replace")
    return code, ("[earlier output cut]\n" + text if cut else text)


async def call(helper, sandbox, name, arguments, progress=None, run=_run, fleet=()):
    """One call of a nova tool. run is the process runner (tests give a fake)."""
    if not isinstance(arguments, dict):
        print(log_line(f"{helper} {TOOLS[name][0]}", arguments, "refused"), file=sys.stderr, flush=True)
        return {"isError": True, "content": [{"type": "text", "text": "Tool arguments must be a JSON object."}]}
    body = json.dumps(arguments, ensure_ascii=False, separators=(",", ":")).encode()
    if len(body) > 1024 * 1024:
        return {"isError": True, "content": [{"type": "text", "text": "Tool request exceeds 1 MiB"}]}
    try:
        code, text = await run(argv(helper, name, sandbox, fleet), body, progress)
    except TimeoutError:
        code, text = "timeout", f"nexus-nova: {TOOLS[name][0]}: ended after {TIMEOUT} seconds\n"
    # The driver's standard error is the server's log: the helper, its tool and action, and the exit, never a value.
    print(log_line(f"{helper} {TOOLS[name][0]}", arguments, code), file=sys.stderr, flush=True)
    return {"isError": code != 0, "content": [{"type": "text", "text": f"Exit {code}\n{text}"}]}
