"""Grok child-session batch dispatcher and tracker (roadmap t-fn-grok-child-batches).

Grok 1.0.88 enforces a sub-agent depth limit of 1 (nexus-worker children cannot spawn children).
This module provides:
- GrokBatchState: pure state machine tracking batches of independent child assignments,
  effective capacity, FIFO queuing with automatic refill, per-child identity/placement/progress,
  preserved completed results, duplicate/invalid refusals with reasons and next steps,
  cancellation, /stop, and cleared-conversation reconciliation.
- GrokBatchRunner: async executor that launches walled Grok nexus-worker ACP child processes
  (or an injected async runner in unit tests) against the parent's nexus_project MCP socket,
  keeping Turn pips, bus roster, and nexus_health in lockstep.
"""

from __future__ import annotations

import asyncio
import json
import os
import signal
import time
from collections import deque
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Awaitable, Callable

from . import grok_account, served
from .account_runtime import acp_session_params, mcp_spec, process_env, walled

TOOL_NAME = "nexus_child_batch"
SUPPORTED_DEPTH = 1
MAX_BATCH_TASKS = 256
MAX_RESULT_CHARS = 8000
DEFAULT_WAIT_SECONDS = 30.0
DEFAULT_TASK_TIMEOUT_SECONDS = 900.0

STATES = frozenset({"queued", "working", "waiting", "finished", "refused", "cancelled"})
ACTIVE_STATES = frozenset({"working", "waiting"})
TERMINAL_STATES = frozenset({"finished", "refused", "cancelled"})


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
        return [(t.model, "") for t in self.active_tasks()]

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
        if len(raw_tasks) > MAX_BATCH_TASKS:
            raise ValueError(f"submit accepts at most {MAX_BATCH_TASKS} tasks per batch (got {len(raw_tasks)}).")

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

    def stop(self, reason: str = "stopped by user") -> list[str]:
        """Respect /stop: block refill, cancel all queued and active tasks, preserve completed results."""
        self.stopped = True
        return self.cancel(reason=reason)

    def reconcile_clear(self) -> list[str]:
        """Reconcile outstanding work on a conversation clear without duplicates or stale active counts."""
        to_terminate = self.cancel(reason="conversation cleared")
        self.stopped = False
        return to_terminate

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
        return "Grok batch: " + "; ".join(parts) + "."


async def _run_grok_worker_acp(
    task: BatchTask,
    *,
    binary: str,
    home: Path,
    cwd: str,
    project_socket: str | None,
    served_tools: set[str],
    model: str | None,
    timeout_seconds: float,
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
            await request("session/prompt", {
                "sessionId": child_sid,
                "prompt": [{"type": "text", "text": task.prompt}],
            })
            return "".join(chunks).strip()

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
    ):
        self.state = GrokBatchState(max_subagents=max_subagents, clock=clock)
        self._executor = executor
        self._on_change = on_change
        self._jobs: dict[str, asyncio.Task[None]] = {}
        self._changed = asyncio.Event()
        self._context: dict[str, Any] = {}

    def bind_context(
        self,
        *,
        binary: str,
        home: Path,
        cwd: str,
        project_socket: str | None,
        served_tools: set[str],
        model: str | None = None,
        timeout_seconds: float = DEFAULT_TASK_TIMEOUT_SECONDS,
        mcp: dict[str, Any] | None = None,
        dial_fd: int | None = None,
    ) -> None:
        self._context = {
            "binary": binary,
            "home": home,
            "cwd": cwd,
            "project_socket": project_socket,
            "mcp": mcp,
            "dial_fd": dial_fd,
            "served_tools": set(served_tools),
            "model": model or "",
            "timeout_seconds": timeout_seconds,
        }

    def set_on_change(self, cb: Callable[[], None] | None) -> None:
        self._on_change = cb

    def _notify(self) -> None:
        self._changed.set()
        self._changed = asyncio.Event()
        if self._on_change is not None:
            try:
                self._on_change()
            except Exception:
                pass

    def _launch_promoted(self, promoted: list[BatchTask]) -> None:
        for task in promoted:
            if task.id in self._jobs:
                continue
            self._jobs[task.id] = asyncio.create_task(self._run_one(task))
        if promoted:
            self._notify()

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
                    served_tools=ctx["served_tools"],
                    model=ctx.get("model"),
                    timeout_seconds=ctx.get("timeout_seconds", DEFAULT_TASK_TIMEOUT_SECONDS),
                    on_waiting=lambda tid, why: (self.state.mark_waiting(tid, why), self._notify()),
                    mcp=ctx.get("mcp"),
                    dial_fd=ctx.get("dial_fd"),
                )
            next_up = self.state.complete(task.id, output)
            self._launch_promoted(next_up)
        except asyncio.CancelledError:
            if task.state not in TERMINAL_STATES:
                self.state.cancel(task_id=task.id, reason="cancelled")
        except Exception as exc:
            next_up = self.state.refuse(
                task.id,
                f"worker failed: {exc}",
                "inspect the error, check nexus_health, and resubmit with a new id if needed",
            )
            self._launch_promoted(next_up)
        finally:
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

    async def stop(self, reason: str = "stopped by user") -> None:
        ids = self.state.stop(reason=reason)
        await self._terminate_ids(ids)
        self._notify()

    async def reconcile_clear(self) -> None:
        ids = self.state.reconcile_clear()
        await self._terminate_ids(ids)
        self._notify()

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
