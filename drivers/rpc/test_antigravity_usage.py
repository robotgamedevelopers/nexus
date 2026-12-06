import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))

from nexus_rpc import antigravity_account, driver, usage  # noqa: E402


class AntigravityQuotaTests(unittest.TestCase):
    def test_read_oauth_token_and_expiry(self):
        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp)
            vdir = home / ".gemini" / "antigravity-cli"
            vdir.mkdir(parents=True)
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
        self.assertTrue(info["beyond"])
        self.assertGreater(info["reset_at"], 0)
        models = {b["model"]: b["used_percent"] for b in info["buckets"]}
        self.assertEqual(models, {"claude-opus-5-5": 100, "gemini-4-carbon": 40})
        lines = usage.format_antigravity_usage(info)
        self.assertTrue(lines[0].startswith("-1 -1 -1 1 "))
        self.assertEqual(lines[1:], ["bucket 300 100 claude-opus-5-5", "bucket 300 40 gemini-4-carbon"])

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
