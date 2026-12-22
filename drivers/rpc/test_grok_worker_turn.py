"""A Grok child worker's turn is its task's result only when Grok ended it itself, stopReason end_turn
(models/GrokChildBatch.tla ChildEnd). Johnny, 2026-12-17 19:26 ET: 56 of 66 nexus_child_batch
tasks were "finished" in 20-45 s with only the worker's opening plan as their result. Each worker's first use_tool
call (project_shell) was refused by the driver, and Grok 1.0.88 then ended the worker's whole turn: turn_completed
stop_reason "cancelled", cancellationCategory PermissionRejected. The runner never read the stop reason, and the
served tools it checked were read before the host's project was known (no project_shell). Now the tools are read as
each worker starts, and a turn that ends other than end_turn refuses the task with what ended it.

Unit tests: a scripted worker over stand-in pipes (no process, no socket, no network, no clock)."""

import asyncio
import json
import unittest
from pathlib import Path
from unittest import mock

from nexus_rpc import grok_account, grok_batch, project_tools

SOCKET = "/tmp/nexus-test-project.sock"
OPTIONS = [{"optionId": "allow-once", "kind": "allow_once"}, {"optionId": "reject-once", "kind": "reject_once"}]


def update(kind, **fields):
    return {"jsonrpc": "2.0", "method": "session/update",
            "params": {"sessionId": "child-1", "update": {"sessionUpdate": kind, **fields}}}


def say(text):
    return update("agent_message_chunk", content={"type": "text", "text": text})


def call(call_id, tool, status="completed"):
    return [update("tool_call", toolCallId=call_id, _meta={"x.ai/tool": {"name": tool}}),
            update("tool_call_update", toolCallId=call_id, status=status)]


def ask(tool_name):
    """Grok's session/request_permission for a use_tool call, on the worker's own session."""
    return {"jsonrpc": "2.0", "id": 900, "method": "session/request_permission", "params": {
        "sessionId": "child-1", "options": OPTIONS, "toolCall": {
            "toolCallId": "p1", "rawInput": {"variant": "UseTool", "tool_name": tool_name, "tool_input": {}},
            "_meta": {"x.ai/tool": {"name": "use_tool"}}}}}


class ScriptedWorker:
    """Each session/prompt is answered by the next script entry: (lines it writes first, its stopReason)."""

    def __init__(self, turns):
        self.turns = list(turns)
        self.returncode = None
        self.pid = 0
        self.sent = []
        self.out = asyncio.Queue()
        worker = self

        class Stdin:
            def write(self, data):
                for line in data.decode().splitlines():
                    worker.take(json.loads(line))

            async def drain(self):
                await asyncio.sleep(0)

            def is_closing(self):
                return False

        class Stdout:
            async def readline(self):
                return await worker.out.get()

        self.stdin, self.stdout = Stdin(), Stdout()

    def put(self, msg):
        self.out.put_nowait((json.dumps(msg) + "\n").encode())

    def take(self, msg):
        self.sent.append(msg)
        method, rid = msg.get("method"), msg.get("id")
        if method == "session/new":
            self.put({"jsonrpc": "2.0", "id": rid, "result": {"sessionId": "child-1"}})
        elif method == "session/prompt":
            lines, stop = self.turns.pop(0)
            for line in lines:
                self.put(line)
            self.put({"jsonrpc": "2.0", "id": rid, "result": {"stopReason": stop}})
            if not self.turns:
                self.returncode = 0
        elif rid is not None and method is not None:
            self.put({"jsonrpc": "2.0", "id": rid, "result": {}})

    def prompts(self):
        return [m["params"]["prompt"][0]["text"] for m in self.sent if m.get("method") == "session/prompt"]

    def permission_answers(self):
        return [m["result"] for m in self.sent if m.get("id") == 900 and "result" in m]

    async def wait(self):
        return 0


async def run(worker, served=frozenset({project_tools.COMMAND})):
    async def spawn(*argv, **kw):
        return worker

    task = grok_batch.BatchTask(id="t1", batch_id="b1", label="t1", prompt="do the work")
    with (mock.patch.object(grok_account, "worker_command", lambda *a, **k: ["grok-worker"]),
          mock.patch.object(grok_batch, "process_env", lambda *a: {}),
          mock.patch.object(grok_batch, "walled", lambda cmd, env: cmd),
          mock.patch.object(asyncio, "create_subprocess_exec", spawn)):
        return await grok_batch._run_grok_worker_acp(
            task, binary="grok", home=Path("/tmp/nexus-test-home"), cwd="/tmp/nexus-test-work",
            project_socket=SOCKET, served_tools=set(served), model=None, timeout_seconds=30)


class WorkerTurn(unittest.IsolatedAsyncioTestCase):
    async def test_a_turn_grok_ended_itself_is_the_result(self):
        worker = ScriptedWorker([([say("Reading. "), *call("c1", "search_tool"), *call("c2", "use_tool"),
                                   say("Done: wrote the shard.")], "end_turn")])
        self.assertEqual(await run(worker), "Reading. Done: wrote the shard.")

    async def test_a_task_with_no_tool_call_is_still_a_result(self):
        # "Reply with exactly OK" needs no tool: end_turn with nothing run is a result.
        self.assertEqual(await run(ScriptedWorker([([say("OK")], "end_turn")])), "OK")

    async def test_a_cancelled_turn_is_refused_with_why_never_finished(self):
        # 2026-12-17: the plan, search_tool, a use_tool call nexus refused, and Grok cancels the worker's turn.
        worker = ScriptedWorker([([say("First I need the project_shell tool schema."), *call("c1", "search_tool"),
                                   ask("tasks__list")], "cancelled")])
        with self.assertRaises(RuntimeError) as raised:
            await run(worker)
        why = str(raised.exception)
        self.assertTrue(why.startswith("grok worker stopped: cancelled after 1 tool call(s) ran"), why)
        self.assertIn("nexus refused tasks__list", why)
        self.assertIn("project_shell tool schema", why)

    async def test_any_stop_but_end_turn_is_refused(self):
        for stop in ("max_turn_requests", "refusal", None):
            with self.subTest(stop=stop), self.assertRaises(RuntimeError) as raised:
                await run(ScriptedWorker([([say("partial")], stop)]))
            self.assertIn(grok_batch.WORKER_STOPPED, str(raised.exception))

    async def test_project_shell_is_allowed_to_a_worker_bound_before_the_project_was_known(self):
        # The order of 2026-12-17: the driver bound the batch, then set project_enabled. The bound callable reads the
        # served tools as the worker starts, so project_shell is allowed and the worker's turn runs to its end.
        from types import SimpleNamespace
        from nexus_rpc import backends
        turn = SimpleNamespace(harness="grok", project_socket=SOCKET)
        runner = grok_batch.GrokBatchRunner(max_subagents=2, sweep=None)
        runner.bind_context(binary="grok", home=Path("/tmp/nexus-test-home"), cwd="/tmp/nexus-test-work",
                            project_socket=SOCKET,
                            served_tools=lambda: backends.served_methods(turn) - {"nexus_child_batch"})
        self.assertNotIn(project_tools.COMMAND, grok_batch.served_now(runner._context["served_tools"]))
        turn.project_enabled = True     # set after the bind, as Turn.run did
        served = grok_batch.served_now(runner._context["served_tools"])
        self.assertIn(project_tools.COMMAND, served)
        worker = ScriptedWorker([([ask("nexus_project__project_shell"), *call("c1", "use_tool"), say("ran")],
                                  "end_turn")])
        self.assertEqual(await run(worker, served), "ran")
        self.assertEqual(worker.permission_answers(), [{"outcome": {"outcome": "selected", "optionId": "allow-once"}}])
        # The set the old order bound: project_shell refused, and Grok cancels the turn.
        stale = backends.served_methods(SimpleNamespace(harness="grok", project_socket=SOCKET)) - {"nexus_child_batch"}
        self.assertNotIn(project_tools.COMMAND, stale)

    async def test_an_unserved_name_is_refused_and_named_in_the_reason(self):
        # v1.0.x keeps the gate exact: a name this host does not serve is refused, and the reason names it.
        foreign = ask("tasks__list")["params"]
        self.assertEqual(grok_batch.refused_tool(foreign, project_tools.permission(foreign, "child-1", {"project_shell"})),
                         "tasks__list")
        unserved = ask("nexus_project__nexus_board")["params"]
        self.assertEqual(grok_batch.refused_tool(unserved, project_tools.permission(unserved, "child-1", {"project_shell"})),
                         "nexus_project__nexus_board")

    async def test_a_served_tools_bare_name_is_let_through_and_grok_or_other_server_tools_are_refused(self):
        # 2026-12-17: 64 of Johnny's 182 workers were cancelled for use_tool "project_shell" (no nexus_project__ prefix).
        # Grok fails a bare name itself ("not a valid MCP tool name") and the turn goes on; refusing it ended the turn.
        bare = ask("project_shell")["params"]
        self.assertIsNone(grok_batch.refused_tool(bare, project_tools.permission(bare, "child-1", {"project_shell"})))
        # Any other bare name may be one of Grok's own tools (open_page, bash): refused, as is another server's tool.
        for name in ("bash", "search_tool", "open_page", "tasks__list", "other__project_shell"):
            foreign = ask(name)["params"]
            self.assertEqual(grok_batch.refused_tool(foreign, project_tools.permission(foreign, "child-1", {"project_shell"})),
                             name)
        served = ask("nexus_project__project_shell")["params"]
        self.assertIsNone(grok_batch.refused_tool(served, project_tools.permission(served, "child-1", {"project_shell"})))
        # No tools served (no project): nothing is let through, bare or not.
        self.assertEqual(grok_batch.refused_tool(ask("project_shell")["params"],
                                                 project_tools.permission(ask("project_shell")["params"], "child-1", set())),
                         "project_shell")

    async def test_the_runner_refuses_a_stopped_worker_with_its_reason(self):
        async def stopped(task):
            raise RuntimeError(grok_batch.stopped_reason("cancelled", 0, ["nexus_project__project_shell"],
                                                         "First I'll read."))

        runner = grok_batch.GrokBatchRunner(max_subagents=2, executor=stopped, sweep=None)
        await runner.handle_tool({"action": "submit", "tasks": [{"id": "a", "prompt": "x"}]})
        for _ in range(5):
            await asyncio.sleep(0)
        task = runner.state.tasks["a"]
        self.assertEqual(task.state, "refused")
        self.assertIn("worker failed: grok worker stopped: cancelled", task.reason)
        self.assertIn("nexus refused nexus_project__project_shell", task.reason)


if __name__ == "__main__":
    unittest.main()
