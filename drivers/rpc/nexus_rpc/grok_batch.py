"""Grok child-session batch dispatcher and tracker (roadmap t-fn-grok-child-batches).

Grok 1.0.88 enforces a sub-agent depth limit of 1 (nexus-worker children cannot spawn children).
This module provides:
- GrokBatchState: pure state machine tracking batches of independent child assignments,
  effective capacity, FIFO queuing with automatic refill, per-child identity/placement/progress,
  preserved completed results, duplicate/invalid refusals with reasons and next steps,
  cancellation, /stop, and cleared-conversation reconciliation.
- The batch ledger: each conversation's batch state, kept in a private file of the driver's own under the account's
  home and written on every change, so a driver that restarts (a crash, the server ending it) restores it: what ended
  keeps its result or reason, and what was queued or running is reported lost, never silently gone
  (models/GrokChildBatch.tla, bound to this code by grok_batch_walk.py).
- GrokBatchRunner: async executor that launches walled Grok nexus-worker ACP child processes
  (or an injected async runner in unit tests) against the parent's nexus_project MCP socket,
  keeping Turn pips, bus roster, and nexus_health in lockstep.
"""

from __future__ import annotations

import asyncio
import json
import os
import re
import secrets
import signal
import stat
import subprocess
import sys
import time
from collections import deque
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Awaitable, Callable

from . import grok_account, served
from .account_runtime import acp_session_params, mcp_spec, process_env, walled
from .worker_types import DEFAULT_EFFORT

TOOL_NAME = "nexus_child_batch"
_EFFORT = re.compile(r"[a-z]{1,16}\Z")
SUPPORTED_DEPTH = 1
MAX_RESULT_CHARS = 8000
DEFAULT_WAIT_SECONDS = 30.0
# A worker runs until its turn ends: no deadline (Glenn: timeouts are never failures, and frontier work has no time
# limit). The 900 s default this replaced cut 24 of Johnny's 40 workers off mid-work on 2026-12-17 and reported each as
# "worker failed: " with nothing after it (asyncio's TimeoutError has no text).
DEFAULT_TASK_TIMEOUT_SECONDS: float | None = None
# A worker's turn is its task's result only when Grok ended it itself (stopReason end_turn). Any other stop (Grok
# cancels a worker's whole turn over one refused call) refuses the task with WORKER_STOPPED and what ended it
# (models/GrokChildBatch.tla ChildEnd; Johnny, 2026-12-17: 56 of 66 tasks "finished" in 20-45 s with only "First I'll
# read the sources" as their result, each turn cancelled over a refused project_shell call).
WORKER_STOPPED = "grok worker stopped"

STATES = frozenset({"queued", "working", "waiting", "finished", "refused", "cancelled"})
ACTIVE_STATES = frozenset({"working", "waiting"})
TERMINAL_STATES = frozenset({"finished", "refused", "cancelled"})

# The batch ledger (save_ledger, load_ledger): <account home>/.nexus-grok-batches/<conversation>.json, the directory
# 0700 and the file 0600, both the driver's own. Grok's wall reads the account's home and writes only its .grok, and
# the AI's shell never reaches the home, so neither writes it. Prompts are not kept: a restored task never runs again.
LEDGER_DIR = ".nexus-grok-batches"
LEDGER_FORMAT = "nexus-grok-batch-ledger"
LEDGER_VERSION = 1
LEDGER_MAX_BYTES = 64 << 20
_CONVERSATION = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]{0,127}")
_DIRECTORY = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW

# What a task the old driver had queued or running becomes when the next driver restores the ledger.
LOST_RUNNING = "lost: the nexus driver restarted while it ran; its child process ended with the old driver"
LOST_QUEUED = "lost: the nexus driver restarted before it started"
LOST_NEXT = "resubmit with a new id if still needed"

# Why the children end when the turn's host ends (turn_end, host_end): the real cause, never "conversation cleared".
STOPPED_BY_USER = "stopped by user"
DRIVER_STOPPED = "driver stopped"
TURN_FAILED = "the turn ended in an error; its Grok host ended with it"
HOST_ENDED = "the Grok host ended at the turn's end"
CONVERSATION_CLEARED = "conversation cleared"


def turn_end(outcome: str, abandoned: bool) -> tuple[str, str]:
    """How a turn's end that keeps no host ends the batch's children (driver.Turn.run's finally): ("stop", reason),
    which latches refill off, or ("clear", reason); the reason is what happened."""
    if outcome == "stopped":
        return "stop", STOPPED_BY_USER
    if abandoned:
        return "stop", DRIVER_STOPPED
    if outcome == "ok":
        return "clear", HOST_ENDED
    return "clear", TURN_FAILED


def host_end(why: str, *, person: bool, abandoned: bool) -> tuple[str, str]:
    """How a kept host's end with no turn open (driver.Turn.release: the person's stop, the idle grace, the host's own
    work or exit, a sign-out, the tools' connection lost, the driver ending) ends the batch's children: their project
    socket closes with the host, so none runs on."""
    if abandoned:
        return "stop", DRIVER_STOPPED
    if person:
        return "stop", STOPPED_BY_USER
    return "clear", f"its Grok host ended: {why}"


def tool_spec():
    return served.tool(TOOL_NAME)


@dataclass
class BatchTask:
    id: str
    batch_id: str
    label: str
    prompt: str
    placement: str = "local"
    model: str = ""
    # The effort the worker runs at (session/set_config_option reasoning_effort); "" is its type's, medium
    # (grok_account.WORKER: the owner, 2026-12-18, children at any effort, medium by default).
    effort: str = ""
    state: str = "queued"
    reason: str = ""
    next_step: str = ""
    result: str = ""
    created_at: float = 0.0
    started_at: float | None = None
    finished_at: float | None = None


class GrokBatchState:
    """Pure state machine for Grok child-session batches (zero I/O, injectable clock)."""

    def __init__(self, *, max_subagents: int = 1024, clock: Callable[[], float] = time.monotonic):
        self.max_subagents = max(1, int(max_subagents))
        self._clock = clock
        self._batch_seq = 0
        self._task_seq = 0
        self.tasks: dict[str, BatchTask] = {}
        self.order: list[str] = []
        self.queue: deque[str] = deque()
        self.limit: int = self.max_subagents
        self.stopped: bool = False
        self.native_running: int = 0
        self.remote_shell_jobs: int = 0
        self.first_started_at: float | None = None
        # What the ledger said at this driver's start (restore) or could not say (unread), and a save that failed:
        # each is read out with the status, the results and the health line, so nothing is lost without a word.
        self.restart_note: str = ""
        self.restart_health: str = ""
        self.save_problem: str = ""

    def set_max_subagents(self, max_subagents: int) -> None:
        self.max_subagents = max(1, int(max_subagents))
        if self.limit > self.max_subagents:
            self.limit = self.max_subagents

    def set_native_running(self, count: int) -> None:
        self.native_running = max(0, int(count))

    def set_remote_shell_jobs(self, count: int) -> None:
        self.remote_shell_jobs = max(0, int(count))

    def effective_capacity(self) -> int:
        available = max(0, self.max_subagents - self.native_running)
        return min(self.limit, available)

    def active_tasks(self) -> list[BatchTask]:
        return [self.tasks[tid] for tid in self.order if self.tasks[tid].state in ACTIVE_STATES]

    def active_count(self) -> int:
        return sum(1 for tid in self.order if self.tasks[tid].state in ACTIVE_STATES)

    def active_labels(self) -> list[str]:
        return [t.label or t.id for t in self.active_tasks()]

    def active_runs(self) -> list[tuple[str, str]]:
        return [(t.model, t.effort or DEFAULT_EFFORT) for t in self.active_tasks()]

    def counts(self, *, batch_id: str | None = None) -> dict[str, int]:
        out = {s: 0 for s in ("queued", "working", "waiting", "finished", "refused", "cancelled")}
        for tid in self.order:
            t = self.tasks[tid]
            if batch_id and t.batch_id != batch_id:
                continue
            out[t.state] = out.get(t.state, 0) + 1
        return out

    def submit(
        self,
        raw_tasks: list[dict[str, Any]],
        *,
        limit: int | None = None,
        default_model: str = "",
    ) -> tuple[str, list[BatchTask], list[BatchTask]]:
        """Submit a batch of independent assignments.

        Returns (batch_id, accepted_and_refused_tasks, newly_promoted_working_tasks).
        """
        if not isinstance(raw_tasks, list) or not raw_tasks:
            raise ValueError("submit requires a non-empty tasks list.")
        # No count of tasks per batch: those over the AI's running limit wait their turn (effective_capacity); the one
        # limit is the 1024 child agents (owner, 2026-12-20: "There is only one limit, 1024 max child agents.").

        # Submitting a fresh batch clears a prior /stop latch if the parent is running a new turn.
        self.stopped = False
        if limit is not None:
            if not isinstance(limit, int) or isinstance(limit, bool) or limit < 1:
                raise ValueError("limit must be a positive integer.")
            self.limit = min(limit, self.max_subagents)

        self._batch_seq += 1
        batch_id = f"b{self._batch_seq}"
        now = self._clock()
        submitted: list[BatchTask] = []

        for idx, item in enumerate(raw_tasks, start=1):
            if not isinstance(item, dict):
                self._task_seq += 1
                tid = f"{batch_id}-t{idx}"
                t = BatchTask(
                    id=tid,
                    batch_id=batch_id,
                    label=tid,
                    prompt="",
                    state="refused",
                    reason="task entry is not an object",
                    next_step="pass an object with at least a non-empty prompt string",
                    created_at=now,
                    finished_at=now,
                )
                self.tasks[tid] = t
                self.order.append(tid)
                submitted.append(t)
                continue

            raw_id = item.get("id")
            if raw_id is not None and (not isinstance(raw_id, str) or not raw_id.strip()):
                self._task_seq += 1
                tid = f"{batch_id}-t{idx}"
                t = BatchTask(
                    id=tid,
                    batch_id=batch_id,
                    label=str(item.get("label") or tid),
                    prompt="",
                    state="refused",
                    reason="invalid task id",
                    next_step="omit id or pass a non-empty string id",
                    created_at=now,
                    finished_at=now,
                )
                self.tasks[tid] = t
                self.order.append(tid)
                submitted.append(t)
                continue

            tid = raw_id.strip() if isinstance(raw_id, str) else f"{batch_id}-t{idx}"
            prompt = item.get("prompt")
            label = item.get("label")
            label_s = label.strip()[:120] if isinstance(label, str) and label.strip() else tid
            placement = item.get("host") or item.get("placement") or "local"
            placement_s = placement.strip()[:64] if isinstance(placement, str) and placement.strip() else "local"
            model = item.get("model")
            model_s = model.strip()[:80] if isinstance(model, str) and model.strip() else default_model
            effort = item.get("effort")
            effort_s = effort.strip() if isinstance(effort, str) else ""

            if tid in self.tasks:
                existing = self.tasks[tid]
                refused = BatchTask(
                    id=f"{tid}#dup-{self._batch_seq}-{idx}",
                    batch_id=batch_id,
                    label=label_s,
                    prompt="",
                    placement=placement_s,
                    model=model_s,
                    state="refused",
                    reason=f"duplicate task id '{tid}' already exists (state={existing.state})",
                    next_step=f"use a distinct id or inspect '{tid}' with action=status",
                    created_at=now,
                    finished_at=now,
                )
                self.tasks[refused.id] = refused
                self.order.append(refused.id)
                submitted.append(refused)
                continue

            if effort_s and not _EFFORT.fullmatch(effort_s):
                t = BatchTask(
                    id=tid,
                    batch_id=batch_id,
                    label=label_s,
                    prompt="",
                    placement=placement_s,
                    model=model_s,
                    state="refused",
                    reason=f"effort {effort_s[:16]!r} is not an effort level",
                    next_step="give an effort the model offers (low, medium, high, ...), or none for medium",
                    created_at=now,
                    finished_at=now,
                )
                self.tasks[tid] = t
                self.order.append(tid)
                submitted.append(t)
                continue

            if not isinstance(prompt, str) or not prompt.strip():
                t = BatchTask(
                    id=tid,
                    batch_id=batch_id,
                    label=label_s,
                    prompt="",
                    placement=placement_s,
                    model=model_s,
                    state="refused",
                    reason="missing or empty prompt",
                    next_step="provide a non-empty prompt for this task",
                    created_at=now,
                    finished_at=now,
                )
                self.tasks[tid] = t
                self.order.append(tid)
                submitted.append(t)
                continue

            t = BatchTask(
                id=tid,
                batch_id=batch_id,
                label=label_s,
                prompt=prompt.strip(),
                placement=placement_s,
                model=model_s,
                effort=effort_s,
                state="queued",
                reason="queued for dispatch",
                next_step="automatic refill will start it when a slot opens",
                created_at=now,
            )
            self.tasks[tid] = t
            self.order.append(tid)
            self.queue.append(tid)
            submitted.append(t)

        promoted = self.refill()
        return batch_id, submitted, promoted

    def refill(self) -> list[BatchTask]:
        """Promote queued tasks to working up to effective_capacity(), unless stopped."""
        if self.stopped:
            return []
        promoted: list[BatchTask] = []
        cap = self.effective_capacity()
        now = self._clock()
        while self.queue and self.active_count() < cap:
            tid = self.queue.popleft()
            t = self.tasks.get(tid)
            if t is None or t.state != "queued":
                continue
            t.state = "working"
            t.reason = ""
            t.next_step = ""
            t.started_at = now
            if self.first_started_at is None:
                self.first_started_at = now
            promoted.append(t)

        # Update queued reasons so callers always see why queued tasks are waiting.
        active = self.active_count()
        for tid in self.queue:
            t = self.tasks.get(tid)
            if t is not None and t.state == "queued":
                t.reason = f"at concurrency limit ({active}/{cap})"
                t.next_step = "queued for automatic refill as running children finish"
        return promoted

    def mark_waiting(self, task_id: str, reason: str, next_step: str = "") -> None:
        t = self.tasks.get(task_id)
        if t is None or t.state in TERMINAL_STATES:
            return
        t.state = "waiting"
        t.reason = reason
        t.next_step = next_step or "waiting for external response or tool call to finish"

    def mark_working(self, task_id: str) -> None:
        t = self.tasks.get(task_id)
        if t is None or t.state in TERMINAL_STATES:
            return
        t.state = "working"
        t.reason = ""
        t.next_step = ""

    def complete(self, task_id: str, result: str) -> list[BatchTask]:
        t = self.tasks.get(task_id)
        if t is None or t.state in TERMINAL_STATES:
            return []
        t.state = "finished"
        t.reason = ""
        t.next_step = ""
        text = (result or "").strip()
        if len(text) > MAX_RESULT_CHARS:
            text = text[:MAX_RESULT_CHARS] + "\n...[truncated]"
        t.result = text
        t.finished_at = self._clock()
        return self.refill()

    def refuse(self, task_id: str, reason: str, next_step: str = "") -> list[BatchTask]:
        t = self.tasks.get(task_id)
        if t is None or t.state in TERMINAL_STATES:
            return []
        t.state = "refused"
        t.reason = reason
        t.next_step = next_step or "fix the failure cause and resubmit with a new id"
        t.finished_at = self._clock()
        return self.refill()

    def cancel(self, *, task_id: str | None = None, batch_id: str | None = None, reason: str = "cancelled by parent") -> list[str]:
        """Cancel matching queued/active tasks; preserves finished results. Returns IDs of active tasks to terminate."""
        to_terminate: list[str] = []
        now = self._clock()
        for tid in self.order:
            t = self.tasks[tid]
            if task_id and t.id != task_id:
                continue
            if batch_id and t.batch_id != batch_id:
                continue
            if t.state in TERMINAL_STATES:
                continue
            if t.state in ACTIVE_STATES:
                to_terminate.append(tid)
            t.state = "cancelled"
            t.reason = reason
            t.next_step = "resubmit with a new id if still needed"
            t.finished_at = now
        self.queue = deque(tid for tid in self.queue if self.tasks[tid].state == "queued")
        self.refill()
        return to_terminate

    def stop(self, reason: str = STOPPED_BY_USER) -> list[str]:
        """Respect /stop: block refill, cancel all queued and active tasks, preserve completed results."""
        self.stopped = True
        return self.cancel(reason=reason)

    def reconcile_clear(self, reason: str = CONVERSATION_CLEARED) -> list[str]:
        """Reconcile outstanding work (a conversation clear, or the turn's host ending: `reason` says which) without
        duplicates or stale active counts."""
        to_terminate = self.cancel(reason=reason)
        self.stopped = False
        return to_terminate

    def to_record(self, conversation: str) -> dict[str, Any]:
        """The ledger's record of this state (save_ledger): every task but its prompt, the sequences, the limit and the
        stop latch. Times are the clock's, with the clock's reading at the save, so a later process keeps durations."""
        return {
            "format": LEDGER_FORMAT,
            "version": LEDGER_VERSION,
            "conversation": conversation,
            "saved_at": self._clock(),
            "batch_seq": self._batch_seq,
            "task_seq": self._task_seq,
            "limit": self.limit,
            "stopped": self.stopped,
            "first_started_at": self.first_started_at,
            "tasks": [
                {
                    "id": t.id, "batch_id": t.batch_id, "label": t.label, "placement": t.placement, "model": t.model,
                    "effort": t.effort, "state": t.state, "reason": t.reason, "next_step": t.next_step, "result": t.result,
                    "created_at": t.created_at, "started_at": t.started_at, "finished_at": t.finished_at,
                }
                for t in (self.tasks[tid] for tid in self.order)
            ],
        }

    def restore(self, record: dict[str, Any]) -> list[BatchTask]:
        """Takes the state a ledger record (load_ledger, already checked) holds, after a driver restart: every task the
        old driver had keeps its id, state, result and reason, and one it had queued or running, whose child process
        ended with it, is cancelled as lost with that reason. The batch sequence goes on from the record's, so no id is
        given twice. Returns the tasks found lost while running (their children: GrokBatchRunner sweeps any left)."""
        shift = self._clock() - record["saved_at"]

        def moved(at: float | None) -> float | None:
            return None if at is None else at + shift

        self.tasks, self.order, self.queue = {}, [], deque()
        self._batch_seq = max(self._batch_seq, record["batch_seq"])
        self._task_seq = max(self._task_seq, record["task_seq"])
        self.limit = min(record["limit"], self.max_subagents)
        self.stopped = record["stopped"]
        self.first_started_at = moved(record["first_started_at"])
        now = self._clock()
        lost, running = 0, []
        for item in record["tasks"]:
            t = BatchTask(
                id=item["id"], batch_id=item["batch_id"], label=item["label"], prompt="", placement=item["placement"],
                model=item["model"], effort=item["effort"] if isinstance(item.get("effort"), str) else "",
                state=item["state"], reason=item["reason"], next_step=item["next_step"],
                result=item["result"], created_at=moved(item["created_at"]), started_at=moved(item["started_at"]),
                finished_at=moved(item["finished_at"]),
            )
            if t.state not in TERMINAL_STATES:
                if t.state in ACTIVE_STATES:
                    running.append(t)
                t.reason = LOST_RUNNING if t.state in ACTIVE_STATES else LOST_QUEUED
                t.state = "cancelled"
                t.next_step = LOST_NEXT
                t.finished_at = now
                lost += 1
            self.tasks[t.id] = t
            self.order.append(t.id)
        if self.order:
            self.restart_note = (f"Driver restart: {len(self.order)} tasks restored from the saved ledger; {lost} of them "
                                 f"were queued or running and are lost (cancelled, reason lost: ...)")
            self.restart_health = f"restored after a driver restart ({lost} lost)"
        return running

    def unread(self, why: str) -> None:
        """The conversation's ledger exists but was not read (load_ledger refused it): said, never a crash."""
        self.restart_note = (f"Driver restart: the saved batch ledger was not read ({why}); tasks submitted before the "
                             f"restart are not known")
        self.restart_health = "saved ledger not read"

    def throughput_per_min(self) -> float | None:
        done = [self.tasks[tid] for tid in self.order if self.tasks[tid].state == "finished" and self.tasks[tid].finished_at is not None]
        if not done or self.first_started_at is None:
            return None
        elapsed = max(0.001, self._clock() - self.first_started_at)
        return len(done) * 60.0 / elapsed

    def format_status(
        self,
        *,
        batch_id: str | None = None,
        task_id: str | None = None,
        include_results: bool = False,
        max_lines: int = 80,
    ) -> str:
        c = self.counts(batch_id=batch_id)
        active = c["working"] + c["waiting"]
        cap = self.effective_capacity()
        lines = [
            f"Supported depth: {SUPPORTED_DEPTH} (flat batch dispatch; nexus-worker children cannot spawn children)",
            f"Effective capacity: {active}/{cap} batch active (configured ceiling {self.max_subagents}, native {self.native_running}, batch limit {self.limit})",
            f"Counts: queued={c['queued']} working={c['working']} waiting={c['waiting']} finished={c['finished']} refused={c['refused']} cancelled={c['cancelled']}",
            f"Remote shell jobs: {self.remote_shell_jobs} (tracked separately from child sessions)",
        ]
        rate = self.throughput_per_min()
        if rate is not None:
            lines.append(f"Throughput: {c['finished']} finished ({rate:.1f}/min)")
        if self.stopped:
            lines.append("State: stopped (refill halted; completed results preserved)")
        lines.extend(self._ledger_lines())

        matching = [
            self.tasks[tid]
            for tid in self.order
            if (not batch_id or self.tasks[tid].batch_id == batch_id)
            and (not task_id or self.tasks[tid].id == task_id)
        ]
        if not matching:
            lines.append("Tasks: none")
            return "\n".join(lines)

        shown = matching[:max_lines]
        for t in shown:
            parts = [f"- {t.id} [{t.state}] batch={t.batch_id} placement={t.placement} label={t.label!r}"]
            if t.started_at is not None and t.finished_at is not None:
                parts.append(f"({t.finished_at - t.started_at:.1f}s)")
            if t.reason:
                parts.append(f"reason={t.reason}")
            if t.next_step:
                parts.append(f"next={t.next_step}")
            lines.append(" ".join(parts))
            if include_results and t.state == "finished" and t.result:
                preview = t.result if len(t.result) <= 400 else t.result[:400] + "..."
                lines.append(f"  result: {preview}")
        if len(matching) > len(shown):
            lines.append(f"... ({len(matching) - len(shown)} more tasks omitted; filter by batch_id or task_id)")
        return "\n".join(lines)

    def format_results(self, *, batch_id: str | None = None, task_id: str | None = None) -> str:
        matching = [
            self.tasks[tid]
            for tid in self.order
            if (not batch_id or self.tasks[tid].batch_id == batch_id)
            and (not task_id or self.tasks[tid].id == task_id)
        ]
        finished = [t for t in matching if t.state == "finished"]
        pending = [t for t in matching if t.state in ("queued", "working", "waiting")]
        failed = [t for t in matching if t.state in ("refused", "cancelled")]
        lines = [
            f"Completed results: {len(finished)} finished, {len(pending)} still active/queued, {len(failed)} refused/cancelled",
            f"Remote shell jobs: {self.remote_shell_jobs} (separate)",
            *self._ledger_lines(),
        ]
        for t in finished:
            lines.append(f"=== {t.id} ({t.label}) [placement={t.placement}] ===")
            lines.append(t.result or "(empty output)")
        for t in failed:
            lines.append(f"=== {t.id} ({t.label}) [{t.state}] reason={t.reason}; next={t.next_step} ===")
        return "\n".join(lines)

    def health_line(self) -> str:
        c = self.counts()
        active = c["working"] + c["waiting"]
        cap = self.effective_capacity()
        parts = [
            f"depth {SUPPORTED_DEPTH}",
            f"batch {active}/{cap} active (queued {c['queued']}, finished {c['finished']}, refused {c['refused']})",
            f"remote shell jobs {self.remote_shell_jobs}",
        ]
        if self.restart_health:
            parts.append(self.restart_health)
        if self.save_problem:
            parts.append("ledger not saved")
        return "Grok batch: " + "; ".join(parts) + "."

    def _ledger_lines(self) -> list[str]:
        lines = [self.restart_note] if self.restart_note else []
        if self.save_problem:
            lines.append(f"Ledger: not saved ({self.save_problem}); a driver restart would lose this batch state")
        return lines


class LedgerUnread(Exception):
    """A conversation's ledger that is there but is not the driver's own private file, or not one it wrote: its
    message says which, for the AI (GrokBatchState.unread)."""


def ledger_name(conversation: str) -> str:
    if not isinstance(conversation, str) or not _CONVERSATION.fullmatch(conversation):
        raise ValueError("invalid conversation id for the batch ledger")
    return conversation + ".json"


def _ledger_dir(home: Path, *, create: bool) -> int | None:
    """The ledger directory, opened with no link followed, and only when it is the driver's own and private (0700);
    None when it is not there and `create` is false."""
    parent = os.open(home, _DIRECTORY)
    try:
        if create:
            try:
                os.mkdir(LEDGER_DIR, 0o700, dir_fd=parent)
            except FileExistsError:
                pass
        try:
            fd = os.open(LEDGER_DIR, _DIRECTORY, dir_fd=parent)
        except FileNotFoundError:
            return None
        except OSError as err:
            raise LedgerUnread(f"its directory {LEDGER_DIR} is not a directory of the driver's own") from err
    finally:
        os.close(parent)
    info = os.fstat(fd)
    if not stat.S_ISDIR(info.st_mode) or info.st_uid != os.getuid() or info.st_mode & 0o077:
        os.close(fd)
        raise LedgerUnread(f"its directory {LEDGER_DIR} is not the driver's own private directory")
    return fd


def save_ledger(home: Path, record: dict[str, Any]) -> None:
    """Writes the ledger of record's conversation: a new 0600 file beside it, then renamed over it, so a reader (the
    next driver) sees the old ledger or the new one whole."""
    name = ledger_name(record["conversation"])
    data = json.dumps(record, separators=(",", ":")).encode("utf-8")
    fd = _ledger_dir(home, create=True)
    assert fd is not None
    tmp = ".nexus-" + secrets.token_hex(12)
    try:
        writer = os.open(tmp, os.O_CREAT | os.O_EXCL | os.O_WRONLY | os.O_NOFOLLOW, 0o600, dir_fd=fd)
        with os.fdopen(writer, "wb") as stream:
            os.fchmod(writer, 0o600)
            stream.write(data)
            stream.flush()
            os.fsync(writer)
        os.replace(tmp, name, src_dir_fd=fd, dst_dir_fd=fd)
    finally:
        try:
            os.unlink(tmp, dir_fd=fd)
        except FileNotFoundError:
            pass
        os.close(fd)


_TASK_TEXT = ("id", "batch_id", "label", "placement", "model", "state", "reason", "next_step", "result")
_TASK_TIMES = ("created_at", "started_at", "finished_at")


def _number(value: Any, *, optional: bool = False) -> bool:
    if value is None:
        return optional
    return isinstance(value, (int, float)) and not isinstance(value, bool) and value == value and abs(value) < 1e15


def _checked(record: Any, conversation: str) -> dict[str, Any]:
    if not isinstance(record, dict) or record.get("format") != LEDGER_FORMAT:
        raise LedgerUnread("not a batch ledger the driver wrote")
    if record.get("version") != LEDGER_VERSION:
        raise LedgerUnread(f"a ledger of version {record.get('version')!r}, which this driver does not read")
    if record.get("conversation") != conversation:
        raise LedgerUnread("a ledger of another conversation")
    for key in ("batch_seq", "task_seq", "limit"):
        if not isinstance(record.get(key), int) or isinstance(record.get(key), bool) or record[key] < 0:
            raise LedgerUnread(f"a malformed ledger ({key})")
    if record["limit"] < 1 or not isinstance(record.get("stopped"), bool) or not _number(record.get("saved_at")) \
            or not _number(record.get("first_started_at"), optional=True) or not isinstance(record.get("tasks"), list):
        raise LedgerUnread("a malformed ledger")
    seen = set()
    for item in record["tasks"]:
        if (not isinstance(item, dict) or any(not isinstance(item.get(k), str) for k in _TASK_TEXT)
                or item["state"] not in STATES or item["id"] in seen or not _number(item.get("created_at"))
                or any(not _number(item.get(k), optional=True) for k in _TASK_TIMES[1:])):
            raise LedgerUnread("a malformed ledger (a task)")
        seen.add(item["id"])
    return record


def load_ledger(home: Path, conversation: str) -> dict[str, Any] | None:
    """The conversation's ledger, checked, or None when there is none. A file that is not the driver's own private
    one (a link, not a regular file, another owner, a mode other than 0600, more than one name), or not a ledger it
    wrote for this conversation, raises LedgerUnread: it is never read, and never a crash."""
    name = ledger_name(conversation)
    fd = _ledger_dir(home, create=False)
    if fd is None:
        return None
    try:
        try:
            reader = os.open(name, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK, dir_fd=fd)
        except FileNotFoundError:
            return None
        except OSError as err:
            raise LedgerUnread("not a file of the driver's own (a link)") from err
    finally:
        os.close(fd)
    with os.fdopen(reader, "rb") as stream:
        info = os.fstat(reader)
        if not stat.S_ISREG(info.st_mode) or info.st_uid != os.getuid() or info.st_nlink != 1:
            raise LedgerUnread("not a file of the driver's own")
        if stat.S_IMODE(info.st_mode) != 0o600:
            raise LedgerUnread(f"its mode is {stat.S_IMODE(info.st_mode):04o}, not the driver's private 0600")
        data = stream.read(LEDGER_MAX_BYTES + 1)
    if len(data) > LEDGER_MAX_BYTES:
        raise LedgerUnread("larger than a ledger the driver writes")
    try:
        record = json.loads(data)
    except ValueError as err:
        raise LedgerUnread("not a batch ledger the driver wrote (not JSON)") from err
    return _checked(record, conversation)


def orphaned_workers(rows: list[tuple[int, int, int, str]], marker: str) -> list[int]:
    """The process groups of Grok nexus-worker children (`marker`: their agent profile's path, on their command line)
    whose parent is no longer a nexus driver: a worker is started in a group of its own (start_new_session), led by the
    process the driver started, so a driver that dies (SIGKILL) leaves it running on, its parent then init, launchd or a
    subreaper. A worker whose parent is a live driver (this one, another tab's) is that driver's, never touched."""
    commands = {pid: command for pid, _, _, command in rows}
    groups = []
    for pid, ppid, pgid, command in rows:
        if pid != pgid or f"--agent-profile {marker}" not in command:
            continue
        if "nexus_rpc.driver" in commands.get(ppid, ""):
            continue
        groups.append(pgid)
    return groups


def end_orphaned_workers(home: Path) -> int:
    """Ends (SIGKILL to the group) every nexus-worker child of this account the old driver left running
    (orphaned_workers), and returns how many groups it ended. Run when a restored ledger had tasks running."""
    marker = str(Path(home).resolve() / ".grok" / "agents" / (grok_account.WORKER + ".md"))
    try:
        out = subprocess.run(["/bin/ps", "-axo", "pid=,ppid=,pgid=,command="], capture_output=True, text=True,
                             timeout=5, check=False).stdout
    except (OSError, subprocess.SubprocessError) as err:
        print(f"nexus-rpc-driver: grok batch: no process table read for left workers: {err}", file=sys.stderr,
              flush=True)
        return 0
    rows = []
    for line in out.splitlines():
        fields = line.split(None, 3)
        if len(fields) == 4 and all(f.isdigit() for f in fields[:3]):
            rows.append((int(fields[0]), int(fields[1]), int(fields[2]), fields[3]))
    ended = 0
    for pgid in orphaned_workers(rows, marker):
        try:
            os.killpg(pgid, signal.SIGKILL)
            ended += 1
        except (ProcessLookupError, PermissionError):
            pass
    if ended:
        print(f"nexus-rpc-driver: grok batch: ended {ended} worker(s) a previous driver left running", file=sys.stderr,
              flush=True)
    return ended


def refused_tool(params: dict[str, Any], outcome: dict[str, Any]) -> str | None:
    """The name of the call a permission outcome refused (use_tool's tool_name, else the tool's), None if allowed."""
    options = {o.get("optionId"): o.get("kind") for o in params.get("options") or [] if isinstance(o, dict)}
    if outcome.get("outcome") == "selected" and options.get(outcome.get("optionId")) == "allow_once":
        return None
    call = params.get("toolCall") if isinstance(params.get("toolCall"), dict) else {}
    raw = call.get("rawInput") if isinstance(call.get("rawInput"), dict) else {}
    meta = call.get("_meta") if isinstance(call.get("_meta"), dict) else {}
    tool = meta.get("x.ai/tool") if isinstance(meta.get("x.ai/tool"), dict) else {}
    name = raw.get("tool_name") or call.get("name") or tool.get("name") or call.get("title") or "an unnamed tool"
    return re.sub(r"\s+", " ", str(name))[:120]


def served_now(served: set[str] | frozenset[str] | Callable[[], set[str]]) -> set[str]:
    """The tools a worker starting now may call: a bound callable's answer now, else the bound set."""
    return set(served() if callable(served) else served)


def stopped_reason(stop: Any, ran: int, refused: list[str], said: str) -> str:
    """Why a worker whose turn Grok ended other than end_turn is refused: the stop, the tool calls it ran, those nexus
    refused it, and its last words."""
    parts = [f"{WORKER_STOPPED}: {stop if isinstance(stop, str) else 'no stopReason'} after {ran} tool call(s) ran"]
    if refused:
        parts.append(f"nexus refused {', '.join(dict.fromkeys(refused))}")
    if said:
        parts.append(f"its last words: {said[-300:]}")
    return "; ".join(parts)


async def _run_grok_worker_acp(
    task: BatchTask,
    *,
    binary: str,
    home: Path,
    cwd: str,
    project_socket: str | None,
    served_tools: set[str],
    model: str | None,
    timeout_seconds: float | None,
    on_waiting: Callable[[str, str], None] | None = None,
    mcp: dict[str, Any] | None = None,
    dial_fd: int | None = None,
) -> str:
    """Launch one walled Grok nexus-worker ACP child process and run a single prompt to completion. It reaches the
    parent's project tools as the parent's harness does: `mcp`, the parent's command for them (Turn.mcp_spec: nc on
    the socket, or nexus-sandbox dial in a Linux wall), and in a Linux wall `dial_fd`, the parent's dial descriptor
    (dial.py), passed to the worker as it is to the parent."""
    from . import project_tools

    if project_socket and mcp is None:
        mcp = mcp_spec(project_socket)
    cmd = grok_account.worker_command(binary, home, cwd, project_socket=project_socket, dial_fd=dial_fd)
    env = process_env("grok", home)
    proc = await asyncio.create_subprocess_exec(
        *walled(cmd, env),
        env=env,
        cwd=str(home / "room"),
        pass_fds=(dial_fd,) if dial_fd is not None and project_socket else (),
        stdin=asyncio.subprocess.PIPE,
        stdout=asyncio.subprocess.PIPE,
        stderr=asyncio.subprocess.DEVNULL,
        start_new_session=True,
        umask=0o077,
        limit=8 << 20,
    )
    req_id = 0
    pending: dict[int, asyncio.Future[dict[str, Any]]] = {}
    chunks: list[str] = []
    child_sid: str | None = None
    # The tool calls the worker ran to completion, and the calls the driver refused it, by name.
    ran = 0
    refused: list[str] = []

    def send(msg: dict[str, Any]) -> None:
        assert proc.stdin is not None
        proc.stdin.write((json.dumps(msg, separators=(",", ":")) + "\n").encode("utf-8"))

    async def request(method: str, params: dict[str, Any]) -> dict[str, Any]:
        nonlocal req_id
        req_id += 1
        rid = req_id
        fut: asyncio.Future[dict[str, Any]] = asyncio.get_running_loop().create_future()
        pending[rid] = fut
        send({"jsonrpc": "2.0", "id": rid, "method": method, "params": params})
        await proc.stdin.drain()  # type: ignore[union-attr]
        return await fut

    async def reader() -> None:
        nonlocal ran
        assert proc.stdout is not None
        while True:
            raw = await proc.stdout.readline()
            if not raw:
                break
            try:
                msg = json.loads(raw)
            except ValueError:
                continue
            if not isinstance(msg, dict):
                continue
            mid = msg.get("id")
            method = msg.get("method")
            if mid is not None and method is None and mid in pending:
                fut = pending.pop(mid)
                if not fut.done():
                    if "error" in msg:
                        fut.set_exception(RuntimeError(str(msg["error"])))
                    else:
                        fut.set_result(msg.get("result") or {})
                continue
            if method == "session/request_permission" and mid is not None:
                params = msg.get("params") or {}
                outcome = project_tools.permission(params, child_sid, served_tools)
                found = refused_tool(params, outcome)
                if found:
                    refused.append(found)
                send({"jsonrpc": "2.0", "id": mid, "result": {"outcome": outcome}})
                await proc.stdin.drain()  # type: ignore[union-attr]
                continue
            if method == "session/update":
                update = (msg.get("params") or {}).get("update") or {}
                kind = update.get("sessionUpdate")
                if kind == "agent_message_chunk":
                    content = update.get("content")
                    if isinstance(content, dict) and isinstance(content.get("text"), str):
                        chunks.append(content["text"])
                elif kind == "tool_call" and on_waiting is not None:
                    title = update.get("title") or update.get("name") or "tool call"
                    on_waiting(task.id, f"running {title}")
                elif kind == "tool_call_update" and update.get("status") == "completed":
                    ran += 1

        for fut in pending.values():
            if not fut.done():
                fut.set_exception(RuntimeError("grok worker exited before answering"))
        pending.clear()

    read_task = asyncio.create_task(reader())
    try:
        async def drive() -> str:
            nonlocal child_sid
            await request("initialize", {"protocolVersion": 1, "clientCapabilities": {}})
            # The parent's session's constructor (account_runtime.acp_session_params), so the two never drift.
            created = await request("session/new", acp_session_params(str(home / "room"), mcp if project_socket else None))
            child_sid = created.get("sessionId")
            if not isinstance(child_sid, str) or not child_sid:
                raise RuntimeError("grok worker returned no sessionId")
            want_model = task.model or model
            if want_model:
                try:
                    await request("session/set_config_option", {
                        "sessionId": child_sid,
                        "configId": "model",
                        "value": want_model,
                    })
                except Exception:
                    pass
            # The task's own effort; with none, its profile's (grok_account.WORKER: medium). Grok 1.0.88's live option
            # reasoning_effort "applies effort to the current model without changing the model".
            if task.effort:
                try:
                    await request("session/set_config_option", {
                        "sessionId": child_sid,
                        "configId": "reasoning_effort",
                        "value": task.effort,
                    })
                except Exception as err:
                    print(f"nexus-rpc-driver: grok batch: task {task.id}: effort {task.effort} not set, it runs at its"
                          f" type's (medium): {err}", file=sys.stderr, flush=True)
            answer = await request("session/prompt", {
                "sessionId": child_sid,
                "prompt": [{"type": "text", "text": task.prompt}],
            })
            said = "".join(chunks).strip()
            stop = answer.get("stopReason") if isinstance(answer, dict) else None
            if stop != "end_turn":
                raise RuntimeError(stopped_reason(stop, ran, refused, said))
            return said

        return await asyncio.wait_for(drive(), timeout=timeout_seconds)
    except asyncio.CancelledError:
        if child_sid and proc.stdin and not proc.stdin.is_closing():
            try:
                send({"jsonrpc": "2.0", "method": "session/cancel", "params": {"sessionId": child_sid}})
                await proc.stdin.drain()
            except Exception:
                pass
        raise
    finally:
        if proc.returncode is None:
            try:
                os.killpg(proc.pid, signal.SIGTERM)
            except ProcessLookupError:
                pass
            try:
                await asyncio.wait_for(proc.wait(), timeout=2.0)
            except asyncio.TimeoutError:
                try:
                    os.killpg(proc.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                await proc.wait()
        read_task.cancel()
        try:
            await read_task
        except (asyncio.CancelledError, Exception):
            pass


class GrokBatchRunner:
    """Async coordinator wrapping GrokBatchState and launching real or injected worker coroutines."""

    def __init__(
        self,
        *,
        max_subagents: int = 1024,
        executor: Callable[[BatchTask], Awaitable[str]] | None = None,
        on_change: Callable[[], None] | None = None,
        clock: Callable[[], float] = time.monotonic,
        sweep: Callable[[Path], int] | None = end_orphaned_workers,
    ):
        self.state = GrokBatchState(max_subagents=max_subagents, clock=clock)
        self._executor = executor
        self._on_change = on_change
        self._jobs: dict[str, asyncio.Task[None]] = {}
        self._changed = asyncio.Event()
        self._context: dict[str, Any] = {}
        # The ledger this runner writes (attach_ledger): the account's home and the conversation, once known.
        self._ledger_home: Path | None = None
        self._conversation: str | None = None
        self._sweep = sweep
        self.swept: asyncio.Future[int] | None = None

    def bind_context(
        self,
        *,
        binary: str,
        home: Path,
        cwd: str,
        project_socket: str | None,
        served_tools: set[str] | Callable[[], set[str]],
        model: str | None = None,
        timeout_seconds: float | None = DEFAULT_TASK_TIMEOUT_SECONDS,
        mcp: dict[str, Any] | None = None,
        dial_fd: int | None = None,
    ) -> None:
        """`served_tools` may be a callable, read as each worker starts (driver.Turn.run binds one: the tools served
        when the worker runs, never a set read before the host's project was known; 2026-12-17)."""
        self._context = {
            "binary": binary,
            "home": home,
            "cwd": cwd,
            "project_socket": project_socket,
            "mcp": mcp,
            "dial_fd": dial_fd,
            "served_tools": served_tools if callable(served_tools) else frozenset(served_tools),
            "model": model or "",
            "timeout_seconds": timeout_seconds,
        }

    def set_on_change(self, cb: Callable[[], None] | None) -> None:
        self._on_change = cb

    def attach_ledger(self, home: Path | None, conversation: str | None) -> None:
        """Binds the batch to its conversation's ledger under the account's `home` (driver.Turn.run at the host's
        start, Turn.session once the harness names the conversation). A conversation this runner holds no state of
        (a new driver process, or a different conversation) whose ledger exists is restored from it (restore: lost
        what was queued or running, and any worker the old driver left running ended); one with no ledger keeps the
        runner's state, written from now on under it. The same conversation again changes nothing. A ledger that is
        there and not the driver's own is not read, and the batch says so (LedgerUnread)."""
        if home is None or conversation is None or not _CONVERSATION.fullmatch(conversation):
            self._ledger_home, self._conversation = home, None
            return
        if home == self._ledger_home and conversation == self._conversation:
            return
        self._ledger_home, self._conversation = home, conversation
        if self.state.active_count() == 0:
            try:
                record = load_ledger(home, conversation)
            except LedgerUnread as why:
                self.state.unread(str(why))
                print(f"nexus-rpc-driver: grok batch: the ledger of {conversation} was not read: {why}",
                      file=sys.stderr, flush=True)
                record = None
            except OSError as err:
                self.state.unread(f"{type(err).__name__}: {err.strerror or err}")
                record = None
            if record is not None:
                running = self.state.restore(record)
                if running and self._sweep is not None:
                    self._start_sweep(home)
        self._notify()

    def _start_sweep(self, home: Path) -> None:
        try:
            loop = asyncio.get_running_loop()
        except RuntimeError:
            self._sweep(home)
            return
        self.swept = loop.run_in_executor(None, self._sweep, home)

    def _save(self) -> None:
        if self._ledger_home is None or self._conversation is None:
            return
        try:
            save_ledger(self._ledger_home, self.state.to_record(self._conversation))
            self.state.save_problem = ""
        except (OSError, LedgerUnread) as err:
            problem = f"{type(err).__name__}: {err}"
            if problem != self.state.save_problem:
                print(f"nexus-rpc-driver: grok batch: the ledger of {self._conversation} was not saved: {problem}",
                      file=sys.stderr, flush=True)
            self.state.save_problem = problem

    def _waiting(self, task_id: str, why: str) -> None:
        self.state.mark_waiting(task_id, why)
        self._notify()

    def _notify(self) -> None:
        self._save()
        self._changed.set()
        self._changed = asyncio.Event()
        if self._on_change is not None:
            try:
                self._on_change()
            except Exception:
                pass

    def _launch_promoted(self, promoted: list[BatchTask], *, notify: bool = True) -> None:
        for task in promoted:
            if task.id in self._jobs:
                continue
            self._jobs[task.id] = asyncio.create_task(self._run_one(task))
        if promoted and notify:
            self._notify()

    def update_native_running(self, count: int) -> None:
        previous_capacity = self.state.effective_capacity()
        self.state.set_native_running(count)
        if self.state.queue and self.state.effective_capacity() > previous_capacity:
            self._launch_promoted(self.state.refill())

    def _launch_unstarted(self) -> None:
        """A cancel's refill (GrokBatchState.cancel) starts queued tasks in the state: their children start here, so no
        task shows working with no child running it."""
        self._launch_promoted([t for t in self.state.active_tasks() if t.id not in self._jobs])

    async def _run_one(self, task: BatchTask) -> None:
        try:
            if self._executor is not None:
                output = await self._executor(task)
            else:
                ctx = self._context
                if not ctx.get("binary") or not ctx.get("home"):
                    raise RuntimeError("Grok batch worker context is not bound to an active session.")
                output = await _run_grok_worker_acp(
                    task,
                    binary=ctx["binary"],
                    home=ctx["home"],
                    cwd=ctx["cwd"],
                    project_socket=ctx["project_socket"],
                    served_tools=served_now(ctx["served_tools"]),
                    model=ctx.get("model"),
                    timeout_seconds=ctx.get("timeout_seconds", DEFAULT_TASK_TIMEOUT_SECONDS),
                    on_waiting=self._waiting,
                    mcp=ctx.get("mcp"),
                    dial_fd=ctx.get("dial_fd"),
                )
            next_up = self.state.complete(task.id, output)
            self._launch_promoted(next_up, notify=False)
        except asyncio.CancelledError:
            if task.state not in TERMINAL_STATES:
                self.state.cancel(task_id=task.id, reason="cancelled")
                self._launch_unstarted()
        except Exception as exc:
            limit = (self._context or {}).get("timeout_seconds") if self._executor is None else None
            timed_out = isinstance(exc, (asyncio.TimeoutError, TimeoutError))
            why = (f"worker timed out after {limit:g} s (the limit set for each worker), not a failure of its work"
                   if timed_out and limit else f"worker failed: {str(exc) or type(exc).__name__}")
            next_up = self.state.refuse(
                task.id,
                why,
                "inspect the error, check nexus_health, and resubmit with a new id if needed",
            )
            self._launch_promoted(next_up, notify=False)
        finally:
            # Commit the result and any refill together before the new jobs run.
            self._jobs.pop(task.id, None)
            self._notify()

    async def _terminate_ids(self, task_ids: list[str]) -> None:
        tasks = []
        for tid in task_ids:
            job = self._jobs.pop(tid, None)
            if job is not None and not job.done():
                job.cancel()
                tasks.append(job)
        if tasks:
            await asyncio.gather(*tasks, return_exceptions=True)

    async def stop(self, reason: str = STOPPED_BY_USER) -> None:
        ids = self.state.stop(reason=reason)
        await self._terminate_ids(ids)
        self._notify()

    async def reconcile_clear(self, reason: str = CONVERSATION_CLEARED) -> None:
        ids = self.state.reconcile_clear(reason)
        await self._terminate_ids(ids)
        self._notify()

    async def end(self, how: tuple[str, str]) -> None:
        """Ends the children as turn_end or host_end decided: ("stop", reason) or ("clear", reason)."""
        kind, reason = how
        if kind == "stop":
            await self.stop(reason)
        else:
            await self.reconcile_clear(reason)

    async def handle_tool(self, args: dict[str, Any] | None) -> dict[str, Any]:
        """MCP handler for nexus_child_batch."""
        args = args if isinstance(args, dict) else {}
        action = args.get("action")
        if action not in ("submit", "status", "wait", "results", "cancel"):
            return {
                "isError": True,
                "content": [{"type": "text", "text": "Invalid action: expected submit, status, wait, results, or cancel."}],
            }

        batch_id = args.get("batch_id") if isinstance(args.get("batch_id"), str) and args.get("batch_id") else None
        task_id = args.get("task_id") if isinstance(args.get("task_id"), str) and args.get("task_id") else None

        if action == "submit":
            try:
                bid, submitted, promoted = self.state.submit(
                    args.get("tasks"),
                    limit=args.get("limit"),
                    default_model=self._context.get("model", ""),
                )
            except ValueError as exc:
                return {"isError": True, "content": [{"type": "text", "text": str(exc)}]}
            self._launch_promoted(promoted)
            if not promoted:
                self._notify()     # written before the answer: a task the AI was told of is in the ledger
            refused = [t for t in submitted if t.state == "refused"]
            text = f"Submitted batch {bid}: {len(submitted) - len(refused)} accepted, {len(refused)} refused.\n"
            text += self.state.format_status(batch_id=bid)
            return {"isError": False, "content": [{"type": "text", "text": text}]}

        if action == "status":
            include_results = bool(args.get("includeResults", False))
            return {
                "isError": False,
                "content": [{"type": "text", "text": self.state.format_status(
                    batch_id=batch_id, task_id=task_id, include_results=include_results,
                )}],
            }

        if action == "results":
            return {
                "isError": False,
                "content": [{"type": "text", "text": self.state.format_results(batch_id=batch_id, task_id=task_id)}],
            }

        if action == "cancel":
            ids = self.state.cancel(task_id=task_id, batch_id=batch_id)
            await self._terminate_ids(ids)
            self._launch_unstarted()
            self._notify()
            return {
                "isError": False,
                "content": [{"type": "text", "text": f"Cancelled matching tasks ({len(ids)} running stopped).\n"
                             + self.state.format_status(batch_id=batch_id, task_id=task_id)}],
            }

        # action == "wait"
        timeout = args.get("timeoutSeconds")
        wait_s = float(timeout) if isinstance(timeout, (int, float)) and not isinstance(timeout, bool) and timeout > 0 else DEFAULT_WAIT_SECONDS
        wait_all = bool(args.get("all", False))
        deadline = self.state._clock() + wait_s

        def matching_unfinished() -> list[BatchTask]:
            return [
                self.state.tasks[tid]
                for tid in self.state.order
                if (not batch_id or self.state.tasks[tid].batch_id == batch_id)
                and (not task_id or self.state.tasks[tid].id == task_id)
                and self.state.tasks[tid].state in ("queued", "working", "waiting")
            ]

        before_done = self.state.counts(batch_id=batch_id)["finished"]
        while True:
            unfinished = matching_unfinished()
            if not unfinished:
                break
            if not wait_all and self.state.counts(batch_id=batch_id)["finished"] > before_done:
                break
            remaining = deadline - self.state._clock()
            if remaining <= 0:
                break
            ev = self._changed
            try:
                await asyncio.wait_for(ev.wait(), timeout=remaining)
            except asyncio.TimeoutError:
                break

        return {
            "isError": False,
            "content": [{"type": "text", "text": self.state.format_status(
                batch_id=batch_id, task_id=task_id, include_results=True,
            )}],
        }
