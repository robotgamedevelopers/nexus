"""Provider throttles must reach Supervisor.NoRecoveryForThrottle, including asynchronous turn failures."""
import unittest
from contextlib import nullcontext
from types import SimpleNamespace
from unittest.mock import AsyncMock, Mock, patch

from nexus_rpc import backends, driver


class Throttle(unittest.TestCase):
    def fails_as(self, code, operation):
        # These fakes resolve every await inline. Never open a loop, socket or timer.
        with self.assertRaises(backends.Failure) as result:
            operation.send(None)
        self.assertEqual(result.exception.code, code)

    def test_single_prompt_request_for_each_rpc_throttle(self):
        for provider, method, error in (
            ("codex", "turn/start", {"data": {"codexErrorInfo": "serverOverloaded"}}),
            ("codex", "turn/start", {"data": {"codexErrorInfo": {"httpConnectionFailed": {"httpStatusCode": 429}}}}),
            ("antigravity", "session/prompt", {"code": 503}),
            ("muse", "turn/start", {"code": 529}),
            ("grok", "session/prompt", {"data": {"errorKind": "global_rate_limit"}}),
        ):
            with self.subTest(provider=provider, error=error):
                rpc = SimpleNamespace(seq=0, write=AsyncMock(), read=AsyncMock(return_value={"id": 1, "error": error}))
                with patch.object(driver.asyncio, "timeout", return_value=nullcontext()):
                    self.fails_as("rate-limit", driver.Rpc.call(rpc, method, {}, quota_provider=provider))
                rpc.write.assert_awaited_once()
                rpc.read.assert_awaited_once()

    def test_muse_failed_completion(self):
        for error, code in (
            ({"code": 429}, "rate-limit"),
            ({"code": 503}, "rate-limit"),
            ({"code": 529}, "rate-limit"),
            ({"code": 429, "quota": {"limitKind": "tierLimit"}}, "usage-limit"),
            ({"message": "overloaded", "retryable": True}, "harness"),
        ):
            with self.subTest(error=error):
                turn = SimpleNamespace(sid="s", agents=Mock(), child_agents=Mock(), steered_end=AsyncMock())
                rpc = SimpleNamespace(event=AsyncMock(side_effect=[
                    ("turn/completed", {"sessionId": "other", "turnId": "t", "terminal": "failed",
                                        "error": {"code": 503}}),
                    ("turn/completed", {"sessionId": "s", "turnId": "t", "terminal": "failed", "error": error}),
                ]))
                self.fails_as(code, backends.muse_turn(rpc, turn, "t", steer=False))
                self.assertEqual(rpc.event.await_count, 2)

    def test_grok_completion_notification_and_prompt_result(self):
        for detail, code in (
            ({"errorKind": "global_rate_limit"}, "rate-limit"),
            ({"kind": "global_rate_limit"}, "rate-limit"),
            ({"errorKind": "usage_limit_reached"}, "usage-limit"),
            ({"errorKind": "concurrency_limit"}, "harness"),
        ):
            for notification in (True, False):
                with self.subTest(detail=detail, notification=notification):
                    async def prompt(method, params, update, **kwargs):
                        self.assertEqual(method, "session/prompt")
                        update("_x.ai/session/prompt_complete", {"sessionId": "other", "errorKind": "usage_limit_reached"})
                        if notification:
                            update("_x.ai/session/prompt_complete", {"sessionId": "s", **detail})
                        return {"stopReason": "cancelled", "_meta": {} if notification else detail}

                    turn = SimpleNamespace(sid="s", harness="grok", agents=None, caps={}, adopt=None, wake=False,
                                           model="", session_model="", effort="", session_effort="", prompt="hello",
                                           args=SimpleNamespace(cwd="."), current_meter=Mock(),
                                           emit_meter=Mock(), steered_end=AsyncMock())
                    rpc = SimpleNamespace(call=AsyncMock(side_effect=prompt))
                    self.fails_as(code, backends.acp_prompt(rpc, turn))
                    rpc.call.assert_awaited_once()
