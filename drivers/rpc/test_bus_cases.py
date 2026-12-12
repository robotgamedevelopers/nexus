"""The same native conversation as drivers/claude/test/unit/bus-cases.test.ts. Drive serve
over an in-memory server stream. Replace only the harness turn, not the driver's bus protocol."""
import asyncio
import json
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

import test_driver
from nexus_rpc import bus_tool, driver

CORPUS = json.loads((Path(__file__).resolve().parents[2] / "tests/driver/bus_cases.json").read_text())


class BusCases(unittest.IsolatedAsyncioTestCase):
    async def epoch(self, harness, case, resume):
        reader = asyncio.StreamReader()
        args = SimpleNamespace(harness=harness, no_sandbox=False, cwd="/work", resume=resume)
        prompts, sent, answers = [], [], []

        def feed(**line):
            reader.feed_data((json.dumps(line) + "\n").encode())

        def emit(kind, **fields):
            self.assertEqual(kind, "bus-send")
            sent.append(fields)
            call = case["calls"][len(sent) - 1]
            feed(kind="bus-result", nonce="0" * 32, receipt="wrong", error="")
            feed(kind="bus-result", nonce=fields["nonce"], receipt=call["receipt"], error=call["error"])

        async def run(turn):
            self.assertTrue(turn.native_bus)
            self.assertTrue(turn.peer)
            self.assertFalse(turn.wake)  # wake is for a turn initiated by the harness itself
            self.assertEqual(turn.harness, harness)
            prompts.append(turn.prompt)
            for call in case["calls"]:
                answers.append(await turn.send_mail(bus_tool.native_args(call["args"])))
            self.assertFalse(turn.mail)
            return False

        async def no_timer(reply, timeout):
            return await reply

        with patch.object(driver.Turn, "run", run), patch.object(driver, "emit", emit), \
                patch.object(asyncio, "wait_for", no_timer):
            serving = asyncio.create_task(driver.serve(args, reader))
            feed(kind="server", features=["native-bus"])
            feed(**case["send"])
            # Bound the number of event-loop handoffs, never wait for wall time.
            for _ in range(200):
                if serving.done() or len(answers) == len(case["calls"]):
                    break
                await asyncio.sleep(0)
            reader.feed_eof()
            self.assertEqual(await serving, 0)
        self.assertEqual(prompts, [case["send"]["prompt"]])
        self.assertEqual(len({s["nonce"] for s in sent}), len(case["calls"]))
        for call, message, answer in zip(case["calls"], sent, answers, strict=True):
            self.assertRegex(message.pop("nonce"), r"^[a-f0-9]{32}$")
            self.assertEqual(message, {"turn": case["send"]["turn"], **call["args"]})
            self.assertEqual(answer, {"isError": bool(call["error"]), "content": [
                {"type": "text", "text": call["error"] or call["receipt"]}]})

    async def test_receive_once_and_reply_across_restart(self):
        self.assertCountEqual(CORPUS["harnesses"], ["claude", *test_driver.HARNESSES])
        self.assertGreaterEqual(len(CORPUS["epochs"]), 2)
        for harness in test_driver.HARNESSES:
            for i, case in enumerate(CORPUS["epochs"]):
                with self.subTest(harness=harness, epoch=case["name"]):
                    await self.epoch(harness, case, "session-1" if i else None)
