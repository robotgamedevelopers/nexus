"""Drives the real rpc driver's count of child agents (nexus_rpc.driver: serve, Turn.run, Turn.idle, Turn.release,
Turn.child_agents, Turn.reaped, Turn.say_busy; nexus_rpc.backends: codex, acp, muse and their trackers CodexAgents,
GrokAgents, MuseAgents, AntigravityAgents) with a seeded random walk, and writes its trace as a TLA+ module
(RpcChildAgentsTraceData.tla) for models/RpcChildAgentsTrace.tla, under which TLC checks that the trace is a behaviour
of models/RpcChildAgents.tla.

    python3 child_agents_walk.py <seed> <steps> <out.tla> [--faulty-<fault>]

Each seed walks one harness, by the seed (1: Codex, 2: Grok, 3: Muse, 4: Antigravity, and so on round). The walk plays
that harness in this process, speaking its protocol as recorded (fixtures/*-subagent-*.json): its handshake, sub-agents
started (a spawn, or more work for one whose work ended) and ended, each in the forms its tracker reads (Codex's
subAgentActivity, collabAgentToolCall and agent-thread turns; Grok's subagent_spawned and subagent_finished; Muse's
subagent items and their controlStatus, or a sub-agent tool call naming one answered target_missing; Antigravity's completed invoke_subagent, whose end it never reports), an end
the harness never reports, the parent's turn completing or failing, the harness closing, and a parked host
(Antigravity, driver.PARKS) doing work of its own. It plays the server too,
by nexus-server's rules (a send with no turn open and the driver's lines read; a stop of the open turn, or of a host
kept with none open; the driver's lines read one at a time; the driver started again after it exits), passes the idle
grace on the event loop's clock, and crashes the driver by closing its stdin (serve's end, as when the server ends
it). Each record is one step of RpcChildAgents.tla and the state after it: the driver's turn and host, the agents with
work, the driver's count and busy line, the agent notifications not yet read, its lines not yet read, and the server's
turn, count and busy. A step of the driver's own (a read, a turn's end, a release) is a record of its own, written as
it happens; a wake line is RpcWake.tla's and is left out of the lines.

It is a pure function of its arguments: its random numbers come from the seed, its clock is the event loop's, which
only the walk moves (to pass Turn.idle's grace), and nothing leaves the process: no harness, no socket, no network.

--faulty-zero-on-success walks the driver before RpcChildAgents.tla, which wrote zero only when the parent's turn
completed (ZeroOnSuccessSpec); --faulty-blind the driver that never saw an agent's start (BlindSpec);
--faulty-park-reap the driver before parking, which reaped Antigravity's host at every turn's end (ParkReapSpec; walk
it with seed 4). TLC must reject each one's trace with TraceMatches violated: the binding can fail. --faulty-no-note
walks the driver before backends.reload_note (NoNoteSpec; seed 4): a new Antigravity host after a stop, a failure or
its own work says nothing of agy's restart notice, and TLC rejects its trace at that send (a deadlock).
--faulty-stall-counted walks the driver before child_stall_ms (seed 4): a sub-agent its timer finds with no step stays
a live pip, and TLC rejects its trace with TraceMatches violated.

Muse's walk (seed 3, and every fourth after) also plays the AI's spawn calls (RpcChildAgents.tla CallStart, StartAs,
CallEnd): a subagent_spawn tool call starts with one of two task names, the item of the child it makes starts under
main/<task name>/ (accepted or running; while the call is open, or after its answer), and the call completes or
fails. The failed call's messages are constructed: no failing spawn was ever recorded. A call that fails stalls the
one waiting item of its window unless it is tied (MuseAgents._spawned); the stall timer passing marks every child
still waiting (MuseAgents.check_stalls); and an item reported again as it was brings no stalled child back. The
driver's waiting, spawns, tied and named are read off the real tracker into each record.
--faulty-untied walks the driver that tied no spawn calls, and --faulty-revive the one that brought a stalled child
back at any report of its item (both on Muse's seed); TLC rejects each trace with TraceMatches violated.
"""

import argparse
import asyncio
import contextlib
import json
import logging
import random
import sys
import tempfile
from pathlib import Path
from unittest.mock import patch

from nexus_rpc import backends, codex_account, driver
from wake_walk import Clock, Proc

HARNESSES = ("codex", "grok", "muse", "antigravity")
AGENTS = [f"a{i}" for i in range(1, 201)]
CALLS = [f"c{i}" for i in range(1, 201)]    # Muse's spawn calls (RpcChildAgents.tla Calls); no other harness has any
TASKS = ("t", "u")                          # their task names (Tasks)
MAX_CALLS = 3                               # open at once
MAX_TURN = 1000     # RpcChildAgents.tla MaxTurn and MaxWork: bounds the walk never reaches
MAX_WORK = 1000
MAX_RUNNING = 3
SID = "provider-session"
FAULTS = ("zero-on-success", "blind", "park-reap", "no-note", "ignore-kill", "stall-counted", "untied", "revive")
NOTE = "there was no restart"     # backends.reload_note's words: the prompt the harness is given carries the note
PARKS = frozenset(driver.PARKS)     # the harnesses that park, whatever a fault makes the driver do
TRACKERS = (backends.CodexAgents, backends.GrokAgents, backends.MuseAgents, backends.AntigravityAgents)
KEY_PREFIX = {"codex": "thread-", "grok": "", "muse": "item-", "antigravity": "call-"}
# The notifications a tracker's read of is a step of the model (`_walk`, and the kinds of the walk's ledger hq).
READ = ("start", "wait", "end", "step", "call", "callok", "callfail")


class Provider:
    PROFILE = "nexus-chat"

    @staticmethod
    def chat_command(binary, home, cwd, **options):
        return [binary]

    @staticmethod
    async def subscription_tier(rpc, report_usage=None):
        return "pro"


class Harness:
    """The harness's process, in this process: answers the driver's calls, and writes what the walk tells it to. Each
    agent notification carries `_walk`, its kind, which no tracker reads: the walk's ledger of what was read."""

    def __init__(self, name, rng, noted=lambda: None):
        self.name = name
        self.rng = rng
        self.noted = noted      # told when a prompt carries the driver's note (backends.reload_note)
        self.alive = True
        self.proc = Proc(self)
        self.tid = None
        self.turns = 0
        self.seq = 0
        self.prompt_id = None   # ACP: the session/prompt held open until the turn ends

    def send(self, obj):
        if self.alive:
            self.proc.stdout.feed_data((json.dumps(obj) + "\n").encode())

    def event(self, method, **params):
        self.send({"method": method, "params": params})

    def request(self, msg):
        if "id" not in msg or "method" not in msg or msg["id"] == -1:
            return      # a notification (initialized, session/cancel) or an interrupt
        m, p = msg["method"], msg.get("params") or {}
        if m in ("session/prompt", "turn/start") and NOTE in json.dumps(p):
            self.noted()
        result = self.answer(m, p, msg["id"])
        if result is False:
            return      # held
        if result is None:
            self.send({"id": msg["id"], "error": {"code": -32601, "message": "not here"}})
        else:
            self.send({"id": msg["id"], "result": result})

    def answer(self, m, p, ident):
        h = self.name
        if h == "codex":
            if m == "initialize":
                return {}
            if m == "account/read":
                return {"account": {"type": "chatgpt", "email": "walk@example.invalid", "planType": "plus"}}
            if m in ("thread/start", "thread/resume"):
                return {"approvalPolicy": "never", "activePermissionProfile": {"id": Provider.PROFILE},
                        "cwd": p.get("cwd"), "runtimeWorkspaceRoots": p.get("runtimeWorkspaceRoots"),
                        "thread": {"id": SID}}
            if m == "turn/start":
                self.turns += 1
                self.tid = f"t{self.turns}"
                return {"turn": {"id": self.tid}}
            return None
        if h == "muse":
            if m in ("initialize", "view/subscribe", "session/setApprovalMode", "turn/steer"):
                return {}
            if m in ("session/start", "session/resume"):
                return {"session": {"sessionId": SID, "approvalMode": {"mode": backends.MUSE_APPROVAL}},
                        "viewCursor": 0}
            if m == "turn/start":
                self.turns += 1
                self.tid = f"t{self.turns}"
                return {"turnId": self.tid}
            return None
        # ACP: Grok and Antigravity.
        if m == "initialize":
            if h == "grok":
                return {"agentCapabilities": {"promptCapabilities": {"embeddedContext": True}},
                        "authMethods": [{"id": "cached_token"}]}
            return {"agentCapabilities": {"_meta": {"antigravity": {"systemPrompt": {"append": True}}}},
                    "authMethods": []}
        if m == "authenticate":
            return {}
        if m in ("session/new", "session/load"):
            return {"sessionId": SID, "configOptions": [],
                    "_meta": {"antigravity": {"tier": {"name": "Google AI Pro", "id": "g1-pro-tier"}}}}
        if m == "_x.ai/billing":
            return {"subscription_tier": "SuperGrok"}
        if m == "session/prompt":
            self.prompt_id = ident
            return False
        return None

    # ---- What the walk makes the harness do ----

    def start(self, a, again, waiting=False, path=None):
        """Agent a starts (again: it ran on this host before, and is given more work). Muse: its item reads accepted
        (waiting) or running, and path is its agentPath when a spawn call of the AI's made it."""
        h, tag = self.name, {"_walk": "start"}
        if h == "codex":
            form = self.rng.choice(("interacted", "collab", "thread") if again else ("started", "collab"))
            if form == "thread":
                self.event("turn/started", threadId=f"thread-{a}", turn={"id": f"turn-{a}"}, **tag)
            elif form == "collab":
                self.event("item/completed", threadId=SID, turnId=self.tid, item={
                    "type": "collabAgentToolCall", "tool": "spawnAgent", "id": f"call-{a}", "status": "completed",
                    "agentsStates": {f"thread-{a}": {"status": "running"}}}, **tag)
            else:
                self.event("item/completed", threadId=SID, turnId=self.tid, item={
                    "type": "subAgentActivity", "kind": form, "agentThreadId": f"thread-{a}",
                    "agentPath": f"/root/{a}"}, **tag)
        elif h == "grok":
            self.event("_x.ai/session_notification", sessionId=SID,
                       update={"sessionUpdate": "subagent_spawned", "subagent_id": a}, **tag)
        elif h == "muse":
            # A spawn's item starts accepted (fixtures/muse-1.4.25-subagent-wait.json) or, read later, running; one
            # left accepted with no change is a spawn Muse admitted and never started. More work for one that ran, or
            # its item sent again, is an item/updated.
            item = {"kind": "subagent", "itemId": f"item-{a}", "subagentId": f"subagent-{a}", "status": "inProgress",
                    "controlStatus": "accepted" if waiting else "running"}
            if path:
                item["agentPath"] = path
            self.event("item/updated" if again else "item/started", sessionId=SID, item=item, **tag)
        else:
            self.seq += 1
            if again:
                msg_id = f"msg-{a}-{self.seq}"
                self.event("session/update", sessionId=SID, update={
                    "sessionUpdate": "tool_call", "toolCallId": msg_id, "name": "send_message",
                    "rawInput": {"Recipient": f"call-{a}", "Message": "continue"}, "status": "in_progress"})
                self.event("session/update", sessionId=SID, update={
                    "sessionUpdate": "tool_call_update", "toolCallId": msg_id, "status": "completed"}, **tag)
            elif self.rng.random() < 0.75:
                inv_id = f"inv-{a}-{self.seq}"
                self.event("session/update", sessionId=SID, update={
                    "sessionUpdate": "tool_call", "toolCallId": inv_id, "name": "invoke_subagent",
                    "rawInput": {"Role": f"Worker {a}", "TypeName": "nexus-worker"}, "status": "in_progress"})
                self.event("session/update", sessionId=SID, update={
                    "sessionUpdate": "tool_call_update", "toolCallId": inv_id, "status": "completed",
                    "rawOutput": f'Created the following subagent:\n{{\n  "conversationId":  "call-{a}"\n}}'}, **tag)
            else:
                self.event("session/update", sessionId=SID, update={
                    "sessionUpdate": "tool_call_update", "toolCallId": f"call-{a}", "name": "invoke_subagent",
                    "rawInput": {"Role": f"Worker {a}"}, "status": "completed"}, **tag)

    def call(self, c, task):
        """The AI's subagent_spawn call c starts, with its task name (Muse)."""
        self.event("item/started", sessionId=SID, item={
            "kind": "toolCall", "itemId": f"call-{c}", "tool": "subagent_spawn", "callId": f"call_{c}",
            "status": "inProgress", "turnId": self.tid,
            "args": json.dumps({"command_id": f"spawn-{c}", "role": "worker", "task_name": task,
                                "objective": "work"})}, _walk="call")

    def call_end(self, c, ok):
        """Muse answers the spawn call c: it succeeded, or failed (admitted and never started: its admission conflict;
        or refused with no child made)."""
        item = {"kind": "toolCall", "itemId": f"call-{c}", "tool": "subagent_spawn", "callId": f"call_{c}",
                "turnId": self.tid, "status": "completed" if ok else "failed"}
        if ok:
            item["visibleOutput"] = json.dumps({"status": "accepted", "subagent_id": f"subagent-of-{c}"})
        else:
            failure = "background task failed: " + self.rng.choice((
                "owner attempt predecessor conflicts with the durable admission", "the child could not start"))
            item.update(failureReason=failure, visibleOutput="tool failed: " + failure)
        self.event("item/completed", sessionId=SID, item=item, _walk="callok" if ok else "callfail")

    def step(self, a):
        """Agent a takes a step of its own: a tool call of its, which agy reports on the parent's session with the
        sub-agent's id before the call's (Antigravity only: the harness whose sub-agents can stall)."""
        self.seq += 1
        self.event("session/update", sessionId=SID, update={
            "sessionUpdate": "tool_call_update", "toolCallId": f"call-{a}:step-{self.seq}", "status": "completed"},
            _walk="step")

    def end(self, a, *, list_state=None):
        """Agent a's work ends, and the harness says so (for Antigravity: manage_subagents kill or list)."""
        h, tag = self.name, {"_walk": "end"}
        if h == "codex":
            form = self.rng.choice(("completed", "interrupted", "thread", "collab", "closed"))
            if form == "thread":
                self.event("turn/completed", threadId=f"thread-{a}", turn={
                    "id": f"turn-{a}", "status": "completed", "items": [{"type": "agentMessage", "text": f"R-{a}"}]},
                    **tag)
            elif form == "closed":
                self.event("thread/closed", threadId=f"thread-{a}", **tag)
            elif form == "collab":
                self.event("item/completed", threadId=SID, turnId=self.tid, item={
                    "type": "collabAgentToolCall", "tool": "wait", "id": f"wait-{a}", "status": "completed",
                    "agentsStates": {f"thread-{a}": {"status": "completed"}}}, **tag)
            else:
                self.event("item/completed", threadId=SID, turnId=self.tid, item={
                    "type": "subAgentActivity", "kind": form, "agentThreadId": f"thread-{a}",
                    "agentPath": f"/root/{a}"}, **tag)
        elif h == "grok":
            self.event("_x.ai/session_notification", sessionId=SID,
                       update={"sessionUpdate": "subagent_finished", "subagent_id": a, "output": f"R-{a}"}, **tag)
        elif h == "muse":
            form = self.rng.choice(("resultReady", "closed", "completed", "missing"))
            if form == "missing":
                # A sub-agent tool call naming it, which Muse answers target_missing: it no longer knows the child.
                tool = self.rng.choice(("subagent_status", "subagent_wait", "subagent_cancel"))
                self.seq += 1
                self.event("item/completed", sessionId=SID, item={
                    "kind": "toolCall", "itemId": f"{tool}-{a}-{self.seq}", "tool": tool, "status": "failed",
                    "args": json.dumps({"command_id": f"c-{self.seq}", "subagent_id": f"subagent-{a}"}),
                    "visibleOutput": json.dumps({"status": "rejected", "reason": "target_missing"})}, **tag)
            elif form == "completed":
                self.event("item/completed", sessionId=SID, item={
                    "kind": "subagent", "itemId": f"item-{a}", "status": "completed", "controlStatus": "closed"},
                    **tag)
            else:
                self.event("item/updated", sessionId=SID, item={
                    "kind": "subagent", "itemId": f"item-{a}", "status": "inProgress", "controlStatus": form,
                    "result": {"summary": f"R-{a}"}}, **tag)
        else:
            self.seq += 1
            m_id = f"mgr-{a}-{self.seq}"
            if list_state is not None:
                active, idle = list_state
                rows = ([{"conversationId": f"call-{x}", "role": f"Worker {x}", "state": "running"}
                         for x in sorted(active)]
                        + [{"conversationId": f"call-{x}", "role": f"Worker {x}", "state": "idle"}
                           for x in sorted(idle)])
                out = f"You have {len(rows)} active subagent(s):\n" + json.dumps(rows) if rows else "You have 0 active subagent(s)."
                self.event("session/update", sessionId=SID, update={
                    "sessionUpdate": "tool_call", "toolCallId": m_id, "name": "manage_subagents",
                    "rawInput": {"Action": "list"}, "status": "in_progress"})
                self.event("session/update", sessionId=SID, update={
                    "sessionUpdate": "tool_call_update", "toolCallId": m_id, "status": "completed",
                    "rawOutput": out}, **tag)
            else:
                self.event("session/update", sessionId=SID, update={
                    "sessionUpdate": "tool_call", "toolCallId": m_id, "name": "manage_subagents",
                    "rawInput": {"Action": "kill", "ConversationIds": [f"call-{a}"]}, "status": "in_progress"})
                self.event("session/update", sessionId=SID, update={
                    "sessionUpdate": "tool_call_update", "toolCallId": m_id, "status": "completed"}, **tag)

    def finish_turn(self, ok):
        """The parent's turn completes (ok) or fails."""
        h = self.name
        if h == "codex":
            tid, self.tid = self.tid, None
            params = {"threadId": SID, "turn": {"id": tid, "status": "completed" if ok else "failed"}}
            if ok:
                params["_walk"] = "done"
            self.send({"method": "turn/completed", "params": params})
        elif h == "muse":
            tid, self.tid = self.tid, None
            params = {"sessionId": SID, "turnId": tid, "terminal": "completed" if ok else "failed"}
            if ok:
                params["_walk"] = "done"
            self.send({"method": "turn/completed", "params": params})
        else:
            ident, self.prompt_id = self.prompt_id, None
            self.send({"id": ident, "result": {"stopReason": "end_turn" if ok else "cancelled"}})

    def close(self):
        self.proc.end()


class Walk:
    def __init__(self, seed, steps, faulty, room):
        self.rng = random.Random(seed)
        self.harness = HARNESSES[(seed - 1) % len(HARNESSES)]
        self.steps = steps
        self.faulty = faulty
        self.room = room
        self.records = []
        self.activity = 0
        self.over = False
        # The driver.
        self.up = True
        self.reader = None
        self.serving = None
        self.turn = None            # its latest Turn
        self.app = None             # the harness of its host
        self.open = False           # Turn.run runs and has not written its done
        self.idling = False         # Turn.idle runs
        self.reading = False        # the tracker took a tagged notification; Turn.child_agents reports it next
        self.failing = False        # the walk's step fails or stops the turn (--faulty-zero-on-success)
        self.broken = []            # what went wrong in the driver's task, said by the walk after the step
        # The harness, as the walk knows it.
        self.running = set()        # agents with work
        self.on_host = set()        # agents started on this host
        self.hq = []                # notifications written, not yet read: (kind, agent or spawn call, task name)
        self.done_sent = False
        self.used = 0               # agents named so far (Antigravity starts a fresh one each time)
        # Muse's spawn calls on this host, as the walk knows them (RpcChildAgents.tla calls).
        self.calls = {}             # call: [its state ("open", "late" or "over"), its task name]
        self.makers = {}            # agent: the spawn call that made it
        self.calls_used = 0         # calls named so far
        self.paths = 0              # items placed under main/<task name>/ so far
        self.reached = {}           # how often the walk reached each state of Muse's spawn calls (its summary)
        # The server.
        self.lines = []             # the driver's lines the server has not read: (kind, n)
        self.s_open = False
        self.s_count = 0
        self.s_busy = False
        self.last = 0

    # ---- What the code is, seen from outside ----

    def host(self):
        return self.up and (self.open or (self.turn is not None and self.turn.host is not None))

    def known(self):
        if not self.host() or not hasattr(self.turn, "agents"):
            return set()
        prefix = KEY_PREFIX[self.harness]
        return {k.removeprefix(prefix) for k in self.turn.agents.running}

    def stalled(self):
        if not self.host() or not hasattr(self.turn, "agents"):
            return set()
        prefix = KEY_PREFIX[self.harness]
        return {k.removeprefix(prefix) for k in getattr(self.turn.agents, "stalled", ())}

    def waiting(self):
        """Muse's children the driver knows still accepted or starting (MuseAgents.waiting): those a stall marks."""
        if self.harness != "muse" or not self.host() or not hasattr(self.turn, "agents"):
            return set()
        return {k.removeprefix("item-") for k in self.turn.agents.waiting}

    def spawns(self):
        """The spawn calls the driver holds open (MuseAgents.spawns): (call, its task name, the items of its window
        under main/<task name>/<n>), then its tied calls and the turn's task names."""
        if self.harness != "muse" or not self.host() or not hasattr(self.turn, "agents"):
            return [], set(), set()
        tracker = self.turn.agents
        held = []
        for call, (task, started) in sorted(tracker.spawns.items()):
            items = {item.removeprefix("item-") for item, path in started
                     if path.removeprefix(f"main/{task}/").isdigit()}
            held.append((call.removeprefix("call-"), task, sorted(items)))
        return held, {call.removeprefix("call-") for call in tracker.tied}, set(tracker.named)

    def record(self, op, a="", keep=False, c="", t="", w=False):
        if self.over:
            return
        turn = self.turn if self.up else None
        spawns, tied, named = self.spawns()
        self.records.append({
            "op": op, "a": a, "c": c, "t": t, "w": w, "keep": keep, "noted": False, "up": self.up,
            "open": self.open, "host": self.host(),
            "running": sorted(self.running), "known": sorted(self.known()), "stalled": sorted(self.stalled()),
            "waiting": sorted(self.waiting()), "spawns": spawns, "tied": sorted(tied), "named": sorted(named),
            "reported": getattr(turn, "reported", turn.children) if turn is not None else 0,
            "busy": turn.busy if turn is not None else False,
            "hq": list(self.hq), "dq": list(self.lines), "sOpen": self.s_open, "sCount": self.s_count,
            "sBusy": self.s_busy})

    def reaped(self):
        self.running, self.on_host, self.hq, self.calls = set(), set(), [], {}

    def noted(self):
        """The prompt of the turn last sent carries the driver's note: its send record says so."""
        sends = [r for r in self.records if r["op"] == "send"]
        if not sends:
            self.broken.append("child_agents_walk.py: a note came with no send")
        else:
            sends[-1]["noted"] = True

    # ---- The driver's process ----

    def emit(self, kind, **fields):
        self.activity += 1
        if kind == "child-agents":
            self.lines.append(("count", fields["count"]))
        elif kind == "busy":
            self.lines.append(("busy", 1 if fields["busy"] else 0))
        elif kind == "done":
            self.lines.append(("done", 0))
            self.open = False
            if fields["outcome"] == "ok":
                if not self.hq or self.hq[0][0] != "done":
                    self.broken.append("child_agents_walk.py: a turn ended well before its done was read")
                parked = self.turn.parked
                keep = self.turn.host is not None and not parked
                if keep or parked:
                    self.hq.pop(0)
                    if parked:
                        self.on_host = set()     # agy's sub-agents end with the prompt (none has work: choices)
                else:
                    self.reaped()
                self.record("end", keep=keep)
            else:
                if not self.failing:
                    # Only the walk fails a turn (its fail, close and stop): any other failure is the walk's own.
                    self.broken.append(f"child_agents_walk.py: the turn ended {fields['outcome']} unasked")
                # A turn the harness refused alone (Codex's failed turn: Failure.turn_only) keeps the host, with its
                # agents, as a good end does (RpcChildAgents.tla Refuse); any other failure reaps it.
                keep = self.turn.host is not None
                if not keep:
                    self.reaped()
                self.record("fail", keep=keep)

    async def settle(self):
        """Runs the loop until the driver and the harness are quiet: nothing ready for 64 rounds."""
        quiet, seen = 0, None
        while quiet < 64:
            await asyncio.sleep(0)
            now = (self.activity, len(self.records))
            quiet = quiet + 1 if now == seen else 0
            seen = now

    def start_driver(self):
        codex = self.harness == "codex"
        args = argparse.Namespace(
            harness=self.harness, binary="/walk/harness", account="walk", cwd=str(self.room), project_root=None,
            limit=None, write_dir=[], keep_out=[], no_sandbox=codex, bus_sender=None, git_alias=None, resume=None,
            model=None, effort=None, provider=Provider, work_routes=None, instructions="Walk.",
            account_home=self.room)
        self.reader = asyncio.StreamReader(limit=driver.LIMIT + 1)
        self.turn = None
        self.serving = asyncio.ensure_future(driver.serve(args, self.reader))

    def install(self):
        walk = self
        if self.faulty == "park-reap":
            driver.PARKS = set()    # the driver before parking: Antigravity's host reaped at every turn's end
        if self.faulty == "no-note":
            backends.reload_note = lambda turn, loaded: None    # the driver before the note
        if self.faulty == "ignore-kill":
            def stale_manage(tracker, action, ids, update):
                if action == "kill_all":
                    tracker.running.clear()
                    tracker.roles.clear()
            backends.AntigravityAgents._apply_manage = stale_manage
        if self.faulty == "stall-counted":
            backends.AntigravityAgents.stalled_count = lambda tracker: 0    # the driver that counts a stalled pip
        if self.faulty == "untied":
            real_spawned = backends.MuseAgents._spawned

            def untied(tracker, method, item, first=False):     # the driver that tied no spawn calls
                real_spawned(tracker, method, item, first)
                tracker.tied.clear()
            backends.MuseAgents._spawned = untied
        if self.faulty == "revive":
            real_muse = backends.MuseAgents.update

            def revive(tracker, method, params):    # the driver that took any report of an item for a step
                n = real_muse(tracker, method, params)
                item = params.get("item")
                if isinstance(item, dict) and item.get("kind") == "subagent":
                    tracker.stalled.discard(item.get("itemId"))
                return n
            backends.MuseAgents.update = revive
        real_init, real_run, real_idle = driver.Turn.__init__, driver.Turn.run, driver.Turn.idle
        real_release, real_child_agents, real_reaped = driver.Turn.release, driver.Turn.child_agents, driver.Turn.reaped

        def init(turn, *a, **k):
            real_init(turn, *a, **k)
            walk.turn = turn

        async def run(turn):
            walk.open = True
            walk.done_sent = False
            walk.record("send")
            return await real_run(turn)

        async def idle(turn):
            walk.idling = True
            try:
                return await real_idle(turn)
            finally:
                walk.idling = False

        async def release(turn, stopped=False, why=driver.ENDED_STOPPED):
            held = turn.host is not None
            await real_release(turn, stopped, why)
            if held and not turn.abandoned:
                walk.reaped()
                walk.record("release")

        def child_agents(turn, count=None):
            real_child_agents(turn, count)
            if walk.reading:
                walk.reading = False
                kind, a, _ = walk.hq.pop(0)
                if kind not in READ:
                    walk.broken.append(f"child_agents_walk.py: the driver read {kind} where the walk wrote an agent's")
                walk.record("read", a)

        def reaped(turn):
            if walk.faulty == "zero-on-success" and walk.failing:
                turn.programs.clear()
                return
            real_reaped(turn)

        def tracked(real):
            def update(tracker, method, params, **kwargs):
                tag = params.get("_walk")
                stalled, tied = set(getattr(tracker, "stalled", ())), set(getattr(tracker, "tied", ()))
                if walk.faulty == "blind" and tag == "start":
                    n = len(tracker.running)    # read, and passed by
                else:
                    n = real(tracker, method, params, **kwargs)
                if tag in READ:
                    walk.reading = True
                    if walk.harness == "muse":
                        walk.reach(tracker, tag, params["item"]["itemId"], stalled, tied)
                return n
            return update

        for cls in TRACKERS:
            cls.update = tracked(cls.update)

        async def subprocess_exec(*command, **kwargs):
            walk.app = Harness(walk.harness, walk.rng, walk.noted)
            return walk.app.proc

        async def to_thread(f, *a, **k):
            return f(*a, **k)

        driver.Turn.__init__, driver.Turn.run, driver.Turn.idle = init, run, idle
        driver.Turn.release, driver.Turn.child_agents, driver.Turn.reaped = release, child_agents, reaped
        driver.emit = self.emit
        # A sub-agent's stall is measured on the event loop's clock, which only the walk moves (Turn._stall_check).
        backends.monotonic = lambda: asyncio.get_running_loop().time()
        driver.enrolled = lambda home, harness: "receipt"
        driver.home_for = lambda harness, account, create=False: self.room
        driver.process_env = lambda harness, home: {}
        driver.harness_tree = lambda pid: {}
        codex_account.personal_email = lambda account: None
        asyncio.create_subprocess_exec = subprocess_exec
        asyncio.to_thread = to_thread

        @contextlib.asynccontextmanager
        async def no_tools(*a, **k):
            # The tools' room is inside the walk's own: the session's name for it (project_tools.keep_room) is
            # written beside it, so it stays in the walk's folder and never meets another walk's.
            room = self.room / "tools"
            room.mkdir(exist_ok=True)
            yield room, str(self.room / "no-socket")

        import nexus_rpc.project_tools
        nexus_rpc.project_tools.project_tools = no_tools

    # ---- The steps ----

    def feed(self, msg):
        self.reader.feed_data((json.dumps(msg) + "\n").encode())

    def fresh(self):
        return AGENTS[self.used] if self.used < len(AGENTS) else None

    def reach(self, tracker, kind, key, stalled, tied):
        """Counts the states of Muse's spawn calls this read reached, for the walk's summary (test_child_agents_walk
        holds each of Muse's seeds to them): stalled and tied are the tracker's before the read."""
        hit = []
        if kind == "call" and tracker.tied - tied:
            hit.append("call-tied")
            if len(tracker.tied) >= 3:
                hit.append("three-tied")
        elif kind == "callfail":
            hit.append("fail-tied" if key in tied else "fail-stalled" if tracker.stalled - stalled else "fail-alone")
        elif kind in ("start", "wait") and key in stalled:
            hit.append("report-unchanged" if key in tracker.stalled else "report-revived")
        for name in hit:
            self.reached[name] = self.reached.get(name, 0) + 1

    def made(self):
        """The spawn calls that have made their child on this host."""
        return {call for child, call in self.makers.items() if child in self.on_host}

    def choices(self):
        """The steps the model allows from here, each with its weight."""
        c = []
        kept = self.host() and not self.open
        parked = kept and self.turn.parked
        if self.up:
            if not self.s_open and not self.open and not self.lines and self.last < MAX_TURN:
                c += [(("send", ""), 4)]
            if self.open and not self.done_sent and hasattr(self.turn, "agents"):
                if len(self.running) < MAX_RUNNING:
                    if self.fresh():
                        c += [(("start", self.fresh()), 3)]
                    # More work for one that ran, or (Muse) its item sent again: more often for one shown stalled.
                    stalled = self.stalled() if self.harness == "muse" else ()
                    c += [(("start", a), 4 if a in stalled else 2) for a in sorted(self.on_host - self.running)]
                if self.harness == "antigravity":
                    # A sub-agent's own step, and the stall timer passing (Turn._stall_check): Antigravity's.
                    c += [(("step", a), 1) for a in sorted(self.running)]
                    if self.known() - self.stalled():
                        c += [(("stall", ""), 1)]
                if self.harness == "muse":
                    if self.waiting() - self.stalled():
                        # Muse's stall timer passing, while a child it admitted still waits (MuseAgents.waiting).
                        c += [(("stall", ""), 2)]
                    # The AI's spawn calls: one starts, the child of one starts, one is answered.
                    live = [call for call, (state, _) in sorted(self.calls.items()) if state == "open"]
                    if len(live) < MAX_CALLS and self.calls_used < len(CALLS):
                        c += [(("call", task), 1) for task in TASKS]
                    made = self.made()
                    if len(self.running) < MAX_RUNNING and self.fresh():
                        c += [(("spawn", call), 6) for call, (state, _) in sorted(self.calls.items())
                              if state != "over" and call not in made]
                    # A call that made its child fails more often than not: the spawn admitted and never started.
                    c += [(("callok", call), 2) for call in live]
                    c += [(("callfail", call), 5 if call in made else 2) for call in live]
                if self.harness not in PARKS or not self.running:
                    # agy's prompt ends only once no sub-agent of it has work (it holds the prompt open for them).
                    # A Muse turn with a spawn call open mostly goes on to the call's answer.
                    open_calls = any(state == "open" for state, _ in self.calls.values())
                    c += [(("complete", ""), 1 if open_calls else 3)]
                c += [(("fail", ""), 1)]
            if self.host():
                if self.harness != "antigravity" or self.open:
                    c += [(("finish-told", a), 3) for a in sorted(self.running)]
                # An end with no word: Muse's for a child it admitted and never started, which still reads waiting.
                waiting = self.waiting()
                c += [(("finish-untold", a), 3 if a in waiting else 1) for a in sorted(self.running)]
            if self.open or (kept and self.idling):
                c += [(("close", ""), 1)]
            if self.open or (kept and not parked):
                # The server sends a stop with no turn open only while the driver counts agents or says busy, which a
                # parked host never is.
                c += [(("stop", ""), 1)]
            if kept and not parked and self.idling and self.turn.children == 0:
                c += [(("timeout", ""), 2)]
            if parked and self.idling:
                c += [(("work", ""), 1)]
            c += [(("crash", ""), 1)] if self.rng.random() < 0.05 else []
        elif not self.lines:
            c += [(("restart", ""), 4)]
        if self.lines:
            c += [(("serve", ""), 6)]
        return c

    async def step(self, op, a):
        if op == "send":
            self.s_open = True
            self.last += 1
            self.feed({"kind": "send", "turn": self.last, "prompt": f"Prompt {self.last}"})
        elif op == "start":
            again = a in self.on_host
            if not again:
                self.used += 1
            # Muse reports an item admitted before it starts; more work for one that ran mostly reads accepted too.
            w = self.harness == "muse" and self.rng.random() < (0.7 if again else 0.5)
            self.running.add(a)
            self.on_host.add(a)
            self.hq.append(("wait" if w else "start", a, ""))
            self.app.start(a, again, w)
            self.record("start", a, w=w)
        elif op == "spawn":
            # The item of the child the spawn call `a` makes: its first report, under main/<the call's task name>/.
            call, child, task = a, self.fresh(), self.calls[a][1]
            self.used += 1
            self.paths += 1
            w = self.rng.random() < 0.7
            self.running.add(child)
            self.on_host.add(child)
            self.makers[child] = call
            if self.calls[call][0] == "late":
                self.calls[call][0] = "over"
            self.hq.append(("wait" if w else "start", child, task))
            self.app.start(child, False, w, f"main/{task}/{self.paths}")
            self.record("start", child, c=call, w=w)
        elif op == "call":
            call, task = CALLS[self.calls_used], a
            self.calls_used += 1
            self.calls[call] = ["open", task]
            self.hq.append(("call", call, task))
            self.app.call(call, task)
            self.record("call", c=call, t=task)
        elif op in ("callok", "callfail"):
            self.calls[a][0] = "over" if a in self.made() else "late"
            self.hq.append((op, a, ""))
            self.app.call_end(a, op == "callok")
            self.record(op, c=a)
        elif op == "step":
            self.hq.append(("step", a, ""))
            self.app.step(a)
            self.record("step", a)
        elif op == "stall":
            asyncio.get_running_loop().time.now += self.turn.agents.stall_seconds + 1
        elif op == "finish-told":
            can_list = (self.harness == "antigravity" and not self.hq
                        and self.known() == self.running and self.rng.random() < 0.4)
            self.running.discard(a)
            if self.harness == "antigravity" and not can_list:
                self.on_host.discard(a)     # killed by manage_subagents(Action="kill")
            self.hq.append(("end", a, ""))
            list_state = (set(self.running), set(self.on_host - self.running)) if can_list else None
            self.app.end(a, list_state=list_state)
            self.record("finish-told", a)
        elif op == "finish-untold":
            self.running.discard(a)
            self.record("finish-untold", a)
        elif op == "complete":
            self.done_sent = True
            self.hq.append(("done", "", ""))
            for call in self.calls.values():
                call[0] = "over"    # the turn's spawn calls are over with it (RpcChildAgents.tla ParentDone)
            self.app.finish_turn(True)
            self.record("complete")
        elif op == "fail":
            self.failing = True
            self.app.finish_turn(False)
        elif op == "close":
            self.failing = True
            self.app.close()
        elif op == "stop":
            self.failing = True
            self.feed({"kind": "stop", "turn": self.last})
        elif op == "work":
            # The parked host does work of its own: Turn.parked_idle ends it (a release).
            self.app.event("session/update", sessionId=SID, update={
                "sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": "on its own"}})
        elif op == "timeout":
            asyncio.get_running_loop().time.now += driver.IDLE_GRACE + 1
        elif op == "serve":
            kind, n = self.lines.pop(0)
            if kind == "count":
                self.s_count = n
            elif kind == "busy":
                self.s_busy = n == 1
            else:
                self.s_open = False
            self.record("serve")
        elif op == "crash":
            self.reader.feed_eof()
        elif op == "restart":
            self.up, self.s_open, self.s_count, self.s_busy = True, False, 0, False
            self.start_driver()
        await self.settle()
        self.failing = False
        if self.broken:
            raise RuntimeError("; ".join(self.broken))
        if op == "crash":
            await asyncio.gather(self.serving, return_exceptions=True)
            # The driver's process is gone, and its timers with it: the abandoned turn's stall timer would else fire
            # in this process at the walk's next pass of time, and write a count for a driver that no longer runs.
            tick = getattr(self.turn, "_stall_tick", None)
            if tick is not None:
                tick.cancel()
            self.up, self.open, self.turn, self.app = False, False, None, None
            self.reaped()
            self.record("crash")
        elif op == "restart":
            self.record("restart")
        elif op == "stall":
            self.record("stall")

    async def main(self):
        asyncio.get_running_loop().time = Clock()
        self.install()
        self.start_driver()
        await self.settle()
        for _ in range(self.steps):
            c = self.choices()
            if not c:
                break
            op, a = self.rng.choices([step for step, _ in c], [w for _, w in c])[0]
            await self.step(op, a)
        self.over = True
        if self.up:
            self.reader.feed_eof()
            await self.settle()
            await asyncio.gather(self.serving, return_exceptions=True)


def tla(value):
    if isinstance(value, bool):
        return "TRUE" if value else "FALSE"
    if isinstance(value, int):
        return str(value)
    if isinstance(value, str):
        return json.dumps(value)
    raise TypeError(value)


def tla_set(values):
    return "{" + ", ".join(tla(v) for v in sorted(values)) + "}"


def write(records, out, keeps, parks, muse):
    rows = []
    for r in records:
        hq = ", ".join(f"[kind |-> {tla(k)}, agent |-> {tla(a)}, task |-> {tla(t)}]" for k, a, t in r["hq"])
        dq = ", ".join(f"[kind |-> {tla(k)}, n |-> {n}]" for k, n in r["dq"])
        spawns = ", ".join(f"[call |-> {tla(c)}, task |-> {tla(t)}, items |-> {tla_set(items)}]"
                           for c, t, items in r["spawns"])
        rows.append(
            f"[op |-> {tla(r['op'])}, a |-> {tla(r['a'])}, c |-> {tla(r['c'])}, t |-> {tla(r['t'])}, "
            f"w |-> {tla(r['w'])}, keep |-> {tla(r['keep'])}, noted |-> {tla(r['noted'])}, "
            f"up |-> {tla(r['up'])}, "
            f"open |-> {tla(r['open'])}, host |-> {tla(r['host'])}, running |-> {tla_set(r['running'])}, "
            f"known |-> {tla_set(r['known'])}, stalled |-> {tla_set(r['stalled'])}, "
            f"waiting |-> {tla_set(r['waiting'])}, spawns |-> {{{spawns}}}, tied |-> {tla_set(r['tied'])}, "
            f"named |-> {tla_set(r['named'])}, reported |-> {r['reported']}, busy |-> {tla(r['busy'])}, "
            f"hq |-> <<{hq}>>, dq |-> <<{dq}>>, sOpen |-> {tla(r['sOpen'])}, sCount |-> {r['sCount']}, "
            f"sBusy |-> {tla(r['sBusy'])}]")
    Path(out).write_text(
        "----------------------- MODULE RpcChildAgentsTraceData -----------------------\n"
        "\\* Written by drivers/rpc/child_agents_walk.py: a trace of the real rpc driver's count of child agents, for\n"
        "\\* RpcChildAgentsTrace.tla.\n"
        f"TraceAgents == {tla_set(AGENTS)}\nTraceMaxTurn == {MAX_TURN}\nTraceMaxWork == {MAX_WORK}\n"
        f"TraceKeeps == {tla(keeps)}\nTraceParks == {tla(parks)}\n"
        f"TraceCalls == {tla_set(CALLS if muse else [])}\nTraceTasks == {tla_set(TASKS if muse else [])}\n"
        "Trace == <<\n    " + ",\n    ".join(rows) + "\n>>\n"
        "=============================================================================\n")


def main():
    logging.disable(logging.WARNING)     # the fake harness has no model catalog (backends.refresh_choices says so)
    seed, steps, out = int(sys.argv[1]), int(sys.argv[2]), sys.argv[3]
    faulty = None
    for arg in sys.argv[4:]:
        if arg.startswith("--faulty-") and arg.removeprefix("--faulty-") in FAULTS:
            faulty = arg.removeprefix("--faulty-")
        else:
            raise SystemExit(f"child_agents_walk.py: unknown argument {arg}")
    # Concurrent walks each play a separate server and account; their model-discovery locks are separate too.
    with (tempfile.TemporaryDirectory(dir=Path(out).resolve().parent) as room,
          patch.dict("os.environ", NEXUS_CATALOG_DIR=str(Path(room) / "catalogs"))):
        walk = Walk(seed, steps, faulty, Path(room))
        loop = asyncio.new_event_loop()
        try:
            loop.run_until_complete(walk.main())
        finally:
            loop.close()
    write(walk.records, out, walk.harness in driver.IDLE, walk.harness in PARKS, walk.harness == "muse")
    kinds = {}
    for r in walk.records:
        kinds[r["op"]] = kinds.get(r["op"], 0) + 1
    summary = {"harness": walk.harness, "records": len(walk.records), "steps": kinds}
    if walk.harness == "muse":
        summary["reached"] = walk.reached
    print(json.dumps(summary, sort_keys=True))


if __name__ == "__main__":
    main()
