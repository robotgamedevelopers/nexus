"""nexus_ask_secret for every rpc harness (nexus_rpc/secret_tool.py, models/RpcAskSecret.tla): no real time, no
socket, no network; the server's lines are fed to the driver's own loop in process."""
import argparse
import asyncio
import contextlib
import io
import json
import unittest
from pathlib import Path
from types import SimpleNamespace

from test_driver import HARNESSES
from nexus_rpc import backends, driver, project_tools, secret_tool


class Lines:
    """A write(kind, **fields) that keeps what the driver wrote."""

    def __init__(self):
        self.lines = []

    def __call__(self, kind, **fields):
        self.lines.append({"kind": kind, **fields})


def text(result):
    return result["content"][0]["text"]


ASK = {"account": "claude-main", "what": "oauth-token", "why": "The login ended"}


class Listing(unittest.TestCase):
    def test_listed_with_claudes_schema(self):
        names = [t["name"] for t in project_tools.listed_tools(ask_secret=object())]
        self.assertEqual(names, ["nexus_ask_secret"])
        self.assertEqual(project_tools.listed_tools(), [])
        schema = secret_tool.TOOL["inputSchema"]
        self.assertEqual(schema["required"], ["account", "what", "why"])
        self.assertEqual(set(schema["properties"]), {"account", "what", "why"})

    def test_every_harness_serves_it(self):
        # The approval checks of Grok, Antigravity and Muse take the served list (backends.served_methods).
        for harness in HARNESSES:
            turn = SimpleNamespace(harness=harness, asker=secret_tool.Asker(Lines()))
            # Only on a server that takes asks: a driver with no such server runs as it did.
            self.assertNotIn("nexus_ask_secret", backends.served_methods(turn))
            turn.asker.features(["secrets"])
            self.assertIn("nexus_ask_secret", backends.served_methods(turn))


class Asking(unittest.IsolatedAsyncioTestCase):
    def setUp(self):
        self.lines = Lines()
        self.asker = secret_tool.Asker(self.lines)

    async def test_shared_dialog_cases(self):
        # The Claude driver runs these same requests and simulated replies in driver.test.ts.
        path = Path(__file__).resolve().parents[2] / "tests" / "driver" / "ask_secret_cases.json"
        cases = json.loads(path.read_text(encoding="utf-8"))["cases"]
        self.assertTrue(cases)
        for harness in HARNESSES:
            for case in cases:
                with self.subTest(harness=harness, case=case["name"]):
                    lines = Lines()
                    asker = secret_tool.Asker(lines)
                    scenario = case.get("scenario")
                    asker.features([] if scenario == "no-client" else ["secrets"])
                    asker.opened()
                    turn = SimpleNamespace(harness=harness, asker=asker)
                    self.assertEqual("nexus_ask_secret" in backends.served_methods(turn), scenario != "no-client")
                    # Also exercise the local refusal when there is no server feature to advertise.
                    active = asker if scenario == "no-client" else secret_tool.served(turn)
                    pending = asyncio.create_task(active.ask(case["request"]))
                    await asyncio.sleep(0)
                    expected = []
                    if "reply" in case or scenario == "turn-end":
                        expected.append({"kind": "ask-secret", "ask": 1, **case["request"]})
                    self.assertEqual(lines.lines, expected)
                    output = io.StringIO()
                    if scenario == "busy":
                        second = asyncio.create_task(active.ask(case["request"]))
                        await asyncio.sleep(0)
                        self.assertTrue(second.done())
                        result = second.result()
                        asker.answer({"kind": "secret", "ask": 1, **case["reply"]})
                        self.assertEqual(text(await pending), "stored")
                    else:
                        if scenario == "turn-end":
                            asker.closed()
                        elif "reply" in case:
                            with contextlib.redirect_stdout(output), contextlib.redirect_stderr(output):
                                asker.answer({"kind": "secret", "ask": 1, **case["reply"]})
                                await asyncio.sleep(0)
                        await asyncio.sleep(0)
                        self.assertTrue(pending.done())
                        result = pending.result()
                    self.assertEqual(result, {"content": [{"type": "text", "text": case["result"]}], "isError": False})
                    self.assertEqual(lines.lines, expected)
                    if marker := case.get("reply", {}).get("extra"):
                        self.assertNotIn(marker, json.dumps([result, lines.lines, output.getvalue()]))

    async def test_malformed_is_refused_locally(self):
        self.asker.features(["secrets"])
        self.asker.opened()
        for arguments, refusal in [
            ({**ASK, "account": ".hidden"}, secret_tool.MALFORMED_ACCOUNT),
            ({**ASK, "account": "x" * 65}, secret_tool.MALFORMED_ACCOUNT),
            ({**ASK, "account": 3}, secret_tool.MALFORMED_ACCOUNT),
            ({**ASK, "what": "../token"}, secret_tool.MALFORMED_WHAT),
            ({**ASK, "why": "two\nlines"}, secret_tool.MALFORMED_WHY),
            ({**ASK, "why": "a‮b"}, secret_tool.MALFORMED_WHY),
            ({**ASK, "why": "zero​width"}, secret_tool.MALFORMED_WHY),
            ({**ASK, "why": "\ud800"}, secret_tool.MALFORMED_WHY),
            ({**ASK, "why": "é" * 101}, secret_tool.MALFORMED_WHY),
            (None, secret_tool.MALFORMED_ACCOUNT),
        ]:
            self.assertEqual(text(await self.asker.ask(arguments)), refusal)
        self.assertTrue(secret_tool.is_why("é" * 100))   # 200 UTF-8 bytes: the limit, taken
        self.assertEqual(self.lines.lines, [])
        self.assertEqual(self.asker.asks, 0)

    async def test_no_turn_is_cancelled_and_no_feature_is_no_client(self):
        self.asker.features(["secrets"])
        self.assertEqual(text(await self.asker.ask(ASK)), "refused: cancelled")
        self.asker.features(["native-bus"])
        self.asker.opened()
        self.assertEqual(text(await self.asker.ask(ASK)), "refused: no-client")
        self.assertEqual(self.lines.lines, [])

    async def test_round_trip_and_busy(self):
        self.asker.features(["secrets", "native-bus"])
        self.asker.opened()
        first = asyncio.ensure_future(self.asker.ask(ASK))
        await asyncio.sleep(0)
        self.assertEqual(self.lines.lines, [{"kind": "ask-secret", "ask": 1, **ASK}])
        self.assertEqual(text(await self.asker.ask(ASK)), "refused: busy")
        self.asker.answer({"kind": "secret", "ask": 1, "outcome": "stored"})
        result = await first
        self.assertEqual(text(result), "stored")
        self.assertFalse(result["isError"])
        second = asyncio.ensure_future(self.asker.ask(ASK))
        await asyncio.sleep(0)
        self.assertEqual(self.lines.lines[-1]["ask"], 2)
        self.asker.answer({"kind": "secret", "ask": 2, "outcome": "refused", "reason": "timeout"})
        self.assertEqual(text(await second), "refused: timeout")

    async def test_turn_end_cancels_and_a_late_answer_resolves_nothing(self):
        self.asker.features(["secrets"])
        self.asker.opened()
        first = asyncio.ensure_future(self.asker.ask(ASK))
        await asyncio.sleep(0)
        self.asker.closed()
        self.assertEqual(text(await first), "refused: cancelled")
        self.asker.opened()
        second = asyncio.ensure_future(self.asker.ask(ASK))
        await asyncio.sleep(0)
        # The answer to ask 1, dropped at its turn's end, comes now: ask 2 stays open (RpcAskSecret.tla AnswerOwnAsk).
        self.asker.answer({"kind": "secret", "ask": 1, "outcome": "stored"})
        await asyncio.sleep(0)
        self.assertFalse(second.done())
        self.asker.answer({"kind": "secret", "ask": 2, "outcome": "refused", "reason": "cancelled"})
        self.assertEqual(text(await second), "refused: cancelled")
        self.assertEqual([line["ask"] for line in self.lines.lines], [1, 2])

    def test_malformed_answers_are_refused(self):
        for msg in [{"ask": 0, "outcome": "stored"}, {"ask": 1.5, "outcome": "stored"}, {"ask": True, "outcome": "stored"},
                    {"ask": 1, "outcome": "refused"}, {"ask": 1, "outcome": "refused", "reason": ""},
                    {"ask": 1, "outcome": "lost"}]:
            with self.assertRaises(ValueError):
                secret_tool.answer_of(msg)
        self.assertEqual(secret_tool.answer_of({"ask": 3, "outcome": "stored", "reason": "unconfirmed"}), (3, "stored"))


class DriverLoop(unittest.IsolatedAsyncioTestCase):
    """The driver's own loop (driver.serve) reads the server's features and its secret lines into the asker."""

    async def run_serve(self, lines, during=None):
        reader = asyncio.StreamReader()
        args = argparse.Namespace(harness="grok", no_sandbox=False, cwd="/nowhere")
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            serving = asyncio.ensure_future(driver.serve(args, reader))
            for line in lines:
                reader.feed_data((json.dumps(line) + "\n").encode())
                for _ in range(5):
                    await asyncio.sleep(0)
            if during:
                await during(args, reader, out)
            reader.feed_eof()
            code = await serving
        return code, args, [json.loads(line) for line in out.getvalue().splitlines()]

    async def test_secret_line_answers_the_ask(self):
        async def during(args, reader, out):
            self.assertTrue(args.asker.secrets)
            args.asker.opened()
            ask = asyncio.ensure_future(args.asker.ask(ASK))
            for _ in range(5):
                await asyncio.sleep(0)
            self.assertEqual(json.loads(out.getvalue().splitlines()[-1]), {"kind": "ask-secret", "ask": 1, **ASK})
            reader.feed_data(b'{"kind":"secret","ask":1,"outcome":"stored"}\n')
            self.assertEqual(text(await ask), "stored")
        code, _, _ = await self.run_serve([{"kind": "server", "features": ["secrets"]}], during)
        self.assertEqual(code, 0)

    async def test_without_the_feature_no_client(self):
        async def during(args, reader, out):
            args.asker.opened()
            self.assertEqual(text(await args.asker.ask(ASK)), "refused: no-client")
        code, _, written = await self.run_serve([{"kind": "server", "features": ["native-bus"]}], during)
        self.assertEqual((code, written), (0, []))

    async def test_malformed_secret_line_is_a_protocol_error(self):
        code, _, written = await self.run_serve([{"kind": "secret", "ask": 1, "outcome": "refused"}])
        self.assertEqual(code, 1)
        self.assertEqual(written[-1]["kind"], "error")
        self.assertEqual(written[-1]["code"], "protocol")

    async def test_vault_set_round_trip_cancel_and_malformed(self):
        self.asker_cases = []
        async def during(args, reader, out):
            args.asker.opened()
            # Invalid name refused locally without emitting ask-secret.
            self.assertIn("refused: malformed", text(await args.asker.set_vault({"name": "1BAD"})))
            self.assertIn("refused: malformed", text(await args.asker.set_vault({"name": "bad-name"})))
            # Valid name -> stored
            first = asyncio.ensure_future(args.asker.set_vault({"name": "MINIMAX_API_KEY"}))
            for _ in range(5):
                await asyncio.sleep(0)
            self.assertEqual(
                json.loads(out.getvalue().splitlines()[-1]),
                {"kind": "ask-secret", "ask": 1, "account": "", "what": "MINIMAX_API_KEY", "why": "", "vault": True},
            )
            reader.feed_data(b'{"kind":"secret","ask":1,"outcome":"stored"}\n')
            self.assertEqual(text(await first), "stored")
            # Cancelled -> "cancelled" (not "refused: cancelled")
            second = asyncio.ensure_future(args.asker.set_vault({"name": "SECOND_KEY"}))
            for _ in range(5):
                await asyncio.sleep(0)
            reader.feed_data(b'{"kind":"secret","ask":2,"outcome":"refused","reason":"cancelled"}\n')
            self.assertEqual(text(await second), "cancelled")
            # Other refusal -> "refused: <reason>"
            third = asyncio.ensure_future(args.asker.set_vault({"name": "THIRD_KEY"}))
            for _ in range(5):
                await asyncio.sleep(0)
            reader.feed_data(b'{"kind":"secret","ask":3,"outcome":"refused","reason":"no account"}\n')
            self.assertEqual(text(await third), "refused: no account")
        code, _, _ = await self.run_serve([{"kind": "server", "features": ["secrets"]}], during)
        self.assertEqual(code, 0)


if __name__ == "__main__":
    unittest.main()
