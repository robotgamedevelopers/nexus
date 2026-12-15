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
        self.assertFalse(backends.turn_throttle("muse", {"code": -32000, "data": {"kind": "overloaded"}}))
        for kind in ("api", "serialization", "idle_timeout", "max_tokens_truncation"):
            self.assertFalse(backends.turn_throttle("grok", {"errorKind": kind}))
        self.assertFalse(backends.turn_throttle("antigravity", {"message": "RESOURCE_EXHAUSTED_OTHER"}))
        self.assertTrue(backends.turn_throttle("antigravity", {"code": -32603, "data": "RESOURCE_EXHAUSTED"}))

    def test_resource_exhausted_is_also_used_for_individual_model_quota(self):
        error = {"code": -32000, "message": "RESOURCE_EXHAUSTED: You have exhausted your quota on this model.",
                 "data": {"reason": "QUOTA_EXHAUSTED"}}
        self.assertFalse(backends.turn_quota("antigravity", error))
        self.assertFalse(backends.turn_throttle("antigravity", error))
        self.assertFalse(backends.turn_throttle("antigravity", {"message": error["message"]}))

    def test_antigravity_quota_reasons_override_the_gateway_status(self):
        for reason in ("GEMINI_ENTERPRISE_USER_QUOTA_EXHAUSTED", "STOP_REASON_QUOTA_EXHAUSTED"):
            with self.subTest(reason=reason):
                self.assertFalse(backends.turn_throttle("antigravity", {
                    "code": -32000, "message": "RESOURCE_EXHAUSTED", "data": {"reason": reason}}))
                self.assertFalse(backends.turn_throttle("antigravity", {
                    "message": "rpc error: code = ResourceExhausted desc = " + reason}))

    def test_mention_of_gateway_status_is_normal_reply_text(self):
        turn = SimpleNamespace(sid="s", harness="antigravity", agents=None, delta=Mock(), clear_parent_tools=Mock())
        update = backends.acp_update(turn)
        text = "RESOURCE_EXHAUSTED is a possible status."
        update("session/update", {"sessionId": "s", "update": {"sessionUpdate": "agent_message_chunk",
                                                                "content": {"type": "text", "text": text}}})
        update.release()
        turn.delta.assert_called_once_with(text)

    def test_muse_uses_only_the_latest_retry_of_this_turn(self):
        def retry(status, sid="s", tid="t"):
            return ("turn/retryScheduled", {"sessionId": sid, "turnId": tid, "errorKind": "opaque",
                                            "httpStatus": status})

        model = {"kind": "modelError", "message": "Request rejected", "retryable": False, "quota": None}
        for retries, error, code in (
            ([], model, "harness"),
            ([retry(429), retry(None)], model, "harness"),
            ([retry(429, sid="other"), retry(503, tid="other")], model, "harness"),
            ([retry(503), retry(500)], model, "harness"),
            ([retry(500), retry(429), retry(500, tid="other")], model, "rate-limit"),
            ([retry(529)], {**model, "quota": {"limitKind": "tierLimit"}}, "usage-limit"),
        ):
            with self.subTest(retries=retries, error=error):
                turn = SimpleNamespace(sid="s", agents=Mock(), child_agents=Mock(), steered_end=AsyncMock())
                rpc = SimpleNamespace(event=AsyncMock(side_effect=[
                    *retries,
                    ("turn/completed", {"sessionId": "s", "turnId": "t", "terminal": "failed", "error": error}),
                ]))
                self.fails_as(code, backends.muse_turn(rpc, turn, "t", steer=False))
                self.assertEqual(rpc.event.await_count, len(retries) + 1)

    @staticmethod
    def muse_item(method, tid="t"):
        return (method, {"sessionId": "s", "item": {"itemId": "i", "turnId": tid,
                                                    "kind": "agentMessage", "text": "partial"}})

    def muse_progress(self, *progress, before=(), expected="harness", message="400 context too long"):
        turn = SimpleNamespace(sid="s", agents=Mock(), child_agents=Mock(), steered_end=AsyncMock(),
                               block=Mock(), tokens=Mock(), current_meter=Mock())
        rpc = SimpleNamespace(event=AsyncMock(side_effect=[
            *before,
            ("turn/retryScheduled", {"sessionId": "s", "turnId": "t", "errorKind": "opaque", "httpStatus": 429}),
            *progress,
            ("turn/completed", {"sessionId": "s", "turnId": "t", "terminal": "failed",
                                "error": {"kind": "modelError", "message": message,
                                          "retryable": False, "quota": None}}),
        ]))
        self.fails_as(expected, backends.muse_turn(rpc, turn, "t", steer=False))
        self.assertEqual(rpc.event.await_count, len(before) + len(progress) + 2)

    def test_muse_started_clears_retry(self):
        self.muse_progress(self.muse_item("item/started"))

    def test_muse_delta_clears_retry_by_open_item(self):
        self.muse_progress(("item/delta", {"sessionId": "s", "itemId": "i", "field": "text", "delta": "ok"}),
                           before=[self.muse_item("item/started")])

    def test_muse_completed_clears_retry(self):
        self.muse_progress(self.muse_item("item/completed"))

    def test_muse_usage_clears_retry(self):
        self.muse_progress(("session/tokenUsage", {"sessionId": "s", "turnId": "t", "promptTokens": 10}))

    def test_muse_context_too_long_after_successful_step(self):
        self.muse_progress(self.muse_item("item/completed"),
                           ("session/tokenUsage", {"sessionId": "s", "turnId": "t", "promptTokens": 10}))

    def test_muse_unrelated_progress_does_not_clear_retry(self):
        self.muse_progress(self.muse_item("item/started", "other"),
                           ("item/delta", {"sessionId": "s", "itemId": "i", "field": "text", "delta": "ok"}),
                           self.muse_item("item/completed", "other"),
                           ("session/tokenUsage", {"sessionId": "other", "turnId": "t"}),
                           expected="rate-limit", message="Request rejected")

    def test_muse_vendor_retry_can_succeed(self):
        turn = SimpleNamespace(sid="s", agents=Mock(), child_agents=Mock(), steered_end=AsyncMock())
        rpc = SimpleNamespace(event=AsyncMock(side_effect=[
            ("turn/retryScheduled", {"sessionId": "s", "turnId": "t", "errorKind": "opaque", "httpStatus": 503}),
            ("turn/completed", {"sessionId": "s", "turnId": "t", "terminal": "completed"}),
        ]))
        with self.assertRaises(StopIteration):
            backends.muse_turn(rpc, turn, "t", steer=False).send(None)
        self.assertEqual(rpc.event.await_count, 2)

    def test_grok_only_the_current_provider_refusal(self):
        update = backends.acp_update(SimpleNamespace(sid="s", harness="grok", agents=None))
        method = "_x.ai/session/prompt_complete"
        update(method, {"sessionId": "other", "errorKind": "rate_limited"})
        update(method, {"sessionId": "s", "errorKind": "api", "message": "rate_limited"})
        with self.assertRaises(backends.Failure) as result:
            update(method, {"sessionId": "s", "errorKind": "usage_limit_reached"})
        self.assertEqual(result.exception.code, "usage-limit")
