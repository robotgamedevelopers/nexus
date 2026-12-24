"""Bridge a single nexus session to a provider's stdio RPC server."""

import argparse
import asyncio
import errno
import importlib
import json
import math
import os
import re
import signal
import subprocess
import sys
import tempfile
import time
import uuid
from collections import deque
from contextlib import AsyncExitStack
from pathlib import Path

from . import reach, secret_tool
from .account_runtime import enrolled, home_for, linux_wall, mcp_spec, process_env, remove_receipt_if_current, walled
from .ai_dirs import Refused, memory_text, place_text
from . import backends
from .backends import (BACKENDS, IDLE, PROMPTS, RESET_QUERIES, Failure, own_work, quota_reset,
                       quota_notice, rate_limit, turn_quota, turn_throttle, usage_limit)
from .tool_link import RECONNECT, ToolLink
from .codex_account import temp_parent
from .codex_goal import goal_request

# The words this driver adds to an AI's standing instructions (startup context), named so the prefix measure
# (test_prefix.py, docs/accounts.md "What an AI starts with") counts what is really sent.
BUS_SENDER_LINE = ("\nUse nexus_bus_send to send or reply as yourself. Keep routine sends and their receipts out of the "
                   "conversation unless the person asks.")
NO_SANDBOX_LINE = "\nThis nexus server has no packaged sandbox, so you have no project shell."
MUSE_SHELL_LINE = ("\nMuse's own shell and file tools are off here by design: your shell is the"
                   " nexus MCP tool mcp__nexus__project_shell.")
GROK_TOOLS_LINE = ("\nFind nexus_project tools with search_tool. Only use_tool with listed names."
                   " Board actions use nexus_project__nexus_bus_status. A refused call can cancel all children."
                   " Tell workers too. Direct children need subagent_type nexus-worker (depth 1)."
                   " For parallel independent work call nexus_project__nexus_child_batch once with action submit,"
                   " tasks and the requested limit. Batches refill automatically. Background children can outlive your reply.")
ANTIGRAVITY_WORKER_LINE = ("\nYou can start sub-agents with invoke_subagent, TypeName nexus-worker: each has"
                           " your nexus tools and no others.")
NATIVE_BUS_LINE = "\nUse nexus_bus_send to contact another configured nexus AI."


def codex_child_line():
    """What a Codex AI is told of its children's model and effort (worker_types.child_choice): spawn_agent takes both,
    and one that names no effort runs at medium (codex_account.CHILD_EFFORT)."""
    from .worker_types import child_choice
    return "\n" + child_choice() + " spawn_agent takes model and reasoning_effort."


# Why the driver refuses a tool call the harness asks leave for (project_tools.permission).
REFUSAL = "not a tool nexus serves to this session"


def refused_line(params, outcome):
    """The server log's line for a tool call the harness asked leave for and was refused (project_tools.permission),
    or None when it was allowed: the tool's name, never its arguments. Grok ends the turn of the agent whose call was
    refused, a sub-agent's included ("Subagent turn was cancelled: user rejected permission"; its StopCancelled reason
    permission_rejected), so the log says which call it was (Johnny, 2026-12-05: a child calling open_page through
    use_tool, a tool nexus does not serve)."""
    found = refusal(params, outcome)
    if found is None:
        return None
    name, child = found
    return (f"nexus-rpc-driver: refused {name}{' for a sub-agent' if child else ''}: {REFUSAL}; the harness may end "
            "that agent's turn over it")


def child_request(params):
    params = params if isinstance(params, dict) else {}
    call = params.get("toolCall") if isinstance(params.get("toolCall"), dict) else {}
    meta = call.get("_meta") if isinstance(call.get("_meta"), dict) else {}
    asker = meta.get("x.ai/requestingSessionId")
    return isinstance(asker, str) and asker != params.get("sessionId")


def refusal(params, outcome):
    """(the tool's name, whether a sub-agent asked) for a call the driver refused (refused_line), or None when it was
    allowed."""
    params = params if isinstance(params, dict) else {}
    options = [o for o in params.get("options") or [] if isinstance(o, dict)]
    chosen = next((o.get("kind") for o in options if outcome.get("optionId") == o.get("optionId")), None)
    if outcome.get("outcome") == "selected" and chosen in ("allow_once", "allow_always"):
        return None
    call = params.get("toolCall") if isinstance(params.get("toolCall"), dict) else {}
    raw = call.get("rawInput") if isinstance(call.get("rawInput"), dict) else {}
    name = next((n for n in (raw.get("tool_name"), call.get("name"), call.get("title")) if isinstance(n, str) and n),
                "an unnamed tool")
    if isinstance(raw.get("subagent_type"), str):
        name += f" (sub-agent type {raw['subagent_type']})"
    name = re.sub(r"[\x00-\x1f\x7f]", " ", name)[:160]
    return name, child_request(params)


def project_line(project):
    return (f"\nYour assigned project is {project}. Use the nexus_project project_shell tool there for files, Git, "
            "builds, tests and your project initialization.")


LIMIT = 1 << 20
# How long the one query of a harness's usage read after a usage limit may take (Turn.ask_reset), in seconds.
RESET_QUERY_SECONDS = 5
# The longest line a harness's RPC stream may send (Rpc.read): a notification carries a whole turn's items, a command's
# output among them, so a long build's can be many megabytes. A line past it ends the turn with a cause that says so.
RPC_LINE_LIMIT = 64 << 20
# The harnesses whose driver takes a message into a turn that runs (docs/driver-protocol.md "Steering a turn"): each
# message goes to the harness at once, by the harness's own method (Turn.steering, as backends names it), and nothing
# is stopped, so sub-agents run on. Codex and Muse take it with turn/steer naming the running turn
# (fixtures/codex-0.167.2-steer-*.json, fixtures/muse-1.4.25-steer-*.json); Grok with _x.ai/interject, which needs
# no feature flag (fixtures/grok-1.0.88-interject-*.json); Antigravity as a session/prompt sent while one runs, which
# it answers in the running turn, its sub-agent's tool call running on
# (fixtures/antigravity-1.5.16-subagent-prompt-during.json).
STEERS = {"antigravity", "codex", "grok", "muse"}
# The harnesses whose message into a running turn is a prompt of its own, which the harness queues behind the prompts
# before it and runs in order: Antigravity answers the prompt that runs once another comes, and runs the new one at once
# (fixtures/antigravity-1.5.16-subagent-prompt-during.json). Its turn runs on while any prompt is unanswered
# (Turn.steered_end, Turn.running).
QUEUES = {"antigravity"}
# How long after Antigravity's foreground model/tool activity before an unanswered session/prompt is treated as parked
# on background sub-agents (0 in deterministic virtual-clock walks).
ANTIGRAVITY_IDLE_SETTLE = float(os.environ.get("NEXUS_AGY_IDLE_SETTLE", "0.25"))
# Upper bound for holding a QUEUES steer behind an open parent tool_call if the harness drops its tool_call_update.
PARENT_TOOL_HOLD_MAX_SECONDS = 120.0
_TERMINAL_TOOL_STATUSES = frozenset({"completed", "failed", "cancelled", "canceled"})
# The JSON-RPC id prefix of the steer commands the driver sends, by the message's id; their answers are routed to
# the turn (Rpc.read, Turn.steer_answer), never to a call.
STEER = "nexus-steer-"
SESSION_ID = re.compile(r"(?!-)[!-~]{1,256}")
IDENTIFIER = re.compile(r"[A-Za-z0-9][A-Za-z0-9._:/-]{0,127}")
CAIRN_SESSION = re.compile(r"[A-Za-z0-9._-]{1,128}")  # a session name in the AI's own Cairn store (nexus-<id>)
# The JSON-RPC id prefix of the approval/decide commands the driver sends Muse; their answers are not a call's.
DECIDE = "nexus-decide-"
# The JSON-RPC id prefix of the approval/listPending reads the driver sends Muse (Rpc.sweep); their answers are not a
# call's either.
PENDING = "nexus-pending-"
# Muse 1.4.25 leaves some approvals unasked: under a burst of concurrent tool calls the last approval/request of the
# burst never reaches the client, though the approval opened (its Requested record is in the session log) and its
# tool call waits on a decision for good. Aurora, 2026-12-18: 18 approvals in one host's life, each the tail of a burst
# (04:48:40.970, 04:50:01.756 the root turn's own nexus_bus_send), held 17 sub-agents and the turn itself for hours
# (fixtures/muse-1.4.25-approval-burst-unasked.json). So the driver also decides from the approval/requested view
# event, which carries the same params, and reads the session's pending approvals (approval/listPending, the pull dual
# Muse defines) when Muse has been quiet this long, and at least this often while it is busy.
APPROVAL_QUIET_SECONDS = 20
APPROVAL_SWEEP_SECONDS = 120
# The approvals decided and not yet resolved that an Rpc keeps (decided once each, whichever way it learned of them).
MAX_DECIDED = 4096
# Muse's own admission of host commands. Muse (1.4.7 and 1.4.25 alike) admits only a few commands (turn/start,
# turn/steer, approval/decide, ...) in flight on one host at once, a number built into its binary with no setting
# ("host command admission capacity 4 is exhausted"), and refuses the rest with its retryable `overloaded` (-32001) or
# `backpressured` (-32031) error (`muse schema generate-json-schema`, errors). nexus sets no such limit and wants none
# (owner, 2026-12-20: "There is only one limit, 1024 max child agents."). Aurora, 2026-12-20 15:26Z: seven sub-agents'
# approvals (slow to settle: "approval persistence timed out") held Muse's slots, its turn/start was refused, and the
# refusal ended the turn and the driver, and the sub-agents with it. So such a refusal is never a failure: the command
# waits, reading the harness's stream as always, and is sent again, until Muse admits it (Rpc.admitted). These are the
# waits between tries, in seconds, the last repeated: pacing, never a count of tries.
ADMISSION_WAITS = (0.25, 0.5, 1.0, 2.0, 5.0)
# An approval/decide Muse could not admit is decided again by a sweep this soon, not at the next APPROVAL_SWEEP_SECONDS.
ADMISSION_REDECIDE_SECONDS = 2.0
# The harnesses whose limited conversations get the project tools (project_shell in the assigned directory) by
# default: every AI the server adds must run and work. Codex has its own sandboxed shell.
PROJECT_HARNESSES = {"antigravity", "grok", "muse"}
# How long a host kept for its sub-agents (Turn.idle) waits, once none runs, for the turn its harness begins itself to
# give the AI their results, before it is ended. Muse begins it within a second of the last result; a judgement.
IDLE_GRACE = 30
# The harnesses whose host is parked when a turn ends well with nothing kept: the process stays, nothing on it, said
# neither busy nor counting, and the next turn runs in it (Turn.parked_idle reads it meanwhile; docs/driver-protocol.md,
# "Antigravity's parked host"). Antigravity 1.5.20 marks every conversation it loads from disk into a new process for
# recovery (its cortex processLoadedTrajectory, for any conversation with a step), and the first prompt that starts a
# run in that process (executeOne) puts "[Notice] All your subagents and background tasks have been stopped due to
# server restart. ..." in front of the AI's prompt, however the last process ended. Reaped at every turn's end, every
# turn was a restart to agy (Emma, 2026-12-01: 30 and more a day). models/RpcChildAgents.tla, Parks.
PARKS = {"antigravity"}
# The harnesses that tell the AI, at every load of a conversation into a new process, that a server restart stopped its
# work (agy 1.5.20, above): the ones whose new host within a driver's life gets the driver's note (backends.reload_note).
RELOAD_NOTICE = {"antigravity"}
# Why the last host this driver ran ended, in words that finish "because ..." (Turn.host_ended; None until one ends):
# a new host on a harness that parks loads the conversation into a new process, which agy tells the AI was a server
# restart, so the driver's prompt to it says what really ended the old one (backends.reload_note;
# docs/driver-protocol.md, "Antigravity's parked host"; models/RpcChildAgents.tla NoteOwed, NoFalseNotice). The first
# host of a driver's life follows a real restart (the server's, or this AI's driver's), and agy's notice is true then.
ENDED_STOPPED = "the person stopped your turn"
ENDED_FAILED = "your last turn failed"
ENDED_EXITED = "its process had ended by itself"
ENDED_OWN_WORK = "it began work of its own between your turns, which nexus ends while you show stopped"
ENDED_IDLE = "nothing of yours was left running on it"
ENDED_SIGNED_OUT = "its account was signed out"
ENDED_TOOLS = "its connection to your nexus tools closed and could not be reconnected"
# Seconds nexus_health waits for the server's answer on the bus before it says the bus is not answering.
HEALTH_WAIT = 5
# How long the harness's no-model start in a check (its --version) may take before it counts as hung, in seconds.
CHECK_DEADLINE = 10
NAMES = {"codex": "Codex", "antigravity": "Antigravity", "grok": "Grok", "muse": "Muse"}
# The one action that fixes each step of a check (docs/driver-protocol.md, "Checking that a driver can start").
CHECK_FIXES = {
    "arguments": "Correct this AI's line in the server's drivers file.",
    "definition": "Start the driver through the nexus AI launcher named in the drivers file, which supplies the AI's "
                  "instructions on a private descriptor.",
    "account": "Make the account's directory under ~/.nexus/server/harness owned by the server's user and private "
               "(mode 0700).",
    "limit": "Run this AI on a Mac, where this harness can enforce the limit, or set its \"limit\" to false in ais.json "
             "(refused for an AI with an API-billed account).",
}


def emit(kind, **fields):
    print(json.dumps({"kind": kind, **fields}, ensure_ascii=False), flush=True)


def sign_in_fix(account):
    return f"Complete the sign-in prompt in nexus. To open it for this account, run nexus-server config sign-in {account}."


def error(code, cause, *, account=None, fix=None, **fields):
    fixes = {
        "protocol": "Check the nexus driver protocol.",
        "no-credential": sign_in_fix(account),
        "usage-limit": "Wait for the included usage to reset or select another signed-in account.",
        "rate-limit": "Send the prompt again once the provider has recovered; nexus does not retry it.",
        "session-not-found": "The next prompt uses a new harness session.",
        "unreachable": "Nothing to do: the login is kept, and nexus tries again once the provider answers.",
    }
    emit(
        "error",
        code=code,
        cause=cause,
        fix=fix or fixes.get(code, "Check the harness installation and session settings."),
        **fields,
    )


def process_tree(table, root):
    """The processes below `root` in a process table of (pid, ppid, pgid) rows: each pid with its process group."""
    children = {}
    for pid, ppid, pgid in table:
        children.setdefault(ppid, []).append((pid, pgid))
    found, todo = {}, [root]
    while todo:
        for pid, pgid in children.get(todo.pop(), []):
            if pid not in found and pid != root:
                found[pid] = pgid
                todo.append(pid)
    return found


def harness_tree(root):
    """The harness's processes as they stand, read before it is ended: a tool command a harness starts in a process
    group of its own (as Codex and Claude Code start their shell commands) is out of reach of the harness's group, and
    once the harness exits it belongs to no one."""
    out = subprocess.run(["/bin/ps", "-axo", "pid=,ppid=,pgid="], capture_output=True, text=True, timeout=5,
                         check=False).stdout
    rows = [tuple(int(f) for f in line.split()) for line in out.splitlines() if len(line.split()) == 3]
    return process_tree(rows, root)


def end_tree(tree, keep=()):
    """SIGKILL to every process group in `tree` and every process in it, but the groups in `keep` (the driver's own)."""
    for pgid in sorted(set(tree.values()) - {0, 1, *keep}):
        try:
            os.killpg(pgid, signal.SIGKILL)
        except (ProcessLookupError, PermissionError):
            pass
    for pid in tree:
        try:
            os.kill(pid, signal.SIGKILL)
        except (ProcessLookupError, PermissionError):
            pass


_EMAIL = re.compile(r"[^\s\"'<>(),;:]+@[^\s\"'<>(),;:]+")
_TOKENISH = re.compile(r"[A-Za-z0-9_\-+/=.~]{24,}")


def redacted(text):
    """A harness's error text for the server's log: one line, at most 600 characters, every address and every run that
    could be a token or key (24 or more token characters) replaced."""
    line = " ".join(str(text or "").split())
    return _TOKENISH.sub("[redacted]", _EMAIL.sub("[email]", line))[:600]


def refused(method, err):
    """The harness refused a call: which, and its own words for why (one line, at most 300 characters), so a person
    sees the reason rather than only that it refused."""
    words = " ".join(str(err.get("message", "") if isinstance(err, dict) else "").split())[:300]
    return f"The harness refused {method}: {words}" if words else f"The harness refused {method}."


_MUSE_ADMISSION = re.compile(r"\badmission capacity \d+ is exhausted\b", re.I)
_MUSE_BUSY_KINDS = {"overloaded", "backpressured"}


def harness_busy(harness, err):
    """Whether `err` is Muse saying its host cannot admit the command now and a later try can succeed (ADMISSION_WAITS):
    its MSP kind `overloaded` or `backpressured`, or its words for a full admission, never with retryable false. Its
    provider's throttling comes as turn/retryScheduled and a terminal modelError (backends.turn_throttle), never this."""
    if harness != "muse" or not isinstance(err, dict):
        return False
    data = err.get("data") if isinstance(err.get("data"), dict) else {}
    if data.get("retryable") is False:
        return False
    return (data.get("kind") in _MUSE_BUSY_KINDS or err.get("code") in (-32001, -32031)
            or bool(_MUSE_ADMISSION.search(str(err.get("message", "")))))


class _Busy(Exception):
    """A command the harness could not admit now (harness_busy): Rpc._call sends it again; never leaves the Rpc."""


def busy_words(err):
    """The harness's own words for a command it could not admit yet (harness_busy): one line, at most 300 characters."""
    return " ".join(str(err.get("message", "") if isinstance(err, dict) else "").split())[:300] or "busy"


def admission_wait(tries):
    """The wait before try `tries` + 1 of a command the harness could not admit (ADMISSION_WAITS)."""
    return ADMISSION_WAITS[min(tries, len(ADMISSION_WAITS) - 1)]


class Rpc:
    def __init__(self, proc, *, harness=None):
        self.harness = harness
        self.proc = proc
        self.project_methods = set()
        self.project_session = None
        self.seq = 0
        self.decisions = 0
        # What a failure's cause names (harness_ended): the last notification the harness sent, and the call that
        # waits for its answer with its deadline in seconds.
        self.last_method = None
        self.calling = None
        # Muse approvals: approvalId -> the requirement decided (each decided once, from whichever of approval/request,
        # approval/requested or approval/listPending told of it first); each decide's id -> (approvalId, tool).
        self.decided = {}
        self.deciding = {}
        self.sweeps = 0
        self.clock = time.monotonic
        self.last_sweep = None
        self.sweep_due = None   # a sooner sweep, after Muse could not admit a decide (ADMISSION_REDECIDE_SECONDS)
        self.admission_waits = 0    # how often a command waited for Muse's admission (harness_busy), for the log and tests
        self.interrupt = None
        self.events = deque()
        self.goal = None
        self.steered = None     # Turn.steer_answer, for the answers to the turn/steer commands
        self.link = None        # the AI's connection to its nexus tools, for a harness that reconnects it (tool_link)
        self.names = None       # the harness's name for its session (harness_name.HarnessName), on a turn's host
        # The tools the driver refused the AI's own agent in the running prompt, by name (Turn.refusals, set per
        # prompt by backends._acp_prompt; None outside one): a sub-agent's refusals are not kept.
        self.refusals = None

    async def write(self, obj):
        self.proc.stdin.write(json.dumps({"jsonrpc": "2.0", **obj}).encode() + b"\n")
        await self.proc.stdin.drain()

    async def notify(self, method, params):
        await self.write({"method": method, "params": params})

    def sweeping(self):
        """Whether this connection reads Muse's pending approvals itself (APPROVAL_QUIET_SECONDS): a Muse session the
        driver serves tools to."""
        return self.harness == "muse" and bool(self.project_session)

    async def sweep(self):
        """Asks Muse for the session's pending approvals (approval/listPending); the answer is read in the stream like
        any other (read), and each pending approval this driver has not decided is decided then."""
        self.sweeps += 1
        self.last_sweep = self.clock()
        self.sweep_due = None
        await self.write({"id": f"{PENDING}{self.sweeps}", "method": "approval/listPending",
                          "params": {"sessionId": self.project_session}})

    async def readline(self):
        """The harness's next line. On a Muse session the driver serves, a quiet stream, or a busy one not swept for
        APPROVAL_SWEEP_SECONDS, first reads the pending approvals (sweep): a tool call waiting on an approval Muse
        never asked for is decided, never left to hold its run for good. StreamReader.readline keeps what it has read
        when its wait is cancelled, so a quiet timeout loses no line."""
        if not self.sweeping():
            return await self.proc.stdout.readline()
        while True:
            if self.last_sweep is None:
                self.last_sweep = self.clock()
            elif (self.clock() - self.last_sweep >= APPROVAL_SWEEP_SECONDS
                  or (self.sweep_due is not None and self.clock() >= self.sweep_due)):
                await self.sweep()
            quiet = APPROVAL_QUIET_SECONDS
            if self.sweep_due is not None:
                quiet = max(0.0, min(quiet, self.sweep_due - self.clock()))
            try:
                return await asyncio.wait_for(self.proc.stdout.readline(), quiet)
            except TimeoutError:
                await self.sweep()

    def decide(self, params, source):
        """The approval/decide for one pending Muse approval (project_tools.muse_choice: allow once a tool this driver
        serves the session, else reject), or None when there is nothing to send: no choice, or this approval's current
        requirement already decided. source says how the driver learned of it; any but approval/request is logged,
        the receipt that Muse left it unasked."""
        from .project_tools import muse_choice
        approval = params.get("approvalId")
        if not isinstance(approval, str):
            return None
        requirement = params.get("currentRequirementId")
        key = json.dumps(requirement, sort_keys=True)
        if self.decided.get(approval) == key:
            return None
        choice = muse_choice(params, self.project_session, self.project_methods)
        if not choice:
            return None
        from .backends import uuid7
        while len(self.decided) >= MAX_DECIDED:
            self.decided.pop(next(iter(self.decided)))
        self.decided[approval] = key
        self.decisions += 1
        ident = f"{DECIDE}{self.decisions}"
        while len(self.deciding) >= MAX_DECIDED:
            self.deciding.pop(next(iter(self.deciding)))
        tool = params.get("toolName") if isinstance(params.get("toolName"), str) else "?"
        self.deciding[ident] = (approval, tool)
        if source != "approval/request":
            print(f"muse: approval {approval} for {tool} came with no approval/request from the harness; "
                  f"decided {choice} from {source}", file=sys.stderr, flush=True)
        return {"id": ident, "method": "approval/decide", "params": {
            "sessionId": params.get("sessionId"), "approvalId": approval, "choiceId": choice,
            "commandId": uuid7(), "requirementId": requirement}}

    async def read(self, answered=None):
        # answered: returns {} once it holds, after a steer's answer is routed (Turn.steered_end, which waits for them).
        while True:
            try:
                line = await self.readline()
            except ValueError as err:   # asyncio's LimitOverrunError, as readline raises it
                raise Failure(f"The harness sent an RPC line longer than the {RPC_LINE_LIMIT} bytes nexus reads.") from err
            if not line:
                raise Failure("The harness closed its RPC stream.")
            try:
                msg = json.loads(line)
            except ValueError as err:   # the harness's own line, never the driver's: said so (driver_failure)
                raise Failure("The harness sent an RPC line that is not JSON.") from err
            if isinstance(msg, dict) and isinstance(msg.get("method"), str) and "id" not in msg:
                self.last_method = msg["method"][:80]
            if "id" in msg and "method" in msg:
                # Only the project tools registered for this turn may receive one-time approval.
                decide = None
                if msg["method"] == "session/request_permission":
                    from .project_tools import permission
                    outcome = permission(msg.get("params", {}), self.project_session, self.project_methods)
                    reply = {"result": {"outcome": outcome}}
                    if self.refusals is not None and not child_request(msg.get("params")):
                        self.refusals.clear()  # Child requests can interleave with the parent response.
                    if said := refused_line(msg.get("params", {}), outcome):
                        print(said, file=sys.stderr, flush=True)
                        name, child = refusal(msg.get("params", {}), outcome)
                        if not child and self.refusals is not None:
                            self.refusals.append(name)
                elif msg["method"] == "approval/request" and isinstance(msg.get("params"), dict):
                    # Muse asks, takes a receipt, and waits for approval/decide naming one of its own choices.
                    reply = {"result": {}}
                    decide = self.decide(msg["params"], "approval/request")
                else:
                    reply = {"error": {"code": -32601, "message": "Client capability unavailable"}}
                await self.write({"id": msg["id"], **reply})
                if decide:
                    await self.write(decide)
                continue
            if "method" not in msg and isinstance(msg.get("id"), str) and msg["id"].startswith(DECIDE):
                # The answer to one of our approval/decide commands: the outcome comes as events. A refusal leaves the
                # approval pending: it is said, and forgotten so the next sweep decides it again.
                approval, tool = self.deciding.pop(msg["id"], (None, "?"))
                if "error" in msg:
                    if approval is not None:
                        self.decided.pop(approval, None)
                    if harness_busy(self.harness, msg["error"]):
                        # Not a refusal: Muse could not admit it yet. Decided again by a sweep soon (sweep_due).
                        due = self.clock() + ADMISSION_REDECIDE_SECONDS
                        self.sweep_due = due if self.sweep_due is None else min(self.sweep_due, due)
                        self.admission_waits += 1
                        print(f"muse: approval/decide for approval {approval} ({tool}) waits for Muse's admission "
                              f"(Muse: {busy_words(msg['error'])}); decided again in {ADMISSION_REDECIDE_SECONDS:g} s",
                              file=sys.stderr, flush=True)
                        continue
                    print(f"muse: the harness refused approval/decide for approval {approval} ({tool}): "
                          f"{refused('approval/decide', msg['error'])}", file=sys.stderr, flush=True)
                continue
            if "method" not in msg and isinstance(msg.get("id"), str) and msg["id"].startswith(PENDING):
                # The answer to a sweep: each pending approval not yet decided is decided now.
                result = msg.get("result") if isinstance(msg.get("result"), dict) else {}
                rows = result.get("approvals") if isinstance(result.get("approvals"), list) else []
                if "error" in msg:
                    print(f"muse: {refused('approval/listPending', msg['error'])}", file=sys.stderr, flush=True)
                for row in rows:
                    if isinstance(row, dict) and (decide := self.decide(row, "approval/listPending")):
                        await self.write(decide)
                continue
            if msg.get("method") == "approval/requested" and "id" not in msg and isinstance(msg.get("params"), dict):
                # The view event of an approval that opened, with the request's own params: decided here when its
                # approval/request never came (decide keeps each to one decision); then read on like any event.
                if decide := self.decide(msg["params"], "approval/requested"):
                    await self.write(decide)
            if msg.get("method") == "approval/resolved" and "id" not in msg and isinstance(msg.get("params"), dict):
                self.decided.pop(msg["params"].get("approvalId"), None)
            # Codex can report this before thread/start answers. Do not queue it behind a call
            # that may never return. Once the root thread is known, ignore its children's failures.
            if (self.harness == "codex" and msg.get("method") == "mcpServer/startupStatus/updated"
                    and "id" not in msg):
                params = msg.get("params")
                if (isinstance(params, dict) and params.get("name") == "nexus" and params.get("status") == "failed"
                        and (self.goal is None or params.get("threadId") == self.goal.sid)):
                    why = redacted(params.get("error") or params.get("failureReason"))
                    raise Failure("Codex could not load the nexus toolbox" + (f": {why}" if why else "."),
                                  fix="Check the nexus tool server and restart the session.")
            if self.link is not None and msg.get("method") == "mcpServer/forfeited" and "id" not in msg:
                # The harness ended the connection to the AI's tools: tell it to reconnect (tool_link).
                params = msg.get("params")
                await self.link.forfeited(params if isinstance(params, dict) else {})
                continue
            if (self.link is not None and "method" not in msg and isinstance(msg.get("id"), str)
                    and msg["id"].startswith(RECONNECT)):
                await self.link.answered(msg)
                continue
            if msg.get("method") in ("thread/goal/updated", "thread/goal/cleared") and "id" not in msg:
                # While opening a thread the subsequent goal/get supplies its state; stale events are never replayed.
                if self.goal is None:
                    continue
                self.goal.notification(msg["method"], msg.get("params") or {})
                continue
            if self.names is not None and "method" in msg and "id" not in msg:
                # Every notification passes here once, in a turn or between turns: the session's name may be in any.
                self.names.notification(msg["method"], msg.get("params") or {})
            if "method" not in msg and isinstance(msg.get("id"), str) and msg["id"].startswith(STEER):
                if self.steered:
                    ident = int(msg["id"][len(STEER):])
                    if self.goal is not None and self.goal.steer is not None and self.goal.steer[0] == ident:
                        _, method, at_revision, push = self.goal.steer
                        self.goal.steer = None
                        if "error" in msg:
                            self.goal.report("goal", state="refused", cause=refused(method, msg["error"]))
                        else:
                            self.goal.answer(method, msg["result"], at_revision)
                        self.steered(ident, True)  # a refused goal was answered; never replay it as a new prompt
                        await push()
                    else:
                        err_obj = msg.get("error")
                        silent_ok = (
                            isinstance(err_obj, dict)
                            and "model output must contain either output text or tool calls"
                            in str(err_obj.get("message", "")).lower()
                            and getattr(self, "silent_steer_ok", None) is not None
                            and self.silent_steer_ok(ident)
                        )
                        if (harness_busy(self.harness, err_obj)
                                and getattr(self, "steer_busy", None) is not None and self.steer_busy(ident)):
                            # Muse could not admit the steer yet: it stays first in line and is offered again soon
                            # (Turn.steer_busy), never held back as refused until the next turn.
                            self.admission_waits += 1
                            print(f"muse: a steer waits for Muse's admission (Muse: {busy_words(err_obj)}); "
                                  f"offered again", file=sys.stderr, flush=True)
                            continue
                        self.steered(ident, "error" not in msg or silent_ok)
                        if getattr(self, "push_steers", None) is not None:
                            await self.push_steers()
                if answered and answered():
                    return {}
                continue
            return msg

    async def event(self):
        if self.events:
            return self.events.popleft()
        msg = await self.read()
        return msg.get("method"), msg.get("params") or {}

    async def call(self, method, params, *args, **kwargs):
        """One request and its answer (_call). A call that runs out of time stays named in `calling` for the turn's
        cause; one that ends any other way is cleared from it."""
        try:
            return await self._call(method, params, *args, **kwargs)
        except TimeoutError:
            raise
        except BaseException:
            self.calling = None
            raise

    def _event(self, msg, handle):
        """A notification read while a call waits: to `handle`, else kept for event(), however many: a call that
        waits long (Muse's admission, harness_busy) while many sub-agents report must never end the turn for their
        number (owner, 2026-12-20: "There is only one limit, 1024 max child agents.")."""
        event = (msg["method"], msg.get("params") or {})
        if handle:
            handle(*event)
        else:
            self.events.append(event)

    async def admission_pause(self, seconds, handle=None):
        """Waits `seconds` before a command Muse could not admit is sent again, reading its stream meanwhile as a call
        does (its notifications to `handle` or kept; approvals decided in read), so nothing the harness says waits on
        nexus. No call is open, so no answer can come."""
        try:
            async with asyncio.timeout(seconds):
                while True:
                    msg = await self.read()
                    if "method" in msg:
                        self._event(msg, handle)
                        continue
                    raise Failure("The harness returned an unexpected response ID.")
        except TimeoutError:
            return

    async def _call(self, method, params, handle=None, timeout=45, *, quota_provider=None, optional=False,
                    written=None):
        # written: awaited once the request is written, before its answer is read (a turn's steering, which must
        # follow its prompt).
        tries = 0
        while True:
            try:
                return await self._call_once(method, params, handle, timeout, quota_provider=quota_provider,
                                             optional=optional, written=written if tries == 0 else None)
            except _Busy as busy:
                # Muse could not admit the command now (harness_busy): wait, then send it again, with a new commandId
                # where it has one (this one was never admitted). Never a failure, and no count of tries.
                self.calling = None
                if tries == 0:
                    print(f"{self.harness}: {method} waits for the harness's admission (Muse: {busy}); sent again "
                          f"until admitted", file=sys.stderr, flush=True)
                self.admission_waits += 1
                await self.admission_pause(admission_wait(tries), handle)
                tries += 1
                if isinstance(params, dict) and "commandId" in params:
                    from .backends import uuid7
                    params = {**params, "commandId": uuid7()}
                if tries and tries % 60 == 0:
                    print(f"{self.harness}: {method} still waits for the harness's admission after {tries} tries",
                          file=sys.stderr, flush=True)

    async def _call_once(self, method, params, handle=None, timeout=45, *, quota_provider=None, optional=False,
                         written=None):
        self.seq += 1
        await self.write({"id": self.seq, "method": method, "params": params})
        if written:
            await written()
        self.calling = (method, timeout)
        async with asyncio.timeout(timeout):
            while True:
                msg = await self.read()
                if "method" in msg:
                    self._event(msg, handle)
                    continue
                if msg.get("id") != self.seq:
                    raise Failure("The harness returned an unexpected response ID.")
                if "error" in msg:
                    err = msg["error"]
                    if optional:
                        return None
                    if harness_busy(self.harness, err):
                        raise _Busy(busy_words(err))
                    detail = str(err.get("message", "")).lower()
                    # Only retry a missing session before any user input was sent.
                    if method in {"session/load", "thread/resume", "session/resume"} and any(
                        s in detail
                        for s in ("not found", "unknown session", "no rollout found", "does not exist")
                    ):
                        code = "session-not-found"
                    elif (
                        method in {"authenticate", "account/read", "_x.ai/billing", "usage/refresh",
                                   "session/new", "session/load", "session/start", "session/resume"}
                        and err.get("code") in {-32000, -32001}
                        and detail.strip(". ") in {"auth required", "authentication required", "unauthorized",
                                                  "invalid token", "invalid_grant", "not authenticated",
                                                  "not logged in"}
                    ):
                        code = "no-credential"
                    elif method == "turn/steer" and err.get("code") == -32600 and (
                        detail == "no active turn to steer"
                        or re.fullmatch(r"expected active turn id `" + re.escape(params["expectedTurnId"])
                                        + r"` but found `[^`]+`", str(err.get("message", "")))
                    ):
                        code = "turn-ended"
                    elif quota_provider and turn_quota(quota_provider, err):
                        raise usage_limit(quota_reset(quota_provider, err))
                    elif quota_provider and turn_throttle(quota_provider, err):
                        raise rate_limit(quota_provider)
                    else:
                        code = "harness"
                    failure = Failure(refused(method, err), code, revoked=code == "no-credential")
                    # "Authentication required" is also what a harness says when it could not reach its provider to
                    # check the login: reach.refusal_cut looks for that before it is believed. With its data, where a
                    # harness says why.
                    failure.ambiguous = code == "no-credential"
                    failure.detail = json.dumps(err.get("data"))[:2000] if err.get("data") is not None else ""
                    failure.method = method
                    failure.rpc_code = err.get("code")
                    failure.rpc_error = err if isinstance(err, dict) else None
                    raise failure
                self.calling = None
                return msg["result"]


# Every control character (C0, DEL, C1) and line or paragraph separator: none is ever in a label.
_LABEL_BREAKERS = re.compile("[\u0000-\u001f\u007f-\u009f\u2028\u2029]+")
MAX_CHILD_LABELS = 1024


def child_label(text):
    """A child's label as the server takes it: one line with no control character, at most 120 characters."""
    line = " ".join(_LABEL_BREAKERS.sub(" ", text).split()) if isinstance(text, str) else ""
    return line if len(line) <= 120 else line[:119] + "\u2026"


class _PreemptHandle:
    def __init__(self, turn):
        self._turn = turn

    def pending(self):
        return self._turn.has_pending_person_steer()

    def wait_task(self):
        ev = asyncio.Event()
        if self.pending():
            ev.set()
            return asyncio.create_task(ev.wait())
        events = getattr(self._turn, "preempt_events", None)
        if events is None:
            events = self._turn.preempt_events = set()
        events.add(ev)
        async def _wait():
            try:
                await ev.wait()
            finally:
                events.discard(ev)
        return asyncio.create_task(_wait())


# The names a turn copies from args, as they are when it opens; nothing else on args ever lands on a turn. args is also
# where objects that outlive a turn are kept (args.grok_batch, the GrokBatchRunner Turn.grok_batch makes; the job
# sweeper, the sweep broker and ledger, host_ended, reset_asked, grok_batch_resume, the meter, the names), read through
# turn.args, and a copy of the whole of it shadowed Turn's own: one over Turn.grok_batch made every later turn of the
# process fail with "'GrokBatchRunner' object is not callable". A name read through a turn (turn.<name>, getattr(turn,
# "<name>", ...)) is listed here; test_driver's TurnTakesOnlyItsArgs fails on one that is neither listed nor kept off.
TURN_ARGS = frozenset({
    # The command line (main's parser): the harness, its account, the workspace and its walls, the AI's settings.
    "harness", "binary", "account", "cwd", "project_root", "limit", "write_dir", "read_dir", "keep_out", "no_memory",
    "account_capacity", "max_subagents", "no_sandbox", "bus_sender", "git_alias", "git_host", "ssh_login", "memory_dir",
    "resume", "model", "effort",
    # What main makes of it before serving: the account's provider module and home, the work routes, the instructions.
    "provider", "account_home", "work_routes", "instructions",
    # serve's: the server's ask-secret broker (secret_tool.served, Turn.run opens it).
    "asker",
    # The server line's tool bindings and features (serve, kind "server").
    "roadmap", "vault", "cairn", "reserve", "tool_principal", "fleet_config", "sprint", "toolkit", "sandbox", "nova",
    "native_bus", "bus_status", "ledger_ask", "repeat_wakes", "source", "house", "ui", "version", "discord", "mox_mail",
    "bsky",
})


class Turn:
    def __init__(self, args, prompt, number):
        # Only the names TURN_ARGS lists, and only those args has (a turn reads a missing one as its getattr default).
        self.__dict__.update({key: value for key, value in vars(args).items() if key in TURN_ARGS})
        self.args = args
        self.names = getattr(args, "names", None)   # harness_name.HarnessName: serve's, across the process's turns
        self.prompt = prompt
        self.number = number
        self.writing = False
        self.abandoned = False
        # The turn's outcome is decided and it is wrapping up (Turn.run's failure handler and finally): a stop that
        # comes now crossed its end and is ignored (docs/driver-protocol.md rule 7), never a cancel of the wrap-up.
        self.ending = False
        self.mail = {}
        self.children = 0       # the agents the harness reports running and the background programs
        self.reported = 0       # the count last written (child-agents): children less the stalled sub-agents
        self._stall_tick = None # the timer that looks for a stalled sub-agent (_stall_check)
        self.agent_count = 0    # the child agents the harness reports (backends' *Agents trackers)
        self.programs = set()   # the AI's own background programs the harness still runs (backends.codex_programs)
        self.busy = False       # the last busy line: the host is kept between turns (models/RpcWake.tla GreyMeansStopped)
        self.steers = []        # (id, text) of the messages the server wrote into this turn, not yet given the AI
        self.person_steers = set()   # ids of live person steers not yet taken into the harness
        self.preempt_events = set()  # in-flight MCP wait events woken on live person steer
        self.parent_tools = {}       # ACP parent toolCallId (no ':'): loop.time() started
        self.subagent_mcp_tools = set()  # ACP sub-agent call_mcp_tool toolCallIds ('<subagent>:<call>') in flight
        self._parent_tool_guard = None   # bounded timer releasing stale parent_tools if tool_call_update never came
        self._acp_live = False           # True while a live acp_prompt turn runs
        self._step_settle_until = 0.0    # loop.time() until foreground Antigravity generation settles
        self._step_settle_timer = None
        self.settled = False
        self.target = None      # (rpc, params of a turn/steer for a text) while a turn the harness steers runs
        self.flight = set()     # ids of the steers written to the harness, not yet answered
        self.sent = []          # those ids in the order written: a harness that queues prompts runs them in it
        self.ahead = True       # the turn's own prompt is unanswered (QUEUES: the harness runs it, not a steer)
        self.refused = set()    # ids the harness refused: never written again, kept for the next turn
        self.steer_tries = {}   # id -> the times the harness could not admit that steer yet (steer_busy)
        self.steer_retries = set()  # the waits before each such steer is offered again (steer_busy)
        # The harness's process, its RPC and the resources it holds (its tool socket among them), kept after a turn
        # while sub-agents it runs outlive it (docs/driver-protocol.md, "Waking the AI"); the next turn runs on it.
        self.host = None
        self.resources = None
        self.parked = False     # the host is parked (PARKS): kept with nothing on it, neither busy nor counted
        self.tool_link = None   # the kept host's connection to the nexus tools (tool_link.ToolLink)
        self.goal_prompt = False
        self.goal_steers = set()
        self.codex_goal = None        # CodexGoal while a Codex host is attached
        self.wake = False       # this turn opened for the driver's own wake
        self.peer = False       # this turn opened for peer/bus mail
        self.tools_used = False
        self.had_person_steer = False
        self.adopt = None       # the id of a turn the harness began itself, for this Nexus turn to take
        self.results = {}       # sub-agents' results the AI has not had, for the next turn (backends.codex_gather)
        self.paths = {}         # each Codex sub-agent's path, by its thread (backends.codex_gather)
        self.resets_at = None   # when an exhausted quota window resets, Unix seconds, as the harness said (codex_quota)
        self.credits_out = False  # Grok's billing, read this turn, said the included credits are used up (grok_quota)
        self.usage = {}         # the turn's token counts as the harness reported them, for its done (Turn.tokens)
        self.session_cost = None  # the harness's own estimate of the whole session's cost in USD, for its done
        # The model (and, on ACP, the effort) the harness session was set to; a kept host's next turn sets what the
        # server has chosen since (renew, backends).
        self.session_model = self.session_effort = None
        self.configs = []
        meter = getattr(args, "meter", None)
        if meter is None:
            from .health import SessionMeter
            meter = SessionMeter()
            args.meter = meter
        self.meter = meter
        self._meter_sent = None
        self.meter.begin_turn()

    def current_meter(self):
        """The process-wide session telemetry meter, attached lazily so Turn.__new__ test doubles work."""
        meter = getattr(self, "meter", None)
        if meter is None:
            args = getattr(self, "args", None)
            meter = getattr(args, "meter", None) if args is not None else None
        if meter is None:
            from .health import SessionMeter
            meter = SessionMeter()
            self.meter = meter
            if args is not None:
                args.meter = meter
        return meter

    def renew(self, prompt, number, wake, peer=False):
        """The next nexus turn on the host this one kept, at the model and effort the server last set: the harness's
        prompt selects either one that changed (backends.PROMPTS)."""
        self.prompt, self.number, self.wake = prompt, number, wake
        self.peer = peer
        self.tools_used = False
        self.had_person_steer = False
        self.goal_prompt = False
        self.goal_steers.clear()
        self.model = self.args.model or self.model
        self.effort = self.args.effort
        self.writing = self.abandoned = self.settled = self.ending = False
        self.usage, self.session_cost = {}, None
        self._meter_sent = None
        self.current_meter().begin_turn()
        self.steers = []
        if hasattr(self, "person_steers"): self.person_steers.clear()
        # A tool call still waiting when the next turn opens is a sub-agent's (the last turn's own calls ended with
        # it): it runs to its end, and no person's message of this turn stops it. Waking it here answered it with the
        # "interrupted" text and the child ended its work (johnny, 2026-12-08: children ending 0 with "Stopping so the
        # live message can run" whenever a status line, a timer or another child's result opened the parent's turn).
        if hasattr(self, "preempt_events"): self.preempt_events.clear()
        self.clear_parent_tools(push=False)
        self.clear_step_settle()
        self._acp_live = False
        if hasattr(self, "subagent_mcp_tools"): self.subagent_mcp_tools.clear()
        self.target = None
        self.flight, self.refused = set(), set()
        self.sent, self.ahead = [], True
        self.steer_tries = {}

    async def idle(self):
        """Between turns, with the host kept: reads it (backends.IDLE) until its harness has work for the AI, and
        returns the wake's prompt; the host is ended, and None returned, when it closes, or when nothing runs on it
        and no such work comes within IDLE_GRACE. models/RpcWake.tla: Wake, Timeout, HostCloses; docs/policy.md,
        "Nothing depends on remembering"."""
        if self.parked:
            return await self.parked_idle()
        proc, rpc = self.host
        reader = asyncio.ensure_future(IDLE[self.harness](rpc, self))
        try:
            while True:
                await asyncio.wait([reader], timeout=IDLE_GRACE)
                if reader.done():
                    return reader.result()
                if self.children == 0 and not (self.codex_goal and self.codex_goal.active):
                    break
        except (Failure, OSError, ValueError, TypeError, KeyError, AttributeError):
            pass
        finally:
            if not reader.done():
                reader.cancel()
                await asyncio.gather(reader, return_exceptions=True)
        await self.release(why=ENDED_IDLE)
        return None

    async def parked_idle(self):
        """Between turns on a parked host (PARKS): reads it until it closes or begins work of its own
        (backends.own_work), and then ends it; returns None. So nothing runs on a parked host while the AI shows
        stopped, and the next turn starts a new process (models/RpcChildAgents.tla Release, ParkedQuiet). A send cancels
        the read and runs the next turn on the host."""
        _, rpc = self.host
        why = ENDED_EXITED
        try:
            while not own_work(*await rpc.event()):
                pass
            why = ENDED_OWN_WORK
        except (Failure, OSError, ValueError, TypeError, KeyError, AttributeError):
            pass
        await self.release(why=why)
        return None

    def signed_in(self):
        """Whether the account still has its receipt: a parked host outlives no sign-out (Turn.run)."""
        try:
            return bool(enrolled(home_for(self.harness, self.account), self.harness))
        except (OSError, ValueError):
            return False

    async def release(self, stopped=False, why=ENDED_STOPPED):
        """Ends the kept host and everything it runs, its sub-agents among them (models/TurnStop.tla StopEndsTools);
        `why` is what ended it (host_ended)."""
        self.clear_parent_tools(push=False)
        self.clear_step_settle()
        if self.host is None:
            return
        proc, rpc = self.host
        self.host = None
        self.parked = False
        if not self.abandoned:
            self.args.host_ended = why
        if self.tool_link is not None:
            self.tool_link.end()    # its connections end with the host: no drop (tool_link)
        batch = getattr(self.args, "grok_batch", None) if self.harness == "grok" else None
        if batch is not None:
            # The batch's children use the host's project socket, which closes below: they end now, told why
            # (grok_batch.host_end), never left running on a dead socket.
            from .grok_batch import host_end
            await batch.end(host_end(why, person=why == ENDED_STOPPED, abandoned=self.abandoned))
        await reap(proc, None, stopped=True)
        if getattr(rpc, "tail", None) is not None:
            rpc.tail.close()
        if self.resources is not None:
            await self.resources.aclose()
            self.resources = None
        if not self.abandoned:
            self.reaped()
            self.say_busy(False)

    def say_busy(self, busy):
        """Says whether the harness has work of its own with no turn open: a host kept between turns, whatever runs on
        it, is never stopped (its agents run, it holds results, or it begins a turn of its own to give them), so the
        AI shows working until the host ends (docs/driver-protocol.md, "busy"; models/RpcWake.tla GreyMeansStopped)."""
        if busy != self.busy:
            self.busy = busy
            emit("busy", busy=busy)

    def queue_report(self):
        emit("queue", turn=self.number, steer=[i for i, _ in self.steers], follow_up=[])

    def take_steer(self, ident, text, person=False):
        self.steers.append((ident, text))
        if person:
            if not hasattr(self, "person_steers"): self.person_steers = set()
            self.person_steers.add(ident)
            self.had_person_steer = True
        self.queue_report()

    def silent_steer_ok(self, ident):
        return self.harness == "antigravity" and (
            bool(getattr(self, "tools_used", False)) or ident not in getattr(self, "person_steers", ())
        )

    def _loop_time(self):
        try:
            return asyncio.get_running_loop().time()
        except RuntimeError:
            return time.monotonic()

    def _schedule_push_steers(self):
        if self.target is None or self.settled:
            return
        try:
            loop = asyncio.get_running_loop()
        except RuntimeError:
            return
        loop.create_task(self.push_steers())

    def _arm_parent_tool_guard(self):
        guard = getattr(self, "_parent_tool_guard", None)
        if guard is not None:
            guard.cancel()
            self._parent_tool_guard = None
        tools = getattr(self, "parent_tools", None)
        if not tools:
            return
        try:
            loop = asyncio.get_running_loop()
        except RuntimeError:
            return
        delay = max(0.0, min(tools.values()) + PARENT_TOOL_HOLD_MAX_SECONDS - loop.time())
        self._parent_tool_guard = loop.call_later(delay, self._expire_parent_tools)

    def _expire_parent_tools(self):
        self._parent_tool_guard = None
        if not self.parent_tool_active():
            self._schedule_push_steers()
        else:
            self._arm_parent_tool_guard()

    def parent_tool_active(self):
        if self.harness not in QUEUES or getattr(self, "_ignore_parent_tools", False):
            return False
        tools = getattr(self, "parent_tools", None)
        if not tools:
            return False
        now = self._loop_time()
        expired = [k for k, started in tools.items() if now - started >= PARENT_TOOL_HOLD_MAX_SECONDS]
        for k in expired:
            tools.pop(k, None)
        if not tools:
            guard = getattr(self, "_parent_tool_guard", None)
            if guard is not None:
                guard.cancel()
                self._parent_tool_guard = None
            return False
        return True

    def clear_parent_tools(self, push=False):
        guard = getattr(self, "_parent_tool_guard", None)
        if guard is not None:
            guard.cancel()
            self._parent_tool_guard = None
        tools = getattr(self, "parent_tools", None)
        was_active = bool(tools)
        if tools:
            tools.clear()
        if push and was_active:
            self._schedule_push_steers()

    def clear_step_settle(self):
        timer = getattr(self, "_step_settle_timer", None)
        if timer is not None:
            timer.cancel()
            self._step_settle_timer = None
        self._step_settle_until = 0.0

    def note_acp_step_activity(self):
        if (self.harness not in QUEUES or not getattr(self, "_acp_live", False) or self.settled
                or getattr(self, "_ignore_parent_tools", False) or ANTIGRAVITY_IDLE_SETTLE <= 0):
            return
        timer = getattr(self, "_step_settle_timer", None)
        if timer is not None:
            timer.cancel()
            self._step_settle_timer = None
        try:
            loop = asyncio.get_running_loop()
        except RuntimeError:
            return
        self._step_settle_until = loop.time() + ANTIGRAVITY_IDLE_SETTLE
        self._step_settle_timer = loop.call_later(ANTIGRAVITY_IDLE_SETTLE, self._expire_step_settle)

    def _expire_step_settle(self):
        self._step_settle_timer = None
        if not self.parent_step_active():
            self._schedule_push_steers()
        else:
            rem = max(0.0, getattr(self, "_step_settle_until", 0.0) - self._loop_time())
            if rem > 0:
                try:
                    self._step_settle_timer = asyncio.get_running_loop().call_later(rem, self._expire_step_settle)
                except RuntimeError:
                    pass

    def parent_step_active(self):
        if self.parent_tool_active():
            return True
        if (self.harness not in QUEUES or not getattr(self, "_acp_live", False)
                or getattr(self, "_ignore_parent_tools", False) or ANTIGRAVITY_IDLE_SETTLE <= 0):
            return False
        return self._loop_time() < getattr(self, "_step_settle_until", 0.0)

    def note_acp_tool(self, key, name, status):
        """Tracks ACP parent vs sub-agent tool calls on Antigravity: sub-agent toolCallIds carry '<subagentId>:<callId>',
        while parent toolCallIds carry no ':'. Holding QUEUES steers while a parent tool call runs stops session/prompt
        from queuing invisibly behind a tool loop, and flushes as soon as parent tools complete."""
        if not isinstance(key, str) or not key:
            return
        terminal = status in _TERMINAL_TOOL_STATUSES
        if ":" in key:
            sub_mcp = getattr(self, "subagent_mcp_tools", None)
            if sub_mcp is None:
                sub_mcp = self.subagent_mcp_tools = set()
            if terminal:
                sub_mcp.discard(key)
            elif name == "call_mcp_tool":
                sub_mcp.add(key)
            return
        tools = getattr(self, "parent_tools", None)
        if tools is None:
            tools = self.parent_tools = {}
        if terminal:
            was_active = bool(tools)
            tools.pop(key, None)
            self._arm_parent_tool_guard()
            if was_active and not tools:
                if getattr(self, "_acp_live", False) and ANTIGRAVITY_IDLE_SETTLE > 0:
                    self.note_acp_step_activity()
                else:
                    self._schedule_push_steers()
        else:
            tools.setdefault(key, self._loop_time())
            self._arm_parent_tool_guard()

    def _only_subagent_mcp_active(self):
        return bool(getattr(self, "subagent_mcp_tools", None)) and not self.parent_tool_active()

    def preempt_person_steer(self):
        if self._only_subagent_mcp_active():
            return
        for ev in list(getattr(self, "preempt_events", ())):
            ev.set()

    def has_pending_person_steer(self):
        if self.harness not in QUEUES or self._only_subagent_mcp_active():
            return False
        person = getattr(self, "person_steers", ())
        for ident, _ in self.steers:
            if ident in self.refused:
                break
            if ident in person:
                return True
        return False

    def preempt_handle(self):
        return _PreemptHandle(self)

    async def steering(self, rpc, method, params):
        """The harness's turn runs and takes a message by `method`, its params `params(text)`: every one waiting goes to
        it now, and each the server writes later as it comes (push_steers). models/TurnStop.tla Steer; bound by
        drivers/rpc/turn_walk.py (TurnStopTrace.tla)."""
        self.target = (rpc, method, params)
        rpc.steered = self.steer_answer
        rpc.silent_steer_ok = self.silent_steer_ok
        rpc.push_steers = self.push_steers
        rpc.steer_busy = self.steer_busy
        await self.push_steers()

    def steer_busy(self, ident):
        """The harness could not admit the steer `ident` yet (harness_busy): it leaves flight unrefused, still first in
        line, and is offered again after a wait (ADMISSION_WAITS), with new params (a new commandId). False when it is
        not this turn's to offer again."""
        if ident not in self.flight:
            return False
        self.flight.discard(ident)
        tries = self.steer_tries.get(ident, 0)
        self.steer_tries[ident] = tries + 1

        async def again():
            await asyncio.sleep(admission_wait(tries))
            await self.push_steers()
        task = asyncio.get_running_loop().create_task(again())
        self.steer_retries.add(task)
        task.add_done_callback(self.steer_retries.discard)
        return True

    async def push_steers(self):
        """Offer the oldest unresolved message. A refused message and its successors stay in order for replay."""
        if self.target is None or self.settled or not self.steers:
            return
        if self.harness in QUEUES and self.parent_step_active():
            return
        ident, text = self.steers[0]
        if ident in self.flight or ident in self.refused:
            return
        if self.codex_goal is not None and self.codex_goal.steer is not None:
            return
        rpc, method, params = self.target
        self.flight.add(ident)
        self.sent.append(ident)
        request = goal_request(text, self.sid) if ident in self.goal_steers else None
        if request is not None:
            goal_method, body = request
            self.codex_goal.steer = (ident, goal_method, self.codex_goal.revision, self.push_steers)
            await rpc.write({"id": f"{STEER}{ident}", "method": goal_method, "params": body})
        else:
            await rpc.write({"id": f"{STEER}{ident}", "method": method, "params": params(text)})

    def steer_answer(self, ident, ok):
        """The harness took the message in (it leaves the queue: TurnStop.tla Accept) or refused it, as for a turn that
        ended first (it stays, for the next turn: Refuse). Antigravity answers its session/prompt when the turn that
        took it in ends."""
        if ident not in self.flight:
            return
        was_running = all(i != ident for i, _ in self.steers)
        self.flight.discard(ident)
        if was_running:
            self.clear_parent_tools(push=False)
            self.clear_step_settle()
        if ok:
            self.taken(ident)
        else:
            if hasattr(self, "person_steers"):
                self.person_steers.discard(ident)
            if any(i == ident for i, _ in self.steers):
                self.refused.add(ident)
        had_waiting_flight = bool(self.flight)
        self.running()
        if ok and had_waiting_flight:
            self.note_acp_step_activity()

    def taken(self, ident):
        """The harness took the message in: it leaves the queue (TurnStop.tla Accept)."""
        if hasattr(self, "person_steers"):
            self.person_steers.discard(ident)
        if any(i == ident for i, _ in self.steers):
            self.steers = [(i, t) for i, t in self.steers if i != ident]
            self.queue_report()

    def running(self):
        """A harness that queues prompts (QUEUES) runs them one at a time, in the order written: once every prompt
        ahead of a steer is answered, the harness runs that steer, so the AI has it, though its own answer comes only
        when it ends (fixtures/antigravity-1.5.16-subagent-prompt-during.json: the second prompt answers the first
        and runs at once, its reply streaming while the sub-agent runs on). It leaves the queue then, not at its
        answer, so the server never counts a message the AI has read as waiting (nexus_bus_status pending)."""
        if self.harness not in QUEUES or self.ahead:
            return
        for ident in self.sent:
            if ident in self.flight:
                self.taken(ident)
                return

    async def steered_end(self, rpc, handle=None):
        """The harness's turn ended: each steer written is answered before the turn's done, so that the queue the
        driver settles with is exact (TurnStop.tla Complete, then Finish). The harness answers every command. The
        notifications read meanwhile go to `handle` (an ACP turn's, which runs on until the prompts sent into it are
        answered), else wait for the next reader.

        Nothing more is written into it, but on a harness that queues prompts (QUEUES): there a steer is a prompt of
        its own, the harness's turn runs on while any is unanswered, and agy keeps one open for as long as its
        sub-agents run, so a message the server writes meanwhile goes to the harness as it comes, as the one before it
        did; held for the next turn, it waited until every sub-agent ended (Emma, 2026-12-02: 59 and 22 minutes).
        models/TurnStop.tla Queues: Steer (PromptOpen), Complete, Answer; NotHeldBehindAgents."""
        end_step = getattr(handle, "end_step", None)
        if end_step:
            end_step()
        self.ahead = False
        self.clear_parent_tools(push=False)
        self.clear_step_settle()
        if self.harness in QUEUES:
            was_flight = bool(self.flight)
            self.running()
            if was_flight:
                self.note_acp_step_activity()
            await self.push_steers()
        else:
            self.target = None
            rpc.push_steers = None
        while True:
            while self.flight:
                msg = await rpc.read(answered=lambda: not self.flight)
                if "method" not in msg:
                    continue
                if handle:
                    handle(msg["method"], msg.get("params") or {})
                else:
                    rpc.events.append((msg["method"], msg.get("params") or {}))
            if end_step:
                end_step()
            if (self.harness in QUEUES and self.children > 0
                    and any(i not in self.flight and i not in self.refused for i, _ in self.steers)):
                self.clear_parent_tools(push=False)
                self.clear_step_settle()
                await self.push_steers()
                if self.flight:
                    self.running()
                    self.note_acp_step_activity()
                    continue
            break
        self.clear_parent_tools(push=False)
        self.clear_step_settle()
        self._acp_live = False
        if hasattr(self, "subagent_mcp_tools"):
            self.subagent_mcp_tools.clear()
        self.target = None
        rpc.push_steers = None

    async def send_mail(self, args):
        def result(message, failed=False):
            return {"isError": failed, "content": [{"type": "text", "text": message}]}
        from .bus_tool import native_message, one_line, NO_REPEAT, TIMER_NEEDS_KEY
        if isinstance(args, dict):
            if isinstance(args.get("subject"), str) and not one_line(args["subject"]):
                return result("A subject is one line, with no control characters.", True)
            if "key" in args and not isinstance(args["key"], str):
                return result("A key must be a string. Omit it for an unkeyed message.", True)
            if "key" in args and not any(field in args for field in ("at", "in", "every")):
                return result("A key names a timed message; give at, in or every with it.", True)
            if "every" in args and "key" not in args:
                return result(TIMER_NEEDS_KEY, True)
            if "at" in args and "in" in args:
                return result("Give at or in, not both.", True)
        if not native_message(args):
            return result("Supply a recipient, a subject and a message body.", True)
        # A server from before timers would take every's in or at as one wake and drop the repeat: refused here.
        if "every" in args and not getattr(self, "repeat_wakes", False):
            return result(NO_REPEAT, True)
        return await self.mail_request("bus-send", args, result)

    async def query_bus(self, args, wait=30):
        from .bus_tool import status_query
        def result(message, failed=False):
            return {"isError": failed, "content": [{"type": "text", "text": message}]}
        query = status_query(args)
        if query is None:
            from .bus_tool import refusal
            return result(refusal(args), True)
        return await self.mail_request("bus-query", query, result, wait)

    async def health(self):
        self.tools_used = True
        """nexus_health: one short answer an AI reads before long work: are its tools up, does the bus answer,
        how many of its sub-agent slots are in use, and the session status meter (project_tools.HEALTH)."""
        from .health import health_text
        drops = getattr(getattr(self, "tool_link", None), "drops", None) or []
        if getattr(self, "bus_status", False):
            answer = await self.query_bus({"action": "pending"}, wait=HEALTH_WAIT)
            bus = {"kind": "query", "error": answer["isError"], "text": answer["content"][0]["text"]}
        elif getattr(self, "native_bus", False):
            bus = {"kind": "native"}
        elif getattr(self, "bus_sender", None):
            bus = {"kind": "sender"}
        else:
            bus = {"kind": "none"}
        return {"isError": False, "content": [{"type": "text", "text": health_text(
            drops, bus, self.capacity(), self.current_meter().snapshot())}]}

    def grok_batch(self):
        """Return the persistent GrokBatchRunner for Grok turns, or None for other harnesses."""
        if getattr(self, "harness", None) != "grok":
            return None
        args = getattr(self, "args", None)
        if args is None:
            return None
        from .grok_batch import GrokBatchRunner
        from .subagent_limit import DEFAULT
        batch = getattr(args, "grok_batch", None)
        if batch is None:
            batch = GrokBatchRunner(
                max_subagents=getattr(self, "max_subagents", DEFAULT),
                on_change=lambda: self.child_agents(),
            )
            batch.state.set_native_running(getattr(self, "agent_count", 0))
            args.grok_batch = batch
        else:
            batch.state.set_max_subagents(getattr(self, "max_subagents", DEFAULT))
            batch.set_on_change(lambda: self.child_agents())
        return batch

    def capacity(self):
        """The AI's sub-agent slots, as nexus_health reads them out: for Muse, used of limit and who holds them
        (spawn_slots.SpawnSlots); for another harness, which reports no limit, the sub-agents running, each by the
        label its harness gave it, and the background programs (spawn_slots.running_readout)."""
        slots = getattr(self, "slots", None)
        if slots is not None:
            return slots.readout()
        from .spawn_slots import running_readout
        from .subagent_limit import DEFAULT, knob
        tracker = getattr(self, "agents", None)
        said = list(tracker.labels()) if self.agent_count and hasattr(tracker, "labels") else []
        labels = [child_label(label) for label in said[:self.agent_count]]
        labels += [""] * (self.agent_count - len(labels))
        batch = self.grok_batch()
        if batch is not None:
            labels.extend(child_label(label) for label in batch.state.active_labels())
        # A stalled sub-agent (child_agents) is named so here: it runs, but showed no step for child_stall_ms.
        stalled = min(tracker.stalled_count(), self.agent_count) if (
            self.agent_count and hasattr(tracker, "stalled_count")) else 0
        if stalled:
            labels[-stalled:] = [f"stalled, no step for {round(tracker.stall_seconds / 60)}m: {label or 'unlabelled'}"
                                 for label in labels[-stalled:]]
        # The limit the driver gave the harness (ais.json max_subagents), or none where the harness has no setting.
        limit = getattr(self, "max_subagents", DEFAULT) if knob(self.harness) else None
        out = running_readout(self.harness, labels, len(getattr(self, "programs", ())), limit)
        if batch is not None:
            out += "\n" + batch.state.health_line()
        return out

    async def reconcile_jobs(self, broker, *, seconds=None):
        """The turn's prompt with its return summary's nexus_ssh jobs reconciled (broker_tools.reconcile_summary),
        within RECONCILE_SECONDS in all; the prompt as it came when there is no broker, no ledger, nothing to ask, or
        whatever goes wrong. Asks the ledger as the sweep does (no tool call of the AI's)."""
        from . import broker_tools
        prompt = getattr(self, "prompt", None)
        if (not broker or not getattr(self, "ledger_ask", False) or not isinstance(prompt, str)
                or broker_tools.UNSEEN not in prompt):
            return
        async def state_of(host, job):
            return await broker_tools.job_state(host, job, **broker)
        try:
            async with asyncio.timeout(RECONCILE_SECONDS if seconds is None else seconds):
                self.prompt = await broker_tools.reconcile_summary(
                    prompt, lambda name, fields: self.ask_ledger(name, fields, used=False), state_of)
        except Exception as exc:
            print(f"nexus-rpc-driver: {self.harness} turn {self.number}: its jobs were not reconciled: "
                  f"{type(exc).__name__}", file=sys.stderr, flush=True)

    def kick_job_sweep(self, broker=None):
        """Sweeps the AI's automatic nexus_ssh declarations (broker_tools.sweep_ssh_jobs) in the background: one loop a
        driver (on its args, which outlive each Turn), with the broker binding of the newest turn that had one, asking
        the ledger as the newest turn (the server takes a ledger ask from the open turn, or after the last one), and as
        no tool call of the AI's. Never fails the turn."""
        from . import broker_tools
        args = self.args
        if broker is not None:
            args.sweep_broker = broker
        if not getattr(args, "sweep_broker", None) or not getattr(self, "ledger_ask", False):
            return
        try:
            args.sweep_ledger = lambda name, fields: self.ask_ledger(name, fields, used=False)
            sweeper = getattr(args, "job_sweeper", None)
            if sweeper is None:
                async def ended(host, job):
                    return await broker_tools.job_ended(host, job, **args.sweep_broker)

                sweeper = args.job_sweeper = broker_tools.JobSweeper(lambda: broker_tools.sweep_ssh_jobs(
                    lambda name, fields: args.sweep_ledger(name, fields), ended))
            sweeper.kick()
        except Exception:
            pass

    async def ask_ledger(self, name, args, used=True):
        """nexus_own and nexus_duty (docs/coming-back.md): one ledger line, answered as a bus-send is."""
        from .bus_tool import ledger_args
        def result(message, failed=False):
            return {"isError": failed, "content": [{"type": "text", "text": message}]}
        fields = ledger_args(name, args)
        if fields is None:
            return result("Invalid ledger call: see the tool's schema.", True)
        if not used:
            return await self.mail_request("ledger", fields, result, used=False)
        return await self.mail_request("ledger", fields, result)

    async def house_request(self, name, args):
        """nexus_rough_edge, nexus_asked, nexus_ui, nexus_version or nexus_discord: one `house` line, answered by the server's bus-result.
        Checked here first (house_tool.house_fields), so invalid calls are refused at once and nothing is sent."""
        from .house_tool import Refused, house_fields
        def result(message, failed=False):
            return {"isError": failed, "content": [{"type": "text", "text": message}]}
        try:
            action, fields = house_fields(name, args)
        except Refused as why:
            return result(str(why), True)
        if action == "discord":
            return await self.mail_request("house", {"action": action, **fields}, result, wait=35)
        return await self.mail_request("house", {"action": action, **fields}, result)

    async def mox_mail_request(self, args):
        """nexus_mail (t-v1-mail-min): one `mail` line, answered by the server's bus-result."""
        from .mail_tool import Refused, mail_fields
        def result(message, failed=False):
            return {"isError": failed, "content": [{"type": "text", "text": message}]}
        try:
            fields = mail_fields(args)
        except Refused as why:
            return result(str(why), True)
        return await self.mail_request("mail", fields, result, wait=35)

    async def bsky_request(self, args):
        """nexus_bsky: one `bsky` line, answered by the server's bus-result after server-side AT Protocol execution."""
        from .bsky_tool import Refused, bsky_fields
        def result(message, failed=False):
            return {"isError": failed, "content": [{"type": "text", "text": message}]}
        try:
            fields = bsky_fields(args)
        except Refused as why:
            return result(str(why), True)
        return await self.mail_request("bsky", fields, result, wait=35)

    async def mail_request(self, kind, args, result, wait=30, used=True):
        if used:    # the driver's own asks (the job sweep) are no tool call of the AI's
            self.tools_used = True
        nonce = uuid.uuid4().hex
        msg = {"turn": self.number, "nonce": nonce, **args}
        if len(json.dumps({"kind": kind, **msg}, ensure_ascii=False).encode()) >= LIMIT:
            return result("The message exceeds the nexus driver line limit.", True)
        reply = self.mail[nonce] = asyncio.get_running_loop().create_future()
        try:
            emit(kind, **msg)
            answer = await asyncio.wait_for(reply, wait)
            return result(answer["error"] or answer["receipt"], bool(answer["error"]))
        except TimeoutError:
            return result("nexus did not confirm delivery before the timeout.", True)
        finally:
            self.mail.pop(nonce, None)

    def credential(self, plan):
        emit("credential", billing="subscription", plan=plan)

    def session(self, sid):
        if not isinstance(sid, str) or not SESSION_ID.fullmatch(sid):
            raise Failure("The harness returned an invalid session ID.")
        self.args.resume = sid
        if self.names is not None:
            self.names.session(sid)
        batch = getattr(self.args, "grok_batch", None) if self.harness == "grok" else None
        if batch is not None and getattr(self.args, "account_home", None) is not None:
            # A new conversation's id, known now: its batch ledger is written under it from here on.
            batch.attach_ledger(self.args.account_home, sid)
        if getattr(self, "room", None):
            from .project_tools import keep_room
            keep_room(self.room, sid)
        emit("session", id=sid)
        return sid

    async def ask_reset(self, rpc):
        """A usage limit whose failure, and the usage the turn read, gave no reset time: one query of the harness's own
        usage read for it, on the host the turn ran on (backends.RESET_QUERIES; Glenn, 2026-12-01: "You can add a load
        if you have something you can QUERY to get it (once)"). Once while the account is out: never retried, never on a
        timer; a turn answered with no error lets the next limit ask again. Whatever goes wrong is no reset time."""
        query = RESET_QUERIES.get(self.harness)
        if query is None or rpc is None or getattr(self.args, "reset_asked", False):
            return None
        self.args.reset_asked = True
        try:
            async with asyncio.timeout(RESET_QUERY_SECONDS):
                await query(rpc, self)
        except (Failure, TimeoutError, OSError, EOFError, ValueError, KeyError, TypeError, AttributeError) as exc:
            print(f"nexus-rpc-driver: {self.harness} turn {self.number}: no reset time read: {type(exc).__name__}",
                  file=sys.stderr, flush=True)
            return None
        return self.resets_at

    async def grok_refused(self, rpc, exc, code, cause):
        """Grok 1.0.100 refuses a prompt on an account whose included credits are used up with only a JSON-RPC
        "Internal error" (johnny, 2026-12-05 from 17:18Z: every prompt, the server log saying nothing else), never a
        typed limit (turn_quota). Glenn, 2026-12-05: "I think Johnny is out of credits, but due to something specific to
        Grok we are not picking up on it." The refusal's own data goes to the server's log (redacted), so the next one
        is diagnosable. Grok's own billing then decides: the read this turn's start made (grok_quota), else the one
        query of it (ask_reset: once, until a turn is answered with no error, so never a loop). Used up, and no
        on-demand billing: out of credits, with the period's end as the reset time. Anything else, or a read that
        cannot tell: the refusal stays what it was, never a cause made up."""
        print(f"nexus-rpc-driver: grok turn {self.number}: session/prompt refused: code {getattr(exc, 'rpc_code', None)}, "
              f"{redacted(cause)}; data {redacted(getattr(exc, 'detail', '')) or 'none'}", file=sys.stderr, flush=True)
        if not self.credits_out:
            await self.ask_reset(rpc)
        if not self.credits_out:
            return code, cause
        print(f"nexus-rpc-driver: grok turn {self.number}: its billing says the included credits are used up: "
              f"out of credits", file=sys.stderr, flush=True)
        return "usage-limit", str(usage_limit())

    def missing(self):
        self.args.resume = None
        self.current_meter().reset_session()
        error("session-not-found", "The harness could not find the saved conversation.", turn=self.number)

    def quota(self, minutes, percent, model=""):
        if (type(minutes) is int and 1 <= minutes <= 525600
                and type(percent) in (int, float) and not isinstance(percent, bool)
                and math.isfinite(percent) and 0 <= percent <= 2147483647):
            emit("quota", minutes=minutes, used_percent=round(percent), **({"model": model} if model else {}))
            self.current_meter().record_quota(minutes, percent, model)

    def emit_meter(self):
        """Emit a session-usage update whenever live context/tokens/cost changes."""
        snap = self.current_meter().snapshot()
        payload = {}
        if "context_used" in snap:
            payload["context_used"] = snap["context_used"]
        if "context_window" in snap:
            payload["context_window"] = snap["context_window"]
        tokens = snap.get("tokens")
        if isinstance(tokens, dict):
            payload["input_tokens"] = tokens.get("input", 0)
            payload["output_tokens"] = tokens.get("output", 0)
            payload["cache_read_tokens"] = tokens.get("cached_read", 0)
            payload["cache_write_tokens"] = tokens.get("cached_write", 0)
        if "cost_usd" in snap:
            payload["session_cost_usd"] = snap["cost_usd"]
        if not payload or payload == getattr(self, "_meter_sent", None):
            return
        self._meter_sent = payload
        emit("session-usage", **payload)

    def tokens(self, input=None, output=None, cache_read=None, cache_write=None, *, meter=True):
        """Adds one report of the harness's token counts to the turn's (its done's `usage`, docs/driver-protocol.md):
        `input` the input not read from or written to a cache, as Claude's input_tokens. A count the harness did not
        give, or one that is not a whole number from zero, is left out, never guessed."""
        for key, value in (("input_tokens", input), ("output_tokens", output), ("cache_read_tokens", cache_read),
                           ("cache_write_tokens", cache_write)):
            if type(value) is int and 0 <= value < 2**53:
                self.usage[key] = min(self.usage.get(key, 0) + value, 2**53 - 1)
        if meter:
            self.current_meter().add_tokens(input, output, cache_read, cache_write)

    def cost(self, usd):
        """The harness's own estimate of what the whole session has cost so far, in US dollars (its done's
        `session_cost_usd`); the latest it gave stands."""
        if type(usd) in (int, float) and not isinstance(usd, bool) and math.isfinite(usd) and usd >= 0:
            self.session_cost = float(usd)
            self.current_meter().set_cost(usd)

    def child_agents(self, count=None):
        """Reports the turn's running child agents, and the background programs the harness runs for the AI, when
        their number or what they work on changes (docs/driver-protocol.md); count, when given, is the harness's
        agents. Each agent's label is the one its harness gave it at its start (the tracker's labels(), cut to one
        line of 120 characters); a program has none. Labels go only when one says something."""
        if count is not None:
            self.agent_count = count
        batch = getattr(getattr(self, "args", None), "grok_batch", None) if getattr(self, "harness", None) == "grok" else None
        if batch is not None and count is not None:
            # A native child may be the only worker that can free a slot for the queue.
            batch.update_native_running(count)
        batch_active = batch.state.active_count() if batch is not None else 0
        total = self.agent_count + batch_active + len(self.programs)
        tracker = getattr(self, "agents", None)
        # A sub-agent shown stalled (backends.AntigravityAgents.check_stalls; server_limits child_stall_ms) runs on but
        # is no live pip: the count leaves it out, and its label with it (the tracker lists the live first).
        stalled = min(tracker.stalled_count(), self.agent_count) if (
            self.agent_count and hasattr(tracker, "stalled_count")) else 0
        live = self.agent_count - stalled
        shown = total - stalled
        said = list(tracker.labels()) if live and hasattr(tracker, "labels") else []
        labels = [child_label(label) for label in said[:min(live, MAX_CHILD_LABELS)]]
        if batch is not None and batch_active:
            labels.extend(child_label(label) for label in batch.state.active_labels())
            labels = labels[:MAX_CHILD_LABELS]
        labels += [""] * max(0, min(shown, MAX_CHILD_LABELS) - len(labels))
        if not any(labels):
            labels = []
        # Each agent's model and effort as its harness reported them at its start (/agents; tracker.runs()); "" where
        # it reported none, and for a program. Sent only when one says something, as the labels are.
        said = list(tracker.runs()) if live and hasattr(tracker, "runs") else []
        runs = [(child_label(model or ""), child_label(effort or ""))
                for model, effort in said[:min(live, MAX_CHILD_LABELS)]]
        if batch is not None and batch_active:
            runs.extend((child_label(model or ""), child_label(effort or "")) for model, effort in batch.state.active_runs())
            runs = runs[:MAX_CHILD_LABELS]
        runs += [("", "")] * max(0, min(shown, MAX_CHILD_LABELS) - len(runs))
        models = [model for model, _ in runs] if any(model for model, _ in runs) else []
        efforts = [effort for _, effort in runs] if any(effort for _, effort in runs) else []
        self.children = total
        if (shown, labels, models, efforts) != (getattr(self, "reported", 0), getattr(self, "labels", []),
                                                getattr(self, "models", []), getattr(self, "efforts", [])):
            self.reported = shown
            self.labels = labels
            self.models = models
            self.efforts = efforts
            emit("child-agents", count=shown, **({"labels": labels} if labels else {}),
                 **({"models": models} if models else {}), **({"efforts": efforts} if efforts else {}))
        self._arm_stall_tick(tracker)

    def _arm_stall_tick(self, tracker):
        """The timer for the next sub-agent that would be stalled with no step meanwhile (_stall_check), on the event
        loop's clock; none while no sub-agent runs live. No step arrives from one that is stalled, so only a timer can
        see it."""
        if getattr(self, "_stall_tick", None) is not None:
            self._stall_tick.cancel()
        self._stall_tick = None
        at = tracker.next_stall_at() if self.agent_count and hasattr(tracker, "next_stall_at") else None
        if at is None:
            return
        try:
            loop = asyncio.get_running_loop()
        except RuntimeError:
            return
        self._stall_tick = loop.call_later(max(0.0, at - tracker.now()), self._stall_check)

    def _stall_check(self):
        """The stall timer: marks the sub-agents with no step for child_stall_ms stalled, and writes the count."""
        self._stall_tick = None
        tracker = getattr(self, "agents", None)
        if tracker is not None and hasattr(tracker, "check_stalls"):
            tracker.check_stalls()
        self.child_agents()

    def program(self, key, running):
        """A background program of the AI's starts (running) or ends."""
        (self.programs.add if running else self.programs.discard)(key)
        self.child_agents()

    def reaped(self):
        """The harness process is ended, and every agent and program it ran with it: the count is zero."""
        self.programs.clear()
        self.child_agents(0)

    def goal(self, state, text=""):
        """What the harness said of its own goal (docs/goals.md): set with the text it holds, or cleared."""
        if state == "set" and isinstance(text, str) and text:
            emit("goal", state="set", text=text)
        elif state == "cleared":
            emit("goal", state="cleared")

    def delta(self, value):
        if not isinstance(value, str):
            raise Failure("The harness returned non-text output.")
        # A harness's own out-of-credits notice said as reply text is the turn's usage limit, never text in the
        # transcript (Glenn, 2026-12-02: "they shouldn't tell me they are out of credits in the text"): the window
        # shows the one "Out of credits" bubble, and the server holds the account to the reset time it names.
        limit = quota_notice(self.harness, value, backends.now())
        if limit is not None:
            raise limit
        for pos in range(0, len(value), 32000):
            emit("text", turn=self.number, delta=value[pos : pos + 32000])
            self.writing = True

    def end(self):
        if self.writing:
            emit("text-end", turn=self.number)
            self.writing = False

    def block(self, value):
        self.delta(value)
        self.end()

    async def run(self):
        asker = getattr(self, "asker", None)
        if asker:
            asker.opened()   # RpcAskSecret.tla Open
        home = self.account_home
        env = process_env(self.harness, home)
        if self.parked and not self.signed_in():
            # Signed out while parked: the host goes, and the turn starts as any does (and fails no-credential).
            await self.release(why=ENDED_SIGNED_OUT)
        kept = self.host
        replaced = None
        if kept and self.tool_link is not None and self.tool_link.replace():
            # Its tools could not be reconnected: this turn runs on a new host, with a new connection (tool_link), and
            # the AI is told so with its first tool result (ToolLink.carry).
            replaced = self.tool_link
            await self.release(why=ENDED_TOOLS)
            kept = self.host
        resources = self.resources if kept else AsyncExitStack()
        proc, rpc = kept if kept else (None, None)
        receipt = None
        outcome = "error"
        fatal = False
        keep = False
        turn_only = False   # the harness failed this turn alone and is up (Failure.turn_only): kept as a good end's
        try:
            if kept:
                await PROMPTS[self.harness](rpc, self)
                outcome = "ok"
                self.args.reset_asked = False
                return False
            try:
                receipt = enrolled(home_for(self.harness, self.account), self.harness)
            except FileNotFoundError:
                receipt = None
            if receipt is None:
                raise Failure("The named account needs a provider sign-in.", "no-credential")
            capacity_fd = None
            if self.harness == "codex" and getattr(self, "account_capacity", None) is not None:
                from .codex_capacity import reserve
                if not 2 <= self.account_capacity <= 1024:
                    raise ValueError("invalid Codex account capacity")
                queue = home.parents[2] / "account-capacity" / self.account
                capacity_fd, width = await resources.enter_async_context(
                    reserve(queue, self.account_capacity, self.max_subagents + 1))
                self.max_subagents = width - 1
            options = {}
            self.tool_link = None
            if self.harness == "codex":
                options = {"keep_out": self.keep_out, "limited": bool(self.limit)}
                if getattr(self, "no_sandbox", False):
                    options = {"admin": True}
                if getattr(self, "bus_sender", None):
                    options["bus_sender"] = self.bus_sender
                if getattr(self, "write_dir", []):
                    options["write_dirs"] = self.write_dir
                # With no memory, Codex's own memories off too (codex_account.MEMORY_OFF).
                if getattr(self, "no_memory", False):
                    options["memory_off"] = True
                if getattr(self, "read_dir", []):
                    options["read_dirs"] = self.read_dir
                if not options.get("admin"):
                    # The AI's own TMPDIR (a shell here-document and mktemp need one), fresh for this start inside
                    # the temporary directory the server made for this AI, whose parent no wall writes; or inside its
                    # work dir when the server named none (codex_account.temp_parent). The shared temporary
                    # directories are never written (codex_account.SHARED_TMP_ROOTS). Its GitHub repository is
                    # reached through the driver (git_grant): its key never enters the sandbox.
                    options["tmp_dir"] = resources.enter_context(tempfile.TemporaryDirectory(
                        prefix="nexus-codex-tmp-", dir=temp_parent(self.cwd)))
                    if getattr(self, "memory_dir", None):
                        options["memory_dir"] = self.memory_dir
            admin = getattr(self, "no_sandbox", False)
            project = project_enabled(self.harness, self.limit or admin, self.cwd, self.project_root)
            wall = getattr(self, "sandbox", None)
            if project and not admin and not self.project_root and not (wall and os.access(wall, os.X_OK)):
                # The default project needs the sandbox packaged with the server; a named project root fails loudly
                # without it (project_tools), the default says so to the AI and runs on without the shell.
                project = False
                self.instructions += NO_SANDBOX_LINE
            if getattr(self, "memory_dir", None):
                # Codex's own tools reach it (its profile grants it), as the project shell does (project_tools); with
                # neither, the AI has its index and no way to change it this conversation.
                self.instructions += memory_text(self.memory_dir, admin or self.harness == "codex" or bool(project))
            grant = None
            if not admin and (self.harness == "codex" or project):
                # Every AI's git reaches GitHub through its driver (git_grant.py): the person's login unless the AI
                # has its own ssh alias (--git-alias), never a key or token in the sandbox. The admin has no sandbox
                # and runs git as the login itself.
                from .git_grant import GitGrant, codex_socket_root
                ai = ai_name(self)
                grant_kwargs = {"ai": ai}
                if self.harness == "codex":
                    grant_kwargs["base"] = codex_socket_root()
                if getattr(self, "git_host", None):
                    # Routes to second git hosts of the server's closed list (--git-host, the launcher's, once each:
                    # the home's and any extra routes): the grant takes over those hosts' URLs too, on the AI's own
                    # alias for each, and reaches only the repositories the routes name.
                    from .git_grant import parse_routes
                    grant_kwargs["route"] = parse_routes(self.git_host)
                grant = await resources.enter_async_context(
                    GitGrant(getattr(self, "git_alias", None) or "github.com", **grant_kwargs))
                if self.harness == "codex":
                    options["git_grant"] = grant
            if (project or self.harness == "codex") and (getattr(self, "write_dir", []) or getattr(self, "read_dir", [])):
                # Where the AI's commands run (Codex's own sandbox, every other harness's project shell).
                self.instructions += extra_dirs_line(self.write_dir, self.read_dir)
            native = getattr(self, "native_bus", False)
            roadmap = getattr(self, "roadmap", None)
            fleet_config = getattr(self, "fleet_config", None)
            vault = getattr(self, "vault", None)
            cairn = getattr(self, "cairn", None)
            reserve = getattr(self, "reserve", None)
            toolkit = getattr(self, "toolkit", None)
            # GitHub and ssh as tools on the person's logins (broker_tools), for every AI with tools of its own.
            broker = broker_binding(self.harness, project, ai_name(self), self.cwd, vault,
                                    getattr(self, "ssh_login", None), admin=admin)
            # A return summary's nexus_ssh jobs, said as their machines say them now, before the prompt is given
            # (broker_tools.reconcile_summary): a job that finished while the turn before failed is told finished.
            await self.reconcile_jobs(broker)
            # The AI's automatic nexus_ssh declarations whose jobs have finished are released, now and after the
            # turn's done (broker_tools.JobSweeper; docs/coming-back.md "Jobs on other machines").
            self.kick_job_sweep(broker)
            sprint = getattr(self, "sprint", None)
            nova = getattr(self, "nova", None)
            # nexus_ask_secret for every harness (secret_tool), as the Claude driver's AI has it, on a server that
            # takes asks (its features line named "secrets"); a driver with no such server runs as it did.
            asker = secret_tool.served(self)
            source = getattr(self, "source", None)
            house = getattr(self, "house", False)
            ui = getattr(self, "ui", False)
            version = getattr(self, "version", False)
            discord = getattr(self, "discord", False)
            bsky = getattr(self, "bsky", False)
            mox_mail = getattr(self, "mox_mail", False)
            if (project or native or roadmap or fleet_config or vault or cairn or reserve or toolkit or broker or sprint
                    or nova or asker or source or house or ui or version or discord or bsky or mox_mail):
                from .project_tools import project_tools
                self.tool_link = ToolLink(self.harness).carry(replaced)
                # A harness walled whole on Linux reaches no unix socket: its MCP command is nexus-sandbox dial, over
                # a descriptor the driver passes it (dial.py); elsewhere nc on the socket.
                dial_wall = linux_wall() if getattr(self.provider, "LINUX_WALL", False) and sys.platform.startswith("linux") else None
                room, socket = await resources.enter_async_context(project_tools(
                    home, self.cwd if project else None, self.keep_out, getattr(self, "bus_sender", None),
                    native_send=self.send_mail if native else None, health=self.health, query_bus=self.query_bus if getattr(self, "bus_status", False) else None,
                    ledger=self.ask_ledger if getattr(self, "ledger_ask", False) else None,
                    source=source, house=self.house_request if house else None, ui=self.house_request if ui else None, version=self.house_request if version else None, discord=self.house_request if discord else None, bsky=self.bsky_request if bsky else None, mail=self.mox_mail_request if mox_mail else None, roadmap=roadmap, fleet_config=fleet_config, vault=vault, cairn=cairn, reserve=reserve,
                    toolkit_path=toolkit, wall=getattr(self, "sandbox", None), admin=admin, sprint=sprint, nova=nova,
                    routes=getattr(self, "work_routes", None) if project else None,
                    git_grant=grant if project else None, broker=broker, resume=self.args.resume,
                    link=self.tool_link,
                    # Its own conversation's harness data (project_tools.antigravity_grants), by the id it has then.
                    conversation=(lambda: self.args.resume) if self.harness == "antigravity" and project else None,
                    memory=getattr(self, "memory_dir", None) if project else None,
                    # A nexus-worker sub-agent's definition carries them: it inherits none of the parent's.
                    instructions=self.instructions if self.harness == "antigravity" else None,
                    ask_secret=asker.ask if asker else None,
                    vault_set=asker.set_vault if asker else None,
                    preempt=self.preempt_handle(),
                    on_tool_call=lambda: setattr(self, "tools_used", True),
                    write_dirs=getattr(self, "write_dir", []), read_dirs=getattr(self, "read_dir", []),
                    child_batch=self.grok_batch().handle_tool if self.harness == "grok" else None))
                self.room = room
                self.project_socket = socket
                self.mcp_spec = mcp_spec(socket, dial_wall)
                # Set before the child batch is bound: its served_tools (backends.served_methods) reads it, and read
                # unset it is False, so every child worker's project_shell, nexus_github and nexus_ssh call was refused
                # and Grok ended the worker's turn after its first message (Johnny, 2026-12-17 19:26 ET: 56 of 66
                # workers "finished" in 20-45 s, each turn_completed stop_reason cancelled, PermissionRejected).
                self.project_enabled = bool(project)
                if dial_wall:
                    from .dial import dial_link
                    self.dial_fd = await resources.enter_async_context(dial_link(socket))
                    options["dial_fd"] = self.dial_fd
                if self.harness == "grok":
                    batch = self.grok_batch()
                    prev_resume = getattr(self.args, "grok_batch_resume", None)
                    if prev_resume is not None and self.args.resume != prev_resume:
                        await batch.reconcile_clear()
                    self.args.grok_batch_resume = self.args.resume
                    # The conversation's batch ledger: a driver restarted restores it (grok_batch.attach_ledger).
                    batch.attach_ledger(home, self.args.resume)
                    # A child worker reaches the tools as this host's harness does: its command for them, and in a
                    # Linux wall the dial descriptor this host's resources hold (grok_batch._run_grok_worker_acp).
                    batch.bind_context(
                        binary=self.binary,
                        home=home,
                        cwd=self.cwd,
                        project_socket=socket,
                        # Read as each worker starts, so it is the tools this host serves then (2026-12-17: a set
                        # read here, before project_enabled was set, held no project_shell, and every worker's first
                        # call was refused).
                        served_tools=lambda: backends.served_methods(self) - {"nexus_child_batch"},
                        model=getattr(self, "model", None),
                        mcp=self.mcp_spec,
                        dial_fd=options.get("dial_fd"),
                    )
                options["project_socket"] = socket
                if project:
                    self.instructions += project_line(Path(self.cwd).resolve())
                if self.harness == "muse" and project:
                    self.instructions += MUSE_SHELL_LINE
                # Children on any model at any effort, medium by default (the owner, 2026-12-18): Grok's and Muse's
                # by the generated types of the account's catalog (worker_types), given to chat_command to write.
                worker_models = None
                if self.harness in ("grok", "muse"):
                    from .worker_types import account_catalog
                    worker_models = account_catalog(self.harness, getattr(self, "account", None))
                    options["worker_models"] = worker_models
                if self.harness == "muse":
                    # The host outlives the turn while a sub-agent runs, and their results come as a new turn (Turn.run).
                    from .muse_account import subagent_instructions
                    self.instructions += subagent_instructions(worker_models)
                if self.harness == "grok":
                    from .grok_account import child_line
                    self.instructions += GROK_TOOLS_LINE + child_line(worker_models)
                if self.harness == "codex":
                    self.instructions += codex_child_line()
                if self.harness == "antigravity":
                    self.cwd = str(room)
                    self.instructions += ANTIGRAVITY_WORKER_LINE
                if native:
                    self.instructions += NATIVE_BUS_LINE
            try:
                command = await asyncio.to_thread(
                    self.provider.chat_command, self.binary, home, self.cwd, **options
                )
                if self.harness == "muse" and self.resume:
                    from .muse_account import settle_session_subagents
                    await asyncio.to_thread(settle_session_subagents, home, self.resume)
            except (OSError, ValueError, subprocess.SubprocessError) as err:
                raise Failure(
                    "The isolated harness could not start. Check its installed version and workspace path.",
                    "other",
                ) from err
            if self.harness in {"grok", "muse"} or (self.harness == "antigravity" and not options):
                self.cwd = str(home / "room")
            if project:
                # The harness starts in its private room, never in the work directory (docs/accounts.md, "Where a
                # sub-agent starts"): the AI and its sub-agents are told which one is theirs.
                self.instructions += place_text(self.args.cwd, self.cwd)
            # How many sub-agents the AI runs at once (ais.json max_subagents), by the harness's own setting: an
            # environment variable or a setting on its command line; nothing for a harness with none (subagent_limit).
            from .subagent_limit import DEFAULT as SUBAGENTS_DEFAULT, apply as limit_subagents
            command = limit_subagents(self.harness, getattr(self, "max_subagents", SUBAGENTS_DEFAULT), command, env)
            if self.harness == "grok":
                env["GROK_AGENT"] = "nexus-conversation"
                if getattr(self, "no_memory", False):
                    # Grok's own cross-session memory, off for the whole process: GROK_MEMORY=0 wins over its
                    # config.toml and its managed remote setting (Grok's own docs, in the 1.0.92 binary).
                    env["GROK_MEMORY"] = "0"
            # Its stderr's last lines, for a refused login to be told from a network that is not there (reach.cut).
            started = time.time()
            tail, stderr = await reach.Tail.open()
            dial_fd = options.get("dial_fd")
            try:
                proc = await asyncio.create_subprocess_exec(
                    *walled(command, env),
                    env=env,
                    cwd=self.cwd,
                    pass_fds=tuple(fd for fd in (dial_fd, capacity_fd) if fd is not None),
                    stdin=-1,
                    stdout=-1,
                    stderr=stderr,
                    start_new_session=True,
                    umask=0o077,
                    limit=RPC_LINE_LIMIT,
                )
            except BaseException:
                tail.close()
                raise
            finally:
                os.close(stderr)
            rpc = Rpc(proc, harness=self.harness)
            rpc.tail, rpc.started = tail, started
            rpc.names = self.names
            if self.tool_link is not None and self.harness == "muse":
                # Muse reconnects a forfeited MCP server only when told (tool_link): the driver tells it.
                rpc.link = self.tool_link
                self.tool_link.attach(rpc.write)
            self.host, self.resources = (proc, rpc), resources
            await BACKENDS[self.harness](rpc, self)
            outcome = "ok"
            self.args.reset_asked = False   # the credits are back: the next limit may ask its reset time once
        except asyncio.CancelledError:
            outcome = "stopped"
        except Failure as exc:
            self.ending = True
            self.end()
            code = exc.code
            cause = str(exc)
            if cause == CLOSED_STREAM:
                # How the harness ended, when it ended the stream: never only that it did (harness_ended).
                said = await harness_ended(proc, rpc)
                cause = cause[:-1] + (": " + said + "." if said else ".")
            # A login refused while the provider cannot be reached is no lost login (reach.py): the receipt stays, the
            # account stays signed in, and the server retries the turn as it does any harness failure.
            network = await reach.refusal_cut(self.harness, exc, rpc, home)
            if network is not None:
                code, cause = "unreachable", reach.unreachable_text(*network)
            elif exc.revoked:
                try:
                    if not remove_receipt_if_current(home, self.harness, receipt):
                        code = "harness"
                        cause = "The account sign-in changed while this turn was starting. Retry the turn."
                except (OSError, ValueError):
                    code = "other"
                    cause = "The provider refused the login, and nexus could not update its enrollment receipt."
            if code == "harness" and self.harness == "grok" and getattr(exc, "method", None) == "session/prompt":
                code, cause = await self.grok_refused(rpc, exc, code, cause)
            # Out of credits: when they come back, only as the harness said it (docs/driver-protocol.md resets_at):
            # its failure's own time, else the usage it reported on the turn, else one query of its usage read.
            at = None
            if code == "usage-limit":
                at = exc.resets_at or self.resets_at or await self.ask_reset(rpc)
            resets = {"resets_at": at} if at else {}
            error(code, cause, account=self.account, turn=self.number, fix=exc.fix if code == exc.code else None, **resets)
            fatal = code == "no-credential"
            turn_only = exc.turn_only and code == exc.code and not fatal
        except (TimeoutError, OSError) as exc:
            self.end()
            # The server's log keeps the driver's stderr: what went wrong, so a failure is never only "invalid or late".
            print(f"nexus-rpc-driver: {self.harness} turn {self.number}: {type(exc).__name__}: {str(exc)[:300]}",
                  file=sys.stderr, flush=True)
            calling = getattr(rpc, "calling", None) if isinstance(exc, TimeoutError) else None
            error(
                "harness",
                "The harness failed to start or returned an invalid or late RPC response" + (
                    f" (no answer to {calling[0]} within {calling[1]} s)." if calling else "."),
                turn=self.number,
            )
        except Exception as exc:
            # The driver's own code failed (a bug of its own, or an answer of the harness's it could not read): said as
            # what it is, the exception and where, never as the harness failing to start (2026-12-14: "'GrokBatchRunner'
            # object is not callable" was told as an invalid or late RPC response). Still the harness code, so the
            # server recovers the turn, and counts a failure on a build, as it did.
            self.end()
            said = driver_failure(exc)
            print(f"nexus-rpc-driver: {self.harness} turn {self.number}: {said}", file=sys.stderr, flush=True)
            error("harness", said, turn=self.number)
        finally:
            self.ending = True
            self.clear_parent_tools(push=False)
            self.clear_step_settle()
            self._acp_live = False
            if hasattr(self, "subagent_mcp_tools"):
                self.subagent_mcp_tools.clear()
            self.current_meter().finalize_live_tokens()
            if asker:
                # The turn's end, before its done: its open ask is cancelled (RpcAskSecret.tla Close).
                asker.closed()
            # A turn that ends well while sub-agents it started still run, or with results of theirs the AI has not
            # had, keeps the host for them: they go on, and their results wake the AI (Turn.idle, docs/driver-protocol.md
            # "Waking the AI"). So does one the harness failed alone, its process still up (Failure.turn_only: a
            # provider's refusal of the turn): the error ends the turn, never the work the AI started, and the next
            # turn runs on the same host (Stella, 2026-12-18: each cyber_policy refusal reaped ~60 workers). Any other
            # end reaps it. models/RpcWake.tla, TurnEndWith, TurnRefused and Keeps("fixed").
            # The provider can start a result prompt without sending will_wake on its last child.
            grok_wake = self.harness == "grok" and (
                getattr(getattr(self, "agents", None), "wake_count", 0)
                or any(backends.grok_result_started(method, params, self.sid)
                       for method, params in getattr(rpc, "events", ())))
            keep = ((outcome == "ok" or turn_only) and not self.abandoned and self.harness in IDLE
                    and (self.children > 0 or self.results or grok_wake
                         or (self.codex_goal is not None and self.codex_goal.active))
                    and proc is not None and proc.returncode is None)
            # One that ends well with nothing kept, on a harness that parks, parks: the host stays, nothing on it, so
            # the next turn runs in this process (PARKS; models/RpcChildAgents.tla EndWith). agy keeps its prompt open
            # while a sub-agent runs, so none runs at its end: the count goes to zero, and its tracker starts afresh.
            park = (not keep and outcome == "ok" and not self.abandoned and self.harness in PARKS
                    and proc is not None and proc.returncode is None)
            self.parked = park
            if park:
                rpc.events.clear()
                if getattr(self, "agents", None) is not None:
                    if hasattr(self.agents, "park"):
                        self.agents.park()
                    else:
                        self.agents = type(self.agents)(self.sid)
            elif not keep:
                if self.harness == "grok" and getattr(self.args, "grok_batch", None) is not None:
                    # Its children end with the host, each told the real cause (grok_batch.turn_end).
                    from .grok_batch import turn_end
                    await self.args.grok_batch.end(turn_end(outcome, self.abandoned))
                self.host = None
                self.resources = None
                if self.tool_link is not None:
                    self.tool_link.end()    # its connections end with the host: no drop (tool_link)
                if proc is not None:
                    if not self.abandoned:
                        self.args.host_ended = (ENDED_STOPPED if outcome == "stopped" else ENDED_FAILED
                                                if outcome != "ok" else ENDED_IDLE if proc.returncode is None
                                                else ENDED_EXITED)
                    await reap(proc, rpc, stopped=outcome == "stopped" or self.abandoned,
                               interrupt=outcome == "stopped")
                await resources.aclose()
            if not self.abandoned:
                if self.goal_prompt:
                    emit("goal", state="refused", cause="The Codex turn ended before it confirmed the goal command.")
                # The harness process is reaped, and the child agents it ran with it, however the turn ended, or
                # parked with none running. A driver that is exiting (abandoned) needs no zero: the server resets the
                # count when it exits.
                if not keep:
                    self.reaped()
                # Before the done: the server reads the turn's end with the kept host already said, so it never shows
                # the AI stopped while the host runs (models/RpcWake.tla TurnEndWith).
                self.emit_meter()
                self.say_busy(keep)
                self.end()
                if self.harness in STEERS:
                    # The queue is final: what it still holds was never given the AI, and the server keeps it for
                    # the next turn. Nothing of the turn but its done follows.
                    self.settled = True
                    emit("settled", turn=self.number, aborted=outcome == "stopped")
                spent = {"session_cost_usd": self.session_cost} if self.session_cost is not None else {}
                if self.usage:
                    spent["usage"] = dict(self.usage)
                emit("done", turn=self.number, outcome=outcome, **spent)
                # Stopped or not: finished jobs' declarations go now, and while any is held, every SWEEP_EVERY.
                self.kick_job_sweep()
        return fatal


def driver_failure(exc):
    """The cause of a turn the driver's own code failed: the exception's type and message, and the innermost frame of
    the driver's that raised it, by file name and line (never a path; the server's message table reads the words)."""
    where = ""
    tb = exc.__traceback__
    while tb is not None:
        frame = tb.tb_frame
        if Path(frame.f_code.co_filename).parent == Path(__file__).parent:
            where = f" (at {Path(frame.f_code.co_filename).name}:{tb.tb_lineno} in {frame.f_code.co_name})"
        tb = tb.tb_next
    text = " ".join(str(exc).split())
    text = text if len(text) <= 300 else text[:299] + "\u2026"
    return f"The driver failed the turn: {type(exc).__name__}" + (f": {text}" if text else "") + where


# How long a harness is given to exit by itself once its input is closed, in seconds.
QUICK_EXIT = 1
# How long a turn's start may spend asking machines of its return summary's jobs (Turn.reconcile_jobs), in seconds.
RECONCILE_SECONDS = 30

CLOSED_STREAM = "The harness closed its RPC stream."
# The stderr a cause quotes: its last few lines, redacted, at most this many characters.
STDERR_SAID = 240


async def harness_ended(proc, rpc, *, grace=QUICK_EXIT):
    """How a harness that closed its RPC stream ended, in a few words for the turn's cause: its exit status or the
    signal that ended it (given `grace` seconds to exit), the last notification it sent, and its stderr's last lines,
    redacted (redacted: no address and no run that could be a token). Empty when nothing is known."""
    parts = []
    if proc is not None:
        if proc.returncode is None:
            try:
                async with asyncio.timeout(grace):
                    await proc.wait()
            except (TimeoutError, OSError):
                pass
        code = proc.returncode
        if code is None:
            parts.append(f"its process was still running {grace} s later")
        elif code < 0:
            parts.append(f"it was ended by signal {-code}")
        else:
            parts.append(f"it exited with status {code}")
    last = getattr(rpc, "last_method", None)
    if last:
        parts.append(f"its last event was {last}")
    tail = getattr(rpc, "tail", None)
    if tail is not None:
        try:
            await tail.settled()
        except Exception:
            pass
        lines = [line for line in getattr(tail, "lines", ()) if line.strip()][-3:]
        said = " ".join(" | ".join(lines).split())
        # Its end is what matters: cut from the left, at a space, so that no part of a token is left to redact.
        if len(said) > STDERR_SAID:
            said = said[-STDERR_SAID * 2:]
            said = said.split(" ", 1)[1] if " " in said else ""
        said = redacted(said)
        if len(said) > STDERR_SAID:
            cut = said[-(STDERR_SAID - 1):]
            said = "\u2026" + (cut.split(" ", 1)[1] if " " in cut else cut)
        if said:
            parts.append(f'its stderr ends "{said}"')
    return "; ".join(parts)


async def reap(proc, rpc, *, stopped, interrupt=False, grace=QUICK_EXIT):
    """Ends the harness (end_harness), and then its stderr's tail: a process it left holding that pipe keeps nothing of
    the driver's open (reach.Tail)."""
    try:
        await end_harness(proc, rpc, stopped=stopped, interrupt=interrupt, grace=grace)
    finally:
        if rpc is not None and getattr(rpc, "tail", None) is not None:
            rpc.tail.close()


async def end_harness(proc, rpc, *, stopped, interrupt=False, grace=QUICK_EXIT):
    """Ends the harness. A stopped turn ends its tool commands too: the harness's processes are read while it still
    holds them, and every group among them is ended once the harness is, so that a shell command running in a group of
    its own does not outlive the turn (models/TurnStop.tla StopEndsTools). One not stopped that does not exit by itself
    within `grace` is asked to (SIGTERM) before it is killed: a kill leaves no harness its clean end."""
    tree = {}
    if stopped:
        try:
            tree = await asyncio.to_thread(harness_tree, proc.pid)
        except (OSError, ValueError, subprocess.SubprocessError):
            tree = {}
    # Allow the provider to persist a completed or interrupted turn before reaping it.
    try:
        async with asyncio.timeout(grace):
            if interrupt and rpc is not None and rpc.interrupt:
                await rpc.write(rpc.interrupt)
            proc.stdin.close()
            await proc.communicate()
    except (OSError, TimeoutError):
        if not stopped and await asked_to_end(proc):
            end_tree(tree, keep=(os.getpgrp(),))
            return
        try:
            os.killpg(proc.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        # The tools go before the reaping: one holding the harness's output open would keep that from ever reaching
        # its end, and the turn from its done.
        end_tree(tree, keep=(os.getpgrp(),))
        try:
            async with asyncio.timeout(2):
                await proc.communicate()
        except TimeoutError:
            # Something outside the harness's processes still holds its output: the harness is dead, and the turn
            # ends without waiting for that.
            proc._transport.close()
    end_tree(tree, keep=(os.getpgrp(),))


async def asked_to_end(proc):
    """SIGTERM to the harness's group, and whether it then ended within two seconds."""
    try:
        os.killpg(proc.pid, signal.SIGTERM)
    except ProcessLookupError:
        pass
    try:
        async with asyncio.timeout(2):
            await proc.communicate()
        return True
    except (OSError, TimeoutError):
        return False


def extra_dirs_line(write_dirs, read_dirs):
    """One line telling the AI the directories beyond its own that it may write and read (ais.json)."""
    parts = []
    if write_dirs:
        parts.append("write " + ", ".join(write_dirs))
    if read_dirs:
        parts.append("read " + ", ".join(read_dirs))
    return "\nBeyond your assigned project you may " + " and ".join(parts) + "."


def broker_binding(harness, project, ai, cwd, vault, logins=None, admin=False):
    """nexus_github and nexus_ssh's binding (broker_tools.call), or None: Codex, and every harness with project tools.
    Whichever has it reads the fleet for ssh through the conversation's registry binding (the vault), and reaches the
    deploy logins the launcher routed for this AI (--ssh-login; broker_tools.own_logins keeps only the routes that name
    `ai`, the AI this driver serves: a route for any other AI is dropped and logged). admin true keeps the person's
    ssh config for fleet ssh; otherwise the AI's post-quantum key is used (broker_tools.ssh_argv)."""
    if not (harness == "codex" or project):
        return None
    binding = {"ai": ai, "home": cwd, "registry": vault}
    if admin:
        binding["admin"] = True
    if logins:
        from .broker_tools import own_logins
        binding["logins"] = own_logins(logins, ai)
    return binding


def project_enabled(harness, limit, cwd, project_root):
    """Whether this conversation gets the project tools: a harness that has them, limited to its directory, and a
    project root (by default that directory) that is the directory itself."""
    if harness not in PROJECT_HARNESSES or not limit:
        return False
    return Path(cwd).resolve() == Path(project_root or cwd).resolve()


def reject_constant(_):
    raise ValueError("Invalid JSON number.")


def turn_number(msg):
    n = msg.get("turn")
    if type(n) not in (int, float) or not 1 <= n < 2**53 or int(n) != n:
        raise ValueError("Invalid turn number.")
    return int(n)


async def serve(args, reader=None):
    """The driver's loop over the server's lines: stdin's, or `reader`'s (wake_walk.py drives it in one process)."""
    loop = asyncio.get_running_loop()
    transport = None
    if reader is None:
        reader = asyncio.StreamReader(limit=LIMIT + 1)
        transport, _ = await loop.connect_read_pipe(
            lambda: asyncio.StreamReaderProtocol(reader), sys.stdin.buffer
        )
    line = asyncio.create_task(reader.readline())
    # nexus_ask_secret's asks, the driver's own across its turns (secret_tool.Asker, models/RpcAskSecret.tla).
    from .secret_tool import Asker
    args.asker = Asker(emit)
    # The harness's name for its session, said once per change across the process's turns (harness_name.py).
    from .harness_name import HarnessName
    args.names = HarnessName(args.harness, emit)
    active = None
    watch = None        # Turn.idle on a host kept for its sub-agents, with no turn open
    turn = None
    last = 0
    last_steer = 0
    invalid_turn = {}
    try:
        while True:
            await asyncio.wait([line, *(t for t in (active, watch) if t)], return_when=asyncio.FIRST_COMPLETED)
            if active and active.done():
                if active.result():
                    return 1
                active = None
                if turn.host:
                    watch = asyncio.create_task(turn.idle())
            if watch and watch.done():
                prompt = watch.result()
                watch = None
                if prompt:
                    # The harness has work for the AI: the server opens a turn for it (docs/driver-protocol.md,
                    # "Waking the AI"); the host is read again once that turn, or a send that crossed this, runs.
                    # models/RpcWake.tla, Wake and DRead; bound by drivers/rpc/wake_walk.py (RpcWakeTrace.tla).
                    emit("wake", prompt=prompt)
            if not line.done():
                continue
            invalid_turn = {}
            raw = line.result()
            if not raw:
                return 0
            if not raw.endswith(b"\n") or len(raw) - 1 > LIMIT:
                raise ValueError("Invalid protocol line length.")
            msg = json.loads(raw.decode("utf-8"), parse_constant=reject_constant)
            if isinstance(msg, dict):
                try:
                    invalid_turn = {"turn": turn_number(msg)}
                except ValueError:
                    pass
            if not isinstance(msg, dict) or not isinstance(msg.get("kind"), str) or not msg["kind"]:
                raise ValueError("A protocol object must have a kind.")
            json.dumps(msg, ensure_ascii=False).encode()
            kind = msg["kind"]
            goal_command = msg.get("goalCommand", False)
            if (type(goal_command) is not bool or (goal_command and
                (kind not in ("send", "steer") or args.harness != "codex" or msg.get("wake") or
                 not isinstance(msg.get("prompt" if kind == "send" else "text"), str) or
                 goal_request(msg["prompt" if kind == "send" else "text"], "") is None))):
                raise ValueError("Invalid native goal command.")
            if kind == "send":
                n = turn_number(msg)
                if active or n <= last or not isinstance(msg.get("prompt"), str):
                    raise ValueError("Unexpected send or invalid prompt.")
                last = n
                if watch:
                    watch.cancel()
                    await asyncio.gather(watch, return_exceptions=True)
                    watch = None
                if turn and turn.host:
                    turn.renew(msg["prompt"], n, msg.get("wake") is True, peer=msg.get("peer") is True)
                else:
                    turn = Turn(args, msg["prompt"], n)
                    turn.wake = msg.get("wake") is True
                    turn.peer = msg.get("peer") is True
                turn.goal_prompt = goal_command
                active = asyncio.create_task(turn.run())
            elif kind == "stop":
                if turn_number(msg) == last and active:
                    # A stopping turn takes no ask, and its open one is cancelled (RpcAskSecret.tla Close).
                    args.asker.closed()
                    if not getattr(turn, "ending", False):
                        active.cancel()
                elif turn_number(msg) == last and turn and turn.host:
                    # The person's stop with no turn open: the sub-agents that outlived the last turn end.
                    if watch:
                        watch.cancel()
                        await asyncio.gather(watch, return_exceptions=True)
                        watch = None
                    await turn.release()
            elif kind == "steer":
                n, ident, text = turn_number(msg), msg.get("id"), msg.get("text")
                person = msg.get("person", False)
                if (args.harness not in STEERS or type(ident) is not int or ident <= last_steer or n > last
                        or not isinstance(text, str) or type(person) is not bool):
                    raise ValueError("Unexpected steer.")
                last_steer = ident
                # One for a turn already ended or settled crossed its end on the way: ignored, answered by nothing.
                if active and turn and n == turn.number and not turn.settled:
                    if goal_command:
                        turn.goal_steers.add(ident)
                    turn.take_steer(ident, text, person=person)
                    if person:
                        turn.preempt_person_steer()
                    await turn.push_steers()
            elif kind == "follow-up":
                raise ValueError("This driver takes no follow-up.")
            elif kind == "secret":
                # The server's one answer to an ask-secret (RpcAskSecret.tla Answer); a late one resolves nothing.
                args.asker.answer(msg)
            elif kind == "bus-result" and turn:
                pending = turn.mail.get(msg.get("nonce"))
                if pending and not pending.done() and all(isinstance(msg.get(k), str) for k in ("receipt", "error")):
                    pending.set_result(msg)
            elif kind == "settings":
                updates = {k: msg[k] for k in ("model", "effort") if msg.get(k) is not None}
                if not updates or not all(isinstance(v, str) and v for v in updates.values()):
                    raise ValueError("Invalid driver settings.")
                if all(IDENTIFIER.fullmatch(v) for v in updates.values()):
                    vars(args).update(updates)
                else:
                    error("other", "The setting is not a harness identifier.")
            elif kind == "server" and not (
                isinstance(msg.get("features"), list) and all(isinstance(f, str) for f in msg["features"])
            ):
                raise ValueError("Invalid server features.")
            elif kind == "server":
                args.roadmap = msg.get("roadmap")
                if args.roadmap is not None and (not isinstance(args.roadmap, str) or not os.path.isabs(args.roadmap)):
                    raise ValueError("Invalid roadmap helper path")
                for tool, context_key in (("vault", "vaultContext"), ("cairn", "cairnStore"), ("reserve", "reserveContext")):
                    helper, context = msg.get(tool), msg.get(context_key)
                    if helper is None and context is None:
                        setattr(args, tool, None)
                    elif all(isinstance(path, str) and os.path.isabs(path) for path in (helper, context)):
                        setattr(args, tool, (helper, context))
                    else:
                        raise ValueError(f"Invalid {tool} configuration")
                # The AI's own Cairn store (docs/one-home.md): the session's name there and nexus's previous store.
                session, previous = msg.get("cairnSession"), msg.get("cairnPrevious")
                if session is not None or previous is not None:
                    if (args.cairn is None or not isinstance(session, str) or not CAIRN_SESSION.fullmatch(session)
                            or (previous is not None and not (isinstance(previous, str) and os.path.isabs(previous)))):
                        raise ValueError("Invalid cairn session")
                    args.cairn = (*args.cairn, session, *([previous] if previous else []))
                principal = msg.get("toolPrincipal", "")
                if not isinstance(principal, str):
                    raise ValueError("Invalid tool principal")
                args.tool_principal = principal
                config, store = msg.get("fleetConfig"), msg.get("fleetStore")
                if config is None and store is None:
                    args.fleet_config = None
                elif principal and all(isinstance(p, str) and os.path.isabs(p) for p in (config, store)):
                    args.fleet_config = (config, store, principal, args.cwd)
                    if "fleetScope" in msg:
                        if not isinstance(msg["fleetScope"],str):
                            raise ValueError("Invalid fleet job scope")
                        args.fleet_config += (msg["fleetScope"],)
                else:
                    raise ValueError("Invalid fleet config binding")
                if args.reserve and principal:
                    args.reserve += (principal, args.cwd)
                if args.vault and args.cwd:
                    args.vault += (args.cwd,)  # where nexus_secrets exec runs a command (tools/secrets/store_exec.go)
                sprint, services = msg.get("sprint"), msg.get("sprintServices")
                if sprint is None and services is None:
                    args.sprint = None
                elif principal and all(isinstance(p, str) and os.path.isabs(p) for p in (sprint, services)):
                    # nexus-sprint's context: [--admin] <AI> <services.json> [<the AI's directory>] (tools/sprint).
                    args.sprint = (sprint, *(["--admin"] if args.no_sandbox else []), principal, services,
                                   *([os.path.abspath(args.cwd)] if args.cwd else []))
                else:
                    raise ValueError("Invalid sprint binding")
                for name in ("toolkit", "sandbox", "nova"):
                    path = msg.get(name)
                    if path is not None and (not isinstance(path, str) or not os.path.isabs(path)):
                        raise ValueError(f"Invalid {name} helper")
                    setattr(args, name, path)
                args.native_bus = "native-bus" in msg["features"]
                args.asker.features(msg["features"])
                args.bus_status = "bus-status" in msg["features"]
                args.ledger_ask = "ledger" in msg["features"]
                args.repeat_wakes = "repeat-wakes" in msg["features"]   # nexus_bus_send's every (docs/notes.md)
                # The house (docs/house.md): the build's source folder, read by this driver, and the house kind.
                from .house_tool import server_source
                args.source = server_source(msg)
                args.house = "house" in msg["features"]
                args.ui = "ui" in msg["features"]          # nexus_ui (docs/ui-configuration.md)
                args.version = "version" in msg["features"]
                args.discord = "discord" in msg["features"]
                args.mox_mail = "mail" in msg["features"]
                args.bsky = "bsky" in msg["features"]
            line = asyncio.create_task(reader.readline())
    except (ValueError, RecursionError):
        error("protocol", "The server sent an invalid driver message.", **invalid_turn)
        return 1
    finally:
        line.cancel()
        if active and not active.done():
            turn.abandoned = True
            if not getattr(turn, "ending", False):
                active.cancel()     # one wrapping up is let finish: its harness is reaped and its resources closed
            await asyncio.gather(active, return_exceptions=True)
        if watch:
            watch.cancel()
            await asyncio.gather(watch, return_exceptions=True)
        if turn and turn.host:
            turn.abandoned = True
            await turn.release()
        if transport is not None:
            transport.close()


def ai_name(turn):
    """The AI a brokered call is logged as (nexus broker: ai=...): its bus name, else the server's tool principal,
    which an AI on the native bus (Grok, Muse) has without a --bus-sender; logged "-" on Studio, 2026-11-29."""
    return (getattr(turn, "bus_sender", None) or "").split("@")[0] or getattr(turn, "tool_principal", None) or ""


class CheckFailure(Exception):
    """One failed step of a check: the step, a plain cause, the fix, and the error's extra fields."""

    def __init__(self, check, cause, fix, **fields):
        super().__init__(cause)
        self.check = check
        self.fix = fix
        self.fields = fields


def os_fields(exc, path):
    """The path an OSError was about and its errno's symbolic name, as a check reports them."""
    fields = {"path": str(path)}
    if exc.errno in errno.errorcode:
        fields["errno"] = errno.errorcode[exc.errno]
    return fields


def check_cwd(cwd):
    """The working directory exists and can be listed, as the harness will need."""
    try:
        os.listdir(cwd)
    except OSError as exc:
        reason = exc.strerror or str(exc)
        if sys.platform == "darwin" and exc.errno == errno.EPERM:
            cause = f"macOS privacy refused listing the working directory {cwd} ({reason})."
            fix = "Allow nexus-server to read this folder in macOS privacy settings."
        elif exc.errno == errno.ENOENT:
            cause = f"The working directory {cwd} does not exist."
            fix = "Create the directory, or correct the instance's dir in ais.json."
        else:
            cause = f"The working directory {cwd} cannot be listed ({reason})."
            fix = "Let the server's user list the directory, or correct the instance's dir in ais.json."
        raise CheckFailure("cwd", cause, fix, **os_fields(exc, cwd)) from exc


def check_sandbox(args, provider, supports_limit, platform=None, env=None):
    """A harness whose conversations run only inside its wall cannot run on this machine without it: said before the
    account's login is looked at, so an AI is never sent to a sign-in that cannot help it (captain, 2026-12-04: Grok's
    check said only "needs a provider sign-in", and its sign-in then ended without a word). Its wall is the macOS
    sandbox, or on Linux (WSL2 on Windows too) for Grok and Antigravity this build's nexus-sandbox, whose own check says
    whether this kernel can hold it."""
    if not getattr(provider, "NEEDS_SANDBOX", False) or args.no_sandbox:
        return
    platform = platform or sys.platform
    name = NAMES[args.harness]
    walled_on_linux = getattr(provider, "LINUX_WALL", False)
    if not (walled_on_linux and platform.startswith("linux")):
        if platform == "darwin" and os.path.isfile("/usr/bin/sandbox-exec"):
            return
        if walled_on_linux:
            cause = (f"{name} conversations run only inside the macOS sandbox or, on Linux, nexus-sandbox, and this "
                     "machine has neither.")
            fix = "Run this AI's nexus-server on a Mac, or on Linux (on Windows, inside WSL2)."
        else:
            cause = (f"{name} conversations run only inside the macOS sandbox, and this machine has no "
                     "/usr/bin/sandbox-exec.")
            fix = f"Run this AI on a Mac, where the sandbox {name} needs is available."
        raise CheckFailure("harness", cause, fix, path="/usr/bin/sandbox-exec", errno="ENOENT")
    wall = linux_wall(env)
    variable = (os.environ if env is None else env).get("NEXUS_SANDBOX_BIN", "")
    if wall is None:
        where = str(Path(variable).parent / "nexus-sandbox") if os.path.isabs(variable) else "nexus-sandbox"
        raise CheckFailure(
            "harness", f"{name} conversations on Linux run only inside nexus-sandbox, and this server's build has none "
            f"at {where}.", "Install a complete nexus-server build (nexus-sandbox is staged beside nexus-server).",
            path=where, errno="ENOENT")
    try:
        run = subprocess.run([str(wall), "check"], stdin=subprocess.DEVNULL, capture_output=True, text=True,
                             timeout=CHECK_DEADLINE, start_new_session=True)
    except subprocess.TimeoutExpired:
        raise CheckFailure("harness", f"nexus-sandbox did not say within {CHECK_DEADLINE:g} seconds whether this "
                           f"machine can hold {name}'s wall.", "Run nexus-sandbox check on this machine.",
                           path=str(wall), errno="ETIMEDOUT") from None
    except OSError as exc:
        raise CheckFailure("harness", f"nexus-sandbox {wall} could not be started ({exc.strerror or exc}).",
                           "Install a complete nexus-server build.", **os_fields(exc, str(wall))) from exc
    if run.returncode:
        said = (run.stdout.strip() or run.stderr.strip() or f"exit status {run.returncode}").splitlines()[0]
        raise CheckFailure(
            "harness", f"{name} conversations on Linux run only inside nexus-sandbox, and this machine cannot hold "
            f"its wall: {said}.", "nexus-sandbox needs Landlock ABI 6 or newer (Linux 6.12; on WSL2, wsl --update "
            "brings a kernel that has it), with Landlock among the kernel's security modules.",
            path=str(wall), status=run.returncode)


def check_harness(args, provider, supports_limit):
    """The harness program starts and answers --version, offline and with no model, within CHECK_DEADLINE."""
    binary = args.binary
    name = NAMES[args.harness]
    fix = f"Install a working {name} at {binary}, or correct --binary in this AI's line in the server's drivers file."
    try:
        proc = subprocess.Popen(
            [binary, "--version"], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
            env=process_env(args.harness, args.account_home), cwd=args.account_home, start_new_session=True)
    except OSError as exc:
        raise CheckFailure("harness", f"The {name} program {binary} could not be started "
                           f"({exc.strerror or exc}).", fix, **os_fields(exc, binary)) from exc
    with proc:
        try:
            output, _ = proc.communicate(timeout=CHECK_DEADLINE)
        except subprocess.TimeoutExpired:
            try:
                os.killpg(proc.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            proc.wait()
            raise CheckFailure("harness", f"The {name} program {binary} did not answer --version within "
                               f"{CHECK_DEADLINE:g} seconds.", fix, path=binary, errno="ETIMEDOUT") from None
    if proc.returncode < 0:
        raise CheckFailure("harness", f"The {name} program {binary} was ended by signal {-proc.returncode} when "
                           "asked for its version.", fix, path=binary, signal=-proc.returncode)
    if proc.returncode:
        raise CheckFailure("harness", f"The {name} program {binary} exited with status {proc.returncode} when "
                           "asked for its version.", fix, path=binary, status=proc.returncode)
    if args.harness == "grok" and not provider.audited(output):
        raise CheckFailure("harness", f"The Grok program {binary} is not the release verified for isolated "
                           "conversations.", "Install the verified Grok release (" +
                           provider.AUDITED_VERSION.decode() + "), or correct --binary in this AI's line in the "
                           "server's drivers file.", path=binary)


def check_commit(args, provider):
    """The AI can commit in its own checkout: a lock file made and removed in its .git from inside its own sandbox,
    for a harness that says how (Codex: COMMIT_PROBE under `codex sandbox`). Nothing for a directory with no .git."""
    probe = getattr(provider, "commit_probe_command", None)
    if probe is None or args.no_sandbox:   # the admin runs with no sandbox: nothing keeps it out of its .git
        return
    command = probe(args.binary, args.account_home, args.cwd, keep_out=args.keep_out, limited=bool(args.limit),
                    write_dirs=args.write_dir, read_dirs=args.read_dir)
    if command is None:
        return
    name = NAMES[args.harness]
    fix = ("Install the drivers of this nexus-server's build, whose sandbox profile lets an AI write its checkout's "
           ".git (~/.nexus/server/current/drivers).")
    git = str(Path(args.cwd) / ".git")
    try:
        run = subprocess.run(command, stdin=subprocess.DEVNULL, capture_output=True, text=True, cwd=args.cwd,
                             env=process_env(args.harness, args.account_home), timeout=CHECK_DEADLINE,
                             start_new_session=True)
    except subprocess.TimeoutExpired:
        raise CheckFailure("commit", f"{name}'s sandbox did not answer within {CHECK_DEADLINE:g} seconds when asked to "
                           f"write {git}.", fix, path=git, errno="ETIMEDOUT") from None
    except OSError as exc:
        raise CheckFailure("harness", f"The {name} program {args.binary} could not be started "
                           f"({exc.strerror or exc}).", fix, **os_fields(exc, args.binary)) from exc
    if run.returncode == 2 and "unrecognized subcommand" in run.stderr:
        return      # a harness without the sandbox command: its start says what it can do
    if run.returncode:
        raise CheckFailure("commit", f"{name}'s sandbox does not let this AI write {git}, so it cannot commit in its "
                           "own checkout.", fix, path=git, errno="EPERM")


def check_tools():
    """Every tool this driver lists has a schema every harness takes (nexus_rpc.tool_check): one a harness refuses ends
    every session before its first turn (Emma, 2026-12-01)."""
    from . import tool_check
    found = tool_check.problems(tool_check.every_tool())
    if found:
        raise CheckFailure("tools", "This driver lists a tool its harness refuses, so no session can start: " +
                           "; ".join(found) + ".",
                           "Install a build whose drivers pass this check (nexus-server install rolls back to the "
                           "build before when its drivers fail it), or fix the tool's schema.")


def check_session(args, provider):
    """For a harness that can start a session without a model turn (Muse: session/start), the session a turn's start
    makes, started and left: the account's login, the workspace and the harness's own settings are then all accepted,
    or its refusal is named in its own words. No prompt is sent."""
    start = getattr(provider, "session_probe", None)
    if start is None:
        return
    name = NAMES[args.harness]
    home = args.account_home
    fix = (f"Read {name}'s reason above; when it names its sign-in, sign the account in again from the AI's tab, "
           "else install the drivers of this nexus-server's build (~/.nexus/server/current/drivers).")

    async def probe():
        command = provider.chat_command(args.binary, home, args.cwd)
        started = time.time()
        tail, stderr = await reach.Tail.open()
        try:
            env = process_env(args.harness, home)
            proc = await asyncio.create_subprocess_exec(
                *walled(command, env), env=env, cwd=str(home / "room"), stdin=-1, stdout=-1,
                stderr=stderr, start_new_session=True, umask=0o077, limit=4 * LIMIT)
        except BaseException:
            tail.close()
            raise
        finally:
            os.close(stderr)
        rpc = Rpc(proc, harness=args.harness)
        rpc.tail, rpc.started = tail, started
        try:
            await start(rpc, home)
        except Failure as exc:
            # A login refused while the provider cannot be reached is no lost login (reach.py): the check says so.
            network = await reach.refusal_cut(args.harness, exc, rpc, home)
            if network is None:
                raise
            raise Failure(reach.unreachable_text(*network), "unreachable") from None
        finally:
            try:
                os.killpg(proc.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            await proc.wait()
            tail.close()

    try:
        asyncio.run(asyncio.wait_for(probe(), 2 * CHECK_DEADLINE))
    except Failure as exc:
        if exc.code in {"no-credential", "unreachable"}:
            raise
        raise CheckFailure("session", f"{name} refused to start a session: {exc}", fix) from None
    except (TimeoutError, asyncio.TimeoutError):
        raise CheckFailure("session", f"{name} did not start a session within {2 * CHECK_DEADLINE:g} seconds.", fix,
                           errno="ETIMEDOUT") from None
    except (OSError, ValueError, KeyError, TypeError) as exc:
        raise CheckFailure("session", f"{name} could not start a session ({exc}).", fix) from None


def refuse_arguments(message):
    raise ValueError(message)


def main():
    # nexus_github and nexus_ssh make each call's folder under the server login's own 0700 folder, never in a place an
    # AI writes (broker_tools.workdir; a cold review of the deploy logins, 2026-12-16).
    from . import broker_tools
    broker_tools.use_private_root()
    harness = sys.argv[1] if len(sys.argv) > 1 and sys.argv[1] in BACKENDS else "unknown"
    provider = importlib.import_module(f".{harness}_account", __package__) if harness in BACKENDS else None
    supports_limit = getattr(provider, "SUPPORTS_LIMIT", False)
    features = ["native-bus", "limit", "check"] if supports_limit else ["native-bus", "check"]
    if harness in STEERS:
        features += ["steer", "settled"]
    emit("hello", protocol=1, harness=harness, features=features)
    # Known before the arguments parse, so that a check's refusal of its own arguments says it is a check's.
    checking = "--check" in sys.argv[1:]
    parser = argparse.ArgumentParser(exit_on_error=False, allow_abbrev=False)
    if checking:
        parser.error = refuse_arguments
    parser.add_argument("harness", choices=BACKENDS)
    parser.add_argument("--binary", required=True)
    parser.add_argument("--account", required=True)
    parser.add_argument("--cwd", required=True)
    parser.add_argument("--project-root", help="The project root of a limited workspace (default: the workspace itself); the project tools need it to be the workspace")
    parser.add_argument("--limit", choices=["cwd"])
    parser.add_argument("--write-dir", action="append", default=[])
    parser.add_argument("--read-dir", action="append", default=[])
    parser.add_argument("--keep-out", action="append", default=[])
    # ais.json's "memory": false (docs/one-home.md, "No memory", src/server/home.h addMemory): no memory at all, and
    # the harness's own off too.
    parser.add_argument("--no-memory", action="store_true")
    # ais.json's "max_subagents" (src/server/home.h addMaxSubagents): how many sub-agents the AI runs at once, handed
    # to the harness by its own setting (subagent_limit); 1024 from a server that gives none.
    from .subagent_limit import DEFAULT as SUBAGENTS_DEFAULT, parse as parse_subagents
    parser.add_argument("--account-capacity", type=int, help="Shared native Codex thread budget for the bound account")
    parser.add_argument("--max-subagents", type=parse_subagents, default=SUBAGENTS_DEFAULT)
    # ais.json's "admin": no sandbox at all (docs/accounts.md "admin"); never with a limit or a grant.
    parser.add_argument("--no-sandbox", action="store_true")
    parser.add_argument("--bus-sender")
    parser.add_argument("--git-alias", help="The AI's own GitHub ssh alias; the person's github.com login without it")
    parser.add_argument("--git-host", action="append", default=[],
                        help="A route to a second git host of the server's closed list, as the launcher read it: a "
                        "JSON object of host, user, port, host_key, alias and repository (the AI's home) or "
                        "repositories (an extra route's list); given once per route")
    parser.add_argument("--ssh-login", action="append", default=[],
                        help="A deploy login the AI reaches with nexus_ssh action login, as the launcher read it from "
                        "the server profile's ssh_logins: a JSON object of ai, alias, host, host_key, name, port and "
                        "user; given once per route, never by anything but the launcher")
    # The AI's own memory directory (src/server/home.h addMemoryDir; memory.py): its shell writes it.
    parser.add_argument("--memory-dir")
    parser.add_argument("--resume")
    parser.add_argument("--model")
    parser.add_argument("--effort")
    parser.add_argument("--check", action="store_true",
                        help="Check that the driver can start, reaching no model, and exit (no session)")
    parser.add_argument("--check-provider", action="store_true",
                        help="With --check: go as far as the provider where the harness can (Muse: start a session)")
    context = parser.add_mutually_exclusive_group(required=True)
    context.add_argument("--startup-context-fd", type=int)
    context.add_argument("--primary-context-fd", type=int)
    # The server profile's work routes for this AI (nexus_policy, work-routes.json): the driver's own, never the harness's.
    work_routes = os.environ.pop("NEXUS_WORK_ROUTES", None)
    args = None
    # The step of a check that is running, which a check's error names (docs/driver-protocol.md).
    step = "arguments"
    try:
        args = parser.parse_args()
        args.provider = provider
        args.work_routes = work_routes if args.harness == "antigravity" else None
        if args.no_sandbox and (args.limit or args.keep_out or args.write_dir or args.read_dir or args.ssh_login):
            raise Failure("--no-sandbox conflicts with workspace restrictions.", "other")
        step = "limit"
        if args.limit and not supports_limit:
            raise Failure("This harness cannot enforce the requested workspace limit.", "other")
        step = "arguments"
        # ais.json's writable_dirs and readable_dirs, for every harness: Codex's own sandbox profile takes them, and
        # every other harness's AI works through the project shell, whose wall grants them (project_tools.extra_dirs).
        for extra in [*args.write_dir, *args.read_dir]:
            if not Path(extra).is_absolute() or Path(extra).resolve() == Path("/"):
                raise ValueError("Invalid extra directory.")
        if args.git_alias:
            from .git_grant import parse_alias
            parse_alias(args.git_alias)
        if args.git_host:
            from .git_grant import parse_routes
            parse_routes(args.git_host)
        if args.ssh_login:
            # Read whole at the start, as the git routes are: one that does not read stops the driver with the cause.
            from .broker_tools import parse_logins
            parse_logins(args.ssh_login)
        if args.keep_out and not args.limit:
            raise ValueError("Additional kept-out directories require a workspace limit.")
        if args.memory_dir and args.no_memory:
            raise Refused("The AI's memory directory and --no-memory were both given: the server gives one or the other.",
                          CHECK_FIXES["arguments"], args.memory_dir)
        for excluded in args.keep_out:
            if not Path(excluded).is_absolute() or Path(excluded).resolve() == Path("/"):
                raise ValueError("Invalid kept-out directory.")
        if not Path(args.binary).is_absolute() or not Path(args.cwd).is_absolute():
            raise ValueError("Supply absolute harness and workspace paths.")
        # Inside the wall (every AI but the admin), the AI's own directory is granted by its name at every start, so it
        # is the directory itself (wall_dirs.root_refusal): a link at its name or in its path, something that is no
        # directory, or another user's directory refuses the start here, before any harness, and is never resolved and
        # granted as what it names. A harness that writes its own sandbox profile (Codex) gives nexus no rule that
        # keeps the directory at its name while the AI runs, so this check at each start is the guard.
        if not args.no_sandbox and os.path.lexists(args.cwd):
            from . import wall_dirs
            refused = wall_dirs.root_refusal(args.cwd)
            if refused:
                raise Refused(f"The AI's directory {args.cwd} {refused}: {wall_dirs.ROOT_RULE}.", "Put the directory "
                              "itself at that name, or name the real directory as its \"dir\" in ais.json "
                              "(docs/accounts.md), and start it again.", args.cwd)
        if any(v is not None and not IDENTIFIER.fullmatch(v) for v in (args.model, args.effort)):
            raise ValueError("Invalid driver settings.")
        if args.resume and not SESSION_ID.fullmatch(args.resume):
            raise ValueError("Invalid resume ID.")
        if args.memory_dir and not args.no_sandbox:
            # The AI's own memory, written by its shell (project_tools.with_memory, Codex's profile); a check makes
            # nothing. The admin has no wall, so nothing is granted. A directory that cannot be used refuses the start,
            # naming it and the fix, as the Claude driver does (drivers/claude/src/memory.ts).
            from .memory import MemoryRefused, open_memory_dir
            try:
                args.memory_dir = open_memory_dir(args.memory_dir, make=not args.check, keep_out=args.keep_out)
            except MemoryRefused as refused:
                # Named at the definition step in a check, with its own fix, as the Claude driver's check names it.
                raise Refused(refused.cause[0].upper() + refused.cause[1:] + ".", refused.fix, args.memory_dir) from None
        else:
            args.memory_dir = None
        step = "definition"
        fd = args.primary_context_fd if args.primary_context_fd is not None else args.startup_context_fd
        if fd < 3:
            raise ValueError("Startup context must use a private file descriptor.")
        with os.fdopen(fd, "rb") as f:
            data = f.read(262145)
        if not data or len(data) > 262144:
            raise ValueError("Invalid AI context.")
        args.instructions = data.decode()
        if args.bus_sender:
            step = "arguments"
            from .bus_tool import validate
            validate(args.bus_sender)
            args.instructions += BUS_SENDER_LINE
        step = "definition"
        if args.primary_context_fd is None:
            setup_guide = Path(__file__).with_name("ai-setup.txt").read_text(encoding="utf-8").strip()
            args.instructions += "\n\n" + setup_guide
        # The file-access rule (owner, 2026-11-30: "find / is explicitly forbidden"), for every session, the primary
        # one too; project_shell refuses such a command as well (roots.py).
        args.instructions += "\n\n" + Path(__file__).with_name("file-access-rule.txt").read_text(encoding="utf-8").strip()
        step = "harness"
        check_sandbox(args, provider, supports_limit)
        step = "account"
        try:
            args.account_home = home_for(args.harness, args.account)
            ready = enrolled(args.account_home, args.harness)
        except FileNotFoundError:
            ready = None
        if not ready:
            raise Failure("The named account needs a provider sign-in.", "no-credential")
        if args.check:
            # Nothing past here binds, writes, reads standard input or reaches a model or a network service, but the
            # session step with --check-provider.
            check_cwd(args.cwd)
            check_harness(args, provider, supports_limit)
            check_commit(args, provider)
            check_tools()
            # The provider only when the server asks: once per event that could change the answer, never on its
            # recheck's clock (src/server/ai_readiness.h; the owner, 2026-11-30).
            if args.check_provider:
                check_session(args, provider)
            emit("ready")
            return 0
        if args.account_capacity is not None:
            from .codex_capacity import registered_root
            if args.harness != "codex" or not 2 <= args.account_capacity <= 1024:
                raise ValueError("account capacity requires Codex and a value from 2 to 1024")
            with registered_root(args.account_home.parents[2] / "account-capacity" / args.account):
                return asyncio.run(serve(args))
        return asyncio.run(serve(args))
    except CheckFailure as exc:
        error("other", str(exc), fix=exc.fix, check=exc.check, **exc.fields)
    except Refused as exc:
        # The memory or a read directory: its cause names it, and the server's message table knows it by that.
        error("other", str(exc), fix=exc.fix, **({"check": "definition", "path": str(exc.path)} if checking else {}))
    except Failure as exc:
        if not checking:
            error(exc.code, str(exc), account=args.account)
        elif exc.code == "no-credential":
            emit("error", code=exc.code, cause=str(exc), fix=sign_in_fix(args.account), check=step,
                 account=args.account)
        elif exc.code == "unreachable":
            # The provider's step, not the account's: the login is not in question (reach.py).
            error(exc.code, str(exc), check="session", account=args.account)
        else:
            error(exc.code, str(exc), fix=CHECK_FIXES[step], check=step)
    except (ValueError, OSError, argparse.ArgumentError, SystemExit) as exc:
        if not checking:
            error("other", "Invalid startup arguments, account directory, scope or AI instructions.")
        else:
            fields = {}
            if isinstance(exc, OSError):
                fields = os_fields(exc, exc.filename) if exc.filename and os.path.isabs(exc.filename) else {}
                if exc.errno in errno.errorcode:
                    fields["errno"] = errno.errorcode[exc.errno]
            what = {"arguments": "The driver's arguments are invalid",
                    "definition": "The AI's instructions from the launcher are invalid",
                    "account": "The account's directory cannot be used"}[step]
            detail = " ".join(str(exc).split()) if isinstance(exc, (ValueError, OSError, argparse.ArgumentError)) else ""
            # Read by the health check alone (a --check run), never a session's: so not in the server's message table.
            emit("error", code="other", cause=f"{what}: {detail}" if detail else what + ".", fix=CHECK_FIXES[step],
                 check=step, **fields)
    return 1


if __name__ == "__main__":
    sys.exit(main())
