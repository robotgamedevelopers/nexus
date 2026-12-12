"""The same native conversation as drivers/claude/test/unit/bus-cases.test.ts. Drive serve
over an in-memory stream through Turn.run and its own project_tools bindings."""
import asyncio
import json
import os
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import MagicMock, patch

import test_driver
from nexus_rpc import backends, driver, project_tools

CORPUS = json.loads((Path(__file__).resolve().parents[2] / "tests/driver/bus_cases.json").read_text())


class BusCases(unittest.IsolatedAsyncioTestCase):
    async def epoch(self, harness, case, resume):
        reader = asyncio.StreamReader()
        prompts, sent, wakes, done = [], [], [], []
        own = case.get("ownWake") if harness in driver.IDLE else None
        first = case["send"]
        completed = asyncio.Event()
        nonces = set()

        def feed(**line):
            reader.feed_data((json.dumps(line) + "\n").encode())

        def emit(kind, **fields):
            if kind == "wake":
                wakes.append(fields["prompt"])
                feed(kind="send", turn=first["turn"] + 1, prompt=fields["prompt"], wake=True)
                return
            if kind == "done":
                self.assertEqual(fields["outcome"], "ok")
                done.append(fields["turn"])
                if len(done) == 1 and "deferred" in case:
                    feed(**case["deferred"])
                elif not own or len(done) == 2:
                    completed.set()
                return
            if kind not in ("bus-send", "bus-query"):
                self.assertNotEqual(kind, "error", fields)
                return
            sent.append((kind, fields))
            feed(kind="bus-result", nonce="0" * 32, receipt="wrong", error="")
            feed(kind="bus-result", nonce=fields["nonce"], receipt=current.get("receipt", ""), error=current["error"])

        current = {}

        async def tools(turn, calls):
            # Keep the production tools/list and tools/call dispatch. Substitute only the
            # connection, so no socket opens and no harness process needs to be started.
            async def connected(reader, writer, respond, link):
                nonlocal current
                listed = await respond({"id": 1, "method": "tools/list"}, None)
                names = [t["name"] for t in listed["result"]["tools"]]
                for name in ("nexus_bus_send", "nexus_bus_status"):
                    self.assertEqual(names.count(name), 1, names)
                for current in calls:
                    tool = current.get("tool", "nexus_bus_send")
                    params = {"name": tool, "arguments": current["args"].copy()}
                    response = await respond({"id": 2, "method": "tools/call", "params": params}, None)
                    self.assertEqual(response["result"], {"isError": bool(current["error"]), "content": [
                        {"type": "text", "text": current["error"] or current["receipt"]}]})
                    if current.get("expect") == "refused":
                        self.assertEqual(sent, [])
                        continue
                    self.assertEqual(len(sent), 1)
                    kind, fields = sent.pop()
                    self.assertEqual(kind, "bus-query" if tool == "nexus_bus_status" else "bus-send")
                    nonce = fields.pop("nonce")
                    self.assertRegex(nonce, r"^[a-f0-9]{32}$")
                    self.assertNotIn(nonce, nonces)
                    nonces.add(nonce)
                    self.assertEqual(fields, {"turn": first["turn"], **current.get("wire", current["args"])})

            # Use the listener installed by Turn.run. Constructing a second tool server
            # here would miss a dropped native_send or query_bus in the driver.
            self.assertEqual(str(turn.project_socket), listen.call_args.args[1])
            with patch.object(project_tools, "serve_connection", connected):
                await listen.call_args.args[0](None, None)
            self.assertFalse(turn.mail)

        async def idle(rpc, turn):
            # A kept harness sends from its own turn on the last session, before wake.
            await tools(turn, [own])
            return "Background task finished."

        async def provider(rpc, turn):
            if turn.wake:
                self.assertEqual(turn.prompt, wakes[0])
                self.assertFalse(turn.peer)
                turn.results.clear()
                return
            self.assertTrue(turn.peer)
            self.assertEqual(turn.harness, harness)
            # Run the actual adapter up to its vendor boundary. Empty terminal responses
            # stand in for the provider's stream; there is no auth, process or clock.
            async def call(method, params, *args, **kwargs):
                acp = harness in ("grok", "antigravity")
                self.assertEqual(method, "session/prompt" if acp else "turn/start")
                self.assertEqual(params["threadId" if harness == "codex" else "sessionId"], turn.sid)
                parts = params["prompt" if acp else "input"]
                prompts.extend(part["text"] for part in parts if part["type"] == "text")
                return {"stopReason": "end_turn"} if acp else {"turn": {"id": "t"}, "turnId": "t"}

            turn.sid = turn.resume or "session-1"
            turn.model = turn.effort = turn.agents = None
            turn.caps = {}
            turn.codex_goal = SimpleNamespace(active=False)
            with patch.object(backends, "codex_turn"), patch.object(backends, "muse_turn"), \
                    patch.object(backends, "antigravity_quota"), patch.object(backends, "uuid7", return_value="c"), \
                    patch.object(turn, "note_acp_step_activity"):
                await backends.PROMPTS[harness](SimpleNamespace(events=[], call=call), turn)
            if turn.number == first["turn"]:
                await tools(turn, case["calls"])
                self.assertEqual(prompts, [first["prompt"]])
                if own:
                    # The provider has a result left to deliver. Turn.run keeps this
                    # host and its actual MCP connection for the next turn.
                    turn.results["child"] = "done"

        async def inline(fn, *args, **kwargs):
            return fn(*args, **kwargs)

        async def no_timer(reply, timeout):
            return await reply

        async def stderr():
            return driver.reach.Tail(), os.open(os.devnull, os.O_WRONLY)

        # Synthetic provider and connection endpoints. Use a conversation without a
        # project shell. No enrollment, helper, socket or vendor process is needed.
        with tempfile.TemporaryDirectory() as tmp, patch.object(project_tools, "SOCKET_ROOT", tmp), \
                patch.object(asyncio, "start_unix_server", return_value=MagicMock()) as listen, \
                patch.object(asyncio, "to_thread", inline), patch.object(asyncio, "wait_for", no_timer), \
                patch.object(driver.reach.Tail, "open", stderr), patch.object(driver, "end_harness"), \
                patch.object(asyncio, "create_subprocess_exec", return_value=SimpleNamespace(returncode=None if own else 0)), \
                patch.dict(driver.IDLE, {harness: idle} if own else {}), \
                patch.multiple(driver, emit=emit, process_env=lambda *a: {}, time=SimpleNamespace(time=lambda: 1),
                               home_for=lambda *a: Path(tmp), enrolled=lambda *a: True, IDLE_GRACE=None,
                               BACKENDS={harness: provider}, PROMPTS={harness: provider}):
            args = SimpleNamespace(harness=harness, binary="fake", account="test", account_home=Path(tmp),
                                   provider=SimpleNamespace(chat_command=lambda binary, *a, **kw: [binary]),
                                   cwd=tmp, project_root=None, no_sandbox=harness == "codex", limit=None,
                                   keep_out=[], instructions="", resume=resume, model=None, effort=None)
            serving = asyncio.create_task(driver.serve(args, reader))
            feed(kind="server", features=CORPUS["features"])
            feed(**first)
            # Bound event-loop handoffs, never wait for wall time.
            for _ in range(500):
                if serving.done() or completed.is_set():
                    break
                await asyncio.sleep(0)
            reader.feed_eof()
            self.assertEqual(await serving, 0)
        self.assertTrue(completed.is_set())
        expected = [first["turn"]]
        if "deferred" in case:
            expected.append(case["deferred"]["turn"])
        if own:
            expected.append(first["turn"] + 1)
        self.assertEqual(done, expected)
        self.assertEqual(prompts, [case[key]["prompt"] for key in ("send", "deferred") if key in case])
        self.assertEqual(wakes, ["Background task finished."] if own else [])
        self.assertFalse(sent)

    async def test_receive_once_and_reply_across_restart(self):
        self.assertCountEqual(CORPUS["harnesses"], ["claude", *test_driver.HARNESSES])
        self.assertCountEqual(CORPUS["ownWakeHarnesses"], ["claude", *driver.IDLE])
        self.assertGreaterEqual(len(CORPUS["epochs"]), 2)
        for harness in test_driver.HARNESSES:
            for i, case in enumerate(CORPUS["epochs"]):
                with self.subTest(harness=harness, epoch=case["name"]):
                    await self.epoch(harness, case, "session-1" if i else None)
