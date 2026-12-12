"""Scripted vendor refusals at the driver boundary. No vendor, network, timer or socket."""
import json
import unittest
from contextlib import nullcontext
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import AsyncMock, Mock, patch

from nexus_rpc import backends, driver


CASES = json.loads((Path(__file__).parent / "fixtures" / "throttle.json").read_text())


class Throttle(unittest.TestCase):
    def fails_as(self, code, operation):
        # These fakes resolve every await inline, without starting a timer or event loop.
        with self.assertRaises(backends.Failure) as result:
            operation.send(None)
        self.assertEqual(result.exception.code, code)
        return result.exception

    def test_provider_limits(self):
        # Grok 1.0.106's four limit kinds, Muse TurnError and the ACP gateway are scripted
        # protocol examples. Only an explicitly reported limit may suppress recovery.
        for case in CASES:
            with self.subTest(case=case["name"]):
                harness, scenario = case["harness"], case["scenario"]
                events = scenario.get("events", [])
                rpc = driver.Rpc(None)
                rpc.write = AsyncMock()
                rpc.read = AsyncMock(side_effect=[*events, {"id": 1, **scenario["response"]}])
                turn = SimpleNamespace(sid="provider-session", harness=harness, agents=Mock(), caps={},
                                       adopt=None, wake=False, model="", session_model="", effort="",
                                       session_effort="", prompt="hello", args=SimpleNamespace(cwd="."),
                                       current_meter=Mock(), emit_meter=Mock(), steered_end=AsyncMock(),
                                       steering=AsyncMock(), child_agents=Mock(), delta=Mock(),
                                       clear_parent_tools=Mock())

                async def prompt():
                    if harness in ("grok", "antigravity"):
                        await backends.acp_prompt(rpc, turn)
                    else:
                        reply = await rpc.call("turn/start", {}, quota_provider=harness)
                        if harness == "muse":
                            await backends.muse_turn(rpc, turn, reply["turnId"], steer=False)

                with patch.object(driver.asyncio, "timeout", return_value=nullcontext()):
                    failure = self.fails_as("rate-limit", prompt())
                self.assertIn("rate limit", str(failure).lower())
                rpc.write.assert_awaited_once()
                turn.delta.assert_not_called()

    def test_provider_fields_and_http_statuses(self):
        for status in (429, 503, 529):
            detail = {"httpConnectionFailed": {"httpStatusCode": status}}
            self.assertTrue(backends.turn_throttle("codex", {"codexErrorInfo": detail}))
        self.assertTrue(backends.turn_throttle("codex", {"codexErrorInfo": "rateLimitExceeded"}))
        self.assertFalse(backends.turn_throttle("grok", {"data": {"kind": "overloaded"}}))
        self.assertFalse(backends.turn_throttle("muse", {"data": {"kind": "service_unavailable"}}))
        self.assertFalse(backends.turn_throttle("antigravity", {"message": "RESOURCE_EXHAUSTED_OTHER"}))
        self.assertTrue(backends.turn_throttle("antigravity", {"code": -32603, "data": "RESOURCE_EXHAUSTED"}))

    def test_mention_of_gateway_status_is_normal_reply_text(self):
        turn = SimpleNamespace(sid="s", harness="antigravity", agents=None, delta=Mock(), clear_parent_tools=Mock())
        update = backends.acp_update(turn)
        text = "RESOURCE_EXHAUSTED is a possible status."
        update("session/update", {"sessionId": "s", "update": {"sessionUpdate": "agent_message_chunk",
                                                                "content": {"type": "text", "text": text}}})
        update.release()
        turn.delta.assert_called_once_with(text)

    def test_muse_quota_and_unrelated_completions(self):
        for error, code in (
            ({"kind": "quota", "quota": {"limitKind": "tierLimit"}}, "usage-limit"),
            ({"kind": "other", "message": "overloaded", "retryable": True}, "harness"),
        ):
            with self.subTest(error=error):
                turn = SimpleNamespace(sid="s", agents=Mock(), child_agents=Mock(), steered_end=AsyncMock())
                rpc = SimpleNamespace(event=AsyncMock(side_effect=[
                    ("turn/completed", {"sessionId": "other", "turnId": "t", "terminal": "failed",
                                        "error": {"kind": "overloaded"}}),
                    ("turn/completed", {"sessionId": "s", "turnId": "t", "terminal": "failed", "error": error}),
                ]))
                self.fails_as(code, backends.muse_turn(rpc, turn, "t", steer=False))
                self.assertEqual(rpc.event.await_count, 2)

    def test_grok_only_the_current_provider_refusal(self):
        update = backends.acp_update(SimpleNamespace(sid="s", harness="grok", agents=None))
        method = "_x.ai/session/prompt_complete"
        update(method, {"sessionId": "other", "errorKind": "rate_limited"})
        update(method, {"sessionId": "s", "errorKind": "unknown", "message": "rate_limited"})
        with self.assertRaises(backends.Failure) as result:
            update(method, {"sessionId": "s", "errorKind": "usage_limit_reached"})
        self.assertEqual(result.exception.code, "usage-limit")
