"""nova-tools commands as nexus MCP tools: nexus_fleet, nexus_sandbox and nexus_go_cache_clean, each run by the
nexus-nova helper (tools/nova), which calls the nova-* command itself: its messages and exit codes pass through.

A call's output streams back as it comes (an MCP progress notification per line, when the caller sent a
progressToken), and its result is "Exit N" and the output, an error when N is not 0, as project_shell's is.
"""
import asyncio
import json
import os
import signal
import sys

from .tool_helper import log_line

# A play or a sandboxed build can run for hours; the same bound as nexus_reserve's run.
TIMEOUT = 10815
# What the result keeps: the end of a long play (its recap and its failure) matters most.
KEEP = 131072

FLEET = {"name": "nexus_fleet",
         "description": "Run nova-fleet, the fleet's Ansible plays: every host change is a play. action is a nova-fleet verb "
                        "(plays, show, check, rented, up, help) or a play's name (from plays); args are the rest of its "
                        "command line, e.g. action health, args [\"--check\", \"--\", \"-l\", \"hetzner2\"]. The play's "
                        "output streams back as it runs; the result is nova-fleet's exit (0 done, 1 the play failed, 2 "
                        "could not run) and its output. plays, show, check, rented and help, with their own arguments, "
                        "are every AI's; a play, up, commit-guard or other arguments need the admin mark or the "
                        "fleet.run capability.",
         "inputSchema": {"type": "object", "required": ["action"], "additionalProperties": False, "properties": {
             "action": {"type": "string", "description": "plays, show, check, rented, up, help, or a play name"},
             "args": {"type": "array", "items": {"type": "string"}, "description": "nova-fleet's arguments after the verb"},
         }}}
SANDBOX = {"name": "nexus_sandbox",
           "description": "Run nova-sandbox (this server's packaged build): run one command inside a kernel-enforced wall "
                          "(only the read and write directories named are reachable; netDeny closes the network), or "
                          "check the backend, probe the wall, or read help. The result is nova-sandbox's exit (the "
                          "command's own, 2 malformed, 125 the wall refused, 126 not executable, 127 not found) and its "
                          "output.",
           "inputSchema": {"type": "object", "required": ["action"], "additionalProperties": False, "properties": {
               "action": {"type": "string", "enum": ["run", "check", "probe", "help"]},
               "topic": {"type": "string", "description": "help: a verb"},
               "read": {"type": "array", "items": {"type": "string"}, "description": "absolute directories, readable"},
               "write": {"type": "array", "items": {"type": "string"}, "description": "absolute directories, writable"},
               "netDeny": {"type": "boolean"},
               "netAllow": {"type": "array", "items": {"type": "string"}, "description": "with netDeny: a loopback host:port to reopen; on Linux that port opens on every address"},
               "gpu": {"type": "boolean"},
               "env": {"type": "array", "items": {"type": "string"}, "description": "environment names to pass"},
               "argv": {"type": "array", "items": {"type": "string"}, "description": "run: the command and its arguments"},
           }}}
GO_CACHE_CLEAN = {"name": "nexus_go_cache_clean",
                  "description": "Run nova-go-cache-clean (macOS): trim a login's Go build cache of files unchanged for "
                                 "the age (DISK_CLEAN_AGE_MIN, default 2880 minutes; DISK_CLEAN_PRESSED_MIN, default 360, "
                                 "on a volume over DISK_WARN_PCT used). action dry-run removes nothing and says WOULD.",
                  "inputSchema": {"type": "object", "required": ["action", "cache"], "additionalProperties": False,
                                  "properties": {
                                      "action": {"type": "string", "enum": ["clean", "dry-run"]},
                                      "cache": {"type": "string", "description": "the cache `go env GOCACHE` names"},
                                      "ageMinutes": {"type": "integer", "minimum": 0},
                                      "pressedMinutes": {"type": "integer", "minimum": 0},
                                      "warnPercent": {"type": "integer", "minimum": 0, "maximum": 100},
                                  }}}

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
    try:
        async with asyncio.timeout(TIMEOUT):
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


async def call(helper, sandbox, name, arguments, progress=None, run=_run, fleet=()):
    """One call of a nova tool. run is the process runner (tests give a fake)."""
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
