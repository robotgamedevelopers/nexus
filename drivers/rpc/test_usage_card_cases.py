"""The usage card's shared cases (tests/driver/usage_card_cases.json), answered by the harnesses' own code: each provider
answer, through the code that reads it, gives exactly what the case says the server is given (the lookup helper's
stdout, or the driver's quota lines). tests/server/usage_card_test.cpp takes those on to the card; a case either reader
does not answer fails. The card is LOCKED (AGENTS.md "The usage card"). No network, no clock, no account: the answers
are arguments."""
import contextlib
import io
import json
import os
import runpy
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
sys.path.insert(0, str(HERE))

from nexus_rpc import antigravity_account, backends, driver, usage  # noqa: E402

CASES = json.loads((ROOT / "tests/driver/usage_card_cases.json").read_text())["cases"]
HARNESSES = {"claude", "codex", "antigravity", "grok", "muse"}


def lookup_of(case):
    """The lookup helper's stdout for the case's provider answer, through that helper's own code."""
    answer = case["answer"]
    if case["harness"] == "claude":
        reading = runpy.run_path(str(ROOT / "src/server/nexus-claude-auth"))["usage_reading"](answer)
        return " ".join(str(n) for n in reading)
    if case["harness"] == "codex":
        return " ".join(str(n) for n in usage.codex_reading(answer))
    if case["harness"] == "antigravity":
        def post(path, body):
            return answer["load"] if path.endswith("loadCodeAssist") else answer["quota"]
        info = antigravity_account.fetch_cloud_code_quota("token", post=post)
        return "\n".join(usage.format_antigravity_usage(info))
    raise AssertionError(f"{case['name']}: {case['harness']} has no lookup helper")


def quota_of(case):
    """The driver's quota lines for the case's provider answer, through the driver's own reader and Turn.quota."""
    turn = driver.Turn(SimpleNamespace(harness=case["harness"], model=None, effort=None, cwd=".", reset_asked=False),
                       "prompt", 1)
    sent = []
    with patch.object(driver, "emit", side_effect=lambda kind, **fields: sent.append({"kind": kind, **fields})):
        if case["harness"] == "grok":
            backends.grok_quota(turn, case["answer"])
        elif case["harness"] == "muse":
            backends.muse_quota(turn, case["answer"])
        else:
            raise AssertionError(f"{case['name']}: {case['harness']} has no quota reader here")
    return sent


class UsageCardCases(unittest.TestCase):
    def test_cloud_code_rounds_after_converting_a_bounded_fraction(self):
        def post(path, body):
            if path.endswith("loadCodeAssist"):
                return {}
            return {"buckets": [{"modelId": name, "remainingFraction": fraction}
                                for name, fraction in (("half", 0.875), ("low", -0.1), ("high", 1.1))]}

        reply = antigravity_account.fetch_cloud_code_quota("fake", post=post)
        self.assertEqual({row["model"]: row["used_percent"] for row in reply["buckets"]},
                         {"half": 13, "low": 100, "high": 0})

    def test_muse_does_not_bill_a_partial_final_total(self):
        turn = driver.Turn(SimpleNamespace(harness="muse", model=None, effort=None, cwd=".", reset_asked=False),
                           "prompt", 1)
        backends.muse_usage(turn, {"cumulative": {"cost": {"usd": 0.25, "partial": False}}})
        self.assertEqual(turn.session_cost, 0.25)
        backends.muse_usage(turn, {"cumulative": {"cost": {"usd": 0.75, "partial": True}}})
        self.assertIsNone(turn.session_cost)
        self.assertNotIn("cost_usd", turn.current_meter().snapshot())

    def test_wire_quota_matches_claude_for_every_rpc_driver(self):
        cases = json.loads((ROOT / "tests/driver/quota_reporting_cases.json").read_text())
        for harness in HARNESSES - {"claude"}:
            turn = driver.Turn(SimpleNamespace(harness=harness, model=None, effort=None, cwd=".", reset_asked=False),
                               "prompt", 1)
            for case in cases:
                with self.subTest(harness=harness, case=case), patch.object(driver, "emit") as emit:
                    turn.quota(300, case["percent"])
                    if case["reported"] is None:
                        emit.assert_not_called()
                    else:
                        emit.assert_called_once_with("quota", minutes=300, used_percent=case["reported"])

    def test_every_harness_has_a_case(self):
        self.assertEqual({case["harness"] for case in CASES}, HARNESSES)
        for case in CASES:
            # Each case says what the server is given: a lookup's stdout, an exit, or quota lines; and the card.
            self.assertEqual(sum(key in case for key in ("lookup", "exit", "quota")), 1, case["name"])
            self.assertIn("card", case, case["name"])

    def test_each_provider_answer_reaches_the_server_as_the_case_says(self):
        for case in CASES:
            with self.subTest(case=case["name"]):
                if "lookup" in case:
                    self.assertEqual(lookup_of(case), case["lookup"])
                elif "quota" in case:
                    self.assertEqual(quota_of(case), [json.loads(line) for line in case["quota"]])


class UsageHelperSaysWhy(unittest.TestCase):
    """The lookup helper never fails silently: its exit 1 says the cause in one line on stderr, which the server's log
    line keeps (server/usage_lookup.h). Before, Antigravity's lookup exited 1 with nothing said (the server log of
    2026-12-07 and 12-08: "usage lookup failed: exited with code 1"). Plant: drop _refused's print, and this goes red."""

    def run_helper(self, *args):
        with tempfile.TemporaryDirectory() as home:
            # A home with no nexus server in it: the account's directory is not there.
            return subprocess.run([sys.executable, "-m", "nexus_rpc.usage", *args], cwd=HERE,
                                  env={**os.environ, "HOME": home}, capture_output=True, text=True, timeout=30)

    def test_antigravity_says_why_it_failed(self):
        run = self.run_helper("--provider", "antigravity", "--account", "sample")
        self.assertEqual(run.returncode, 1)
        self.assertEqual(run.stdout, "")
        lines = run.stderr.splitlines()
        self.assertEqual(len(lines), 1, run.stderr)
        self.assertTrue(lines[0].startswith("nexus_rpc.usage antigravity: ") and len(lines[0]) > 30, lines[0])

    def test_a_refused_argument_says_why(self):
        run = self.run_helper("--provider", "codex", "--account", "sample")
        self.assertEqual((run.returncode, run.stderr.strip()), (1, "nexus_rpc.usage codex: no --binary for codex"))

    def test_each_cause_is_short_words_the_log_keeps(self):
        # The server's redaction replaces a word of 16 or more token characters (server/usage_lookup.h): the cause's
        # own words stay under that.
        for err, said in ((antigravity_account.QuotaUnauthorized("HTTP 401"), "the provider refused the login (HTTP 401)"),
                          (TimeoutError(), "timed out at 9 s"), (EOFError(), "the harness closed before it answered"),
                          (ValueError("Slot is signed out."), "Slot is signed out."), (KeyError(), "failed (KeyError)")):
            with self.subTest(err=type(err).__name__):
                self.assertEqual(usage._cause(err), said)
                self.assertTrue(all(len(word) < 16 for word in said.split()))
        with contextlib.redirect_stderr(io.StringIO()) as err:
            self.assertEqual(usage._refused("antigravity", "Slot is signed out."), 1)
        self.assertEqual(err.getvalue(), "nexus_rpc.usage antigravity: Slot is signed out.\n")


if __name__ == "__main__":
    unittest.main()
