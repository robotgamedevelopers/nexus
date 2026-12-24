import json
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import AsyncMock, patch

sys.path.insert(0, str(Path(__file__).resolve().parent))

from nexus_rpc import antigravity_account, backends, driver, usage  # noqa: E402


class AntigravityQuotaTests(unittest.TestCase):
    def test_ordinary_turns_do_not_poll_cloud_code(self):
        # One new host and a prompt on the same host. ACP gives the plan and the token meter on its own.
        args = SimpleNamespace(harness="antigravity", account="sample", account_home=None, cwd=".",
                               instructions="", model=None, effort=None, resume=None, reset_asked=False)
        turn = driver.Turn(args, "hello", 1)
        init = {"agentCapabilities": {"_meta": {"antigravity": {"systemPrompt": {"append": True}}}}}
        session = {"sessionId": "sample", "_meta": {"antigravity": {"tier": {"name": "Google AI Pro"}}}}
        end = {"stopReason": "end_turn", "usage": {"inputTokens": 11, "outputTokens": 3}}
        rpc = SimpleNamespace(events=[], call=AsyncMock(side_effect=[init, session, end, end]))
        with patch.object(backends, "generation", return_value=0), patch.object(backends, "time") as clock, \
                patch.object(backends, "account_efforts", return_value=({}, [])), \
                patch.object(backends, "session_catalog", return_value=None), patch.object(driver, "emit") as emit, \
                patch.object(backends, "antigravity_quota") as lookup:
            clock.time.return_value = 7
            # All the answers are in memory. No event loop, socket or timer is needed.
            for call in (backends.acp, backends.acp_prompt):
                with self.assertRaises(StopIteration):
                    call(rpc, turn).send(None)
        self.assertEqual([c.args[0] for c in rpc.call.await_args_list],
                         ["initialize", "session/new", "session/prompt", "session/prompt"])
        self.assertIn("credential", [c.args[0] for c in emit.call_args_list])
        self.assertEqual([c.args[0] for c in emit.call_args_list].count("session-usage"), 2)
        lookup.assert_not_awaited()

    def test_read_oauth_token_and_expiry(self):
        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp)
            home.chmod(0o700)
            vdir = home / ".gemini" / "antigravity-cli"
            vdir.mkdir(parents=True)
            (home / ".gemini").chmod(0o700)
            vdir.chmod(0o700)
            tok = vdir / "antigravity-oauth-token"
            tok.write_text(json.dumps({"token": {"access_token": "tok-123", "expiry": "2099-01-01T00:00:00Z"}}))
            tok.chmod(0o600)
            access, expired = antigravity_account.read_oauth_token(home, now=1_700_000_000)
            self.assertEqual(access, "tok-123")
            self.assertFalse(expired)
            tok.write_text(json.dumps({"access_token": "tok-old", "expiry": "2020-01-01T00:00:00Z"}))
            tok.chmod(0o600)
            access, expired = antigravity_account.read_oauth_token(home, now=1_700_000_000)
            self.assertEqual(access, "tok-old")
            self.assertTrue(expired)

    def test_fetch_cloud_code_quota_and_format(self):
        calls = []

        def fake_post(path, body):
            calls.append((path, body))
            if path.endswith("loadCodeAssist"):
                return {
                    "cloudaicompanionProject": "projects/my-proj",
                    "currentTier": {"id": "g1-pro-tier", "name": "Google One AI Pro"},
                }
            return {
                "buckets": [
                    {"modelId": "gemini-4-carbon", "remainingFraction": 0.75,
                     "resetTime": "2026-12-06T22:00:00Z", "tokenType": "REQUESTS"},
                    {"modelId": "gemini-4-carbon", "remainingFraction": 0.60,
                     "resetTime": "2026-12-06T22:00:00Z", "tokenType": "WTUS"},
                    {"modelId": "claude-opus-5-5", "remainingFraction": 0.0,
                     "resetTime": "2026-12-06T23:00:00Z", "tokenType": "REQUESTS"},
                    {"modelId": "disabled-model", "remainingFraction": 0.0, "disabled": True},
                ]
            }

        info = antigravity_account.fetch_cloud_code_quota("tok", post=fake_post)
        self.assertEqual(calls[1][1], {"project": "projects/my-proj"})
        # Paid tier without availableCredits must NOT report beyond=True.
        self.assertFalse(info["beyond"])
        self.assertGreater(info["reset_at"], 0)
        models = {b["model"]: b["used_percent"] for b in info["buckets"]}
        self.assertEqual(models, {"claude-opus-5-5": 100, "gemini-4-carbon": 40})
        lines = usage.format_antigravity_usage(info)
        self.assertTrue(lines[0].startswith("-1 -1 -1 0 "))
        self.assertEqual(lines[1:], ["bucket 300 100 claude-opus-5-5", "bucket 300 40 gemini-4-carbon"])

    def test_beyond_requires_enabled_positive_g1_credits_and_reset_query_populates_turn(self):
        def fake_post_with_credits(path, body):
            if path.endswith("loadCodeAssist"):
                return {
                    "cloudaicompanionProject": "projects/my-proj",
                    "currentTier": {"id": "g1-pro-tier", "name": "Google One AI Pro"},
                    "paidTier": {
                        "id": "g1-pro-tier",
                        "availableCredits": [{"creditType": "GOOGLE_ONE_AI", "creditAmount": "500"}],
                    },
                }
            return {
                "buckets": [
                    {"modelId": "gemini-4-carbon", "remainingFraction": 0.0,
                     "resetTime": "2026-12-06T23:30:00Z", "tokenType": "REQUESTS"},
                ]
            }

        with_g1 = antigravity_account.fetch_cloud_code_quota("tok", post=fake_post_with_credits, use_g1_credits=True)
        self.assertTrue(with_g1["beyond"])
        without_g1 = antigravity_account.fetch_cloud_code_quota("tok", post=fake_post_with_credits, use_g1_credits=False)
        self.assertFalse(without_g1["beyond"])

        def fake_post_zero_credits(path, body):
            if path.endswith("loadCodeAssist"):
                return {
                    "cloudaicompanionProject": "projects/my-proj",
                    "currentTier": {"id": "g1-pro-tier", "name": "Google One AI Pro"},
                    "paidTier": {
                        "id": "g1-pro-tier",
                        "availableCredits": [{"creditType": "GOOGLE_ONE_AI", "creditAmount": "0"}],
                    },
                }
            return {"buckets": []}

        zero_g1 = antigravity_account.fetch_cloud_code_quota("tok", post=fake_post_zero_credits, use_g1_credits=True)
        self.assertFalse(zero_g1["beyond"])

        def fake_post_dust_credits(path, body):
            if path.endswith("loadCodeAssist"):
                return {
                    "cloudaicompanionProject": "projects/my-proj",
                    "currentTier": {"id": "g1-pro-tier", "name": "Google One AI Pro"},
                    "paidTier": {
                        "id": "g1-pro-tier",
                        "availableCredits": [{
                            "creditType": "GOOGLE_ONE_AI",
                            "creditAmount": "4",
                            "minimumCreditAmountForUsage": "10",
                        }],
                    },
                }
            return {"buckets": []}

        dust_g1 = antigravity_account.fetch_cloud_code_quota("tok", post=fake_post_dust_credits, use_g1_credits=True)
        self.assertFalse(dust_g1["beyond"])

        def fake_post_threshold_met_credits(path, body):
            if path.endswith("loadCodeAssist"):
                return {
                    "cloudaicompanionProject": "projects/my-proj",
                    "currentTier": {"id": "g1-pro-tier", "name": "Google One AI Pro"},
                    "paidTier": {
                        "id": "g1-pro-tier",
                        "availableCredits": [{
                            "creditType": "GOOGLE_ONE_AI",
                            "creditAmount": "10",
                            "minimumCreditAmountForUsage": "10",
                        }],
                    },
                }
            return {"buckets": []}

        met_g1 = antigravity_account.fetch_cloud_code_quota(
            "tok", post=fake_post_threshold_met_credits, use_g1_credits=True,
        )
        self.assertTrue(met_g1["beyond"])

        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp)
            home.chmod(0o700)
            vdir = home / ".gemini" / "antigravity-cli"
            vdir.mkdir(parents=True)
            (home / ".gemini").chmod(0o700)
            vdir.chmod(0o700)
            cdir = home / ".gemini" / "config"
            cdir.mkdir(mode=0o755)
            tok = vdir / "antigravity-oauth-token"
            tok.write_text(json.dumps({"token": {"access_token": "tok-123", "expiry": "2099-01-01T00:00:00Z"}}))
            tok.chmod(0o600)
            settings = vdir / "settings.json"
            settings.write_text(json.dumps({"useG1Credits": False}))
            settings.chmod(0o600)
            self.assertFalse(antigravity_account.use_g1_credits_enabled(home))
            settings.write_text(json.dumps({"useG1Credits": True}))
            self.assertTrue(antigravity_account.use_g1_credits_enabled(home))
            cfg = cdir / "config.json"
            cfg.write_text(json.dumps({"userSettings": {"useAiCredits": False}}))
            cfg.chmod(0o600)
            self.assertFalse(antigravity_account.use_g1_credits_enabled(home))
            cfg.write_text(json.dumps({"userSettings": {"useAiCredits": True}}))
            self.assertTrue(antigravity_account.use_g1_credits_enabled(home))

            args = SimpleNamespace(
                harness="antigravity", model="gemini-4-carbon", effort=None, cwd=tmp, reset_asked=False,
            )
            turn = driver.Turn(args, "prompt", 1)
            turn.account_home = home
            with patch.object(driver, "emit"), patch.object(
                antigravity_account, "_cloudcode_post",
                side_effect=lambda path, token, payload, timeout=4.0: fake_post_with_credits(path, payload),
            ):
                import asyncio
                at = asyncio.run(turn.ask_reset(object()))
                self.assertEqual(at, with_g1["reset_at"])
                self.assertGreater(at, 0)

    def test_emit_meter_only_emits_when_populated_and_changed(self):
        class Args:
            model = None
            effort = None
            meter = None
            resume = None

        emitted = []
        turn = driver.Turn.__new__(driver.Turn)
        turn.args = Args()
        turn.meter = None
        turn._meter_sent = None
        with patch.object(driver, "emit", side_effect=lambda kind, **kw: emitted.append((kind, kw))):
            turn.emit_meter()
            self.assertEqual(emitted, [])
            turn.current_meter().set_context(used=1200, window=1000000)
            turn.emit_meter()
            turn.emit_meter()
            self.assertEqual(len(emitted), 1)
            self.assertEqual(emitted[0][0], "session-usage")
            self.assertEqual(emitted[0][1]["context_used"], 1200)
            self.assertEqual(emitted[0][1]["context_window"], 1000000)


if __name__ == "__main__":
    unittest.main()
