"""Billing and quota decisions from the packaged table. No provider, account or clock."""
import json
import runpy
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

from nexus_rpc import backends, codex_account, quota_rules, usage
from nexus_rpc.quota_rules import DISALLOWED_PLANS, PAID_PLANS, RULES


class QuotaRules(unittest.TestCase):
    def test_missing_package_data_names_the_file_and_remedy(self):
        with patch.object(Path, "read_text", side_effect=FileNotFoundError("missing")):
            with self.assertRaisesRegex(RuntimeError, r"Cannot read quota\.json.*Reinstall"):
                runpy.run_path(quota_rules.__file__)

    def test_invalid_package_data_fails_at_import(self):
        table = json.loads(Path(quota_rules.__file__).with_name("quota.json").read_text(encoding="utf-8"))
        del table["maxResetDays"]
        samples = {"bad JSON": "{", "missing cap": json.dumps(table)}
        for value in (0, True, "32", 366):
            samples[repr(value)] = json.dumps(dict(table, maxResetDays=value))
        for name, source in samples.items():
            with self.subTest(name), patch.object(Path, "read_text", return_value=source):
                with self.assertRaisesRegex(RuntimeError, r"Invalid quota\.json.*maxResetDays.*rebuild"):
                    runpy.run_path(quota_rules.__file__)

    def test_reset_cap_accepts_exactly_a_year(self):
        table = json.loads(Path(quota_rules.__file__).with_name("quota.json").read_text(encoding="utf-8"))
        with patch.object(Path, "read_text", return_value=json.dumps(dict(table, maxResetDays=365))):
            self.assertEqual(runpy.run_path(quota_rules.__file__)["LATEST_RESET_SECONDS"], 525600 * 60)

    def test_missing_or_malformed_rpc_rules_fail_at_import(self):
        source = Path(quota_rules.__file__).with_name("quota.json").read_text(encoding="utf-8")
        bad = {
            "disallowedPlans": "free",
            "codex.personalPlans": "plus",
            "codex.plans": [False],
            "codex.failurePrefixes": "limit",
            "codex.windows": [],
            "codex.quotaCode": "  ",
            "codex.weekMinutes": 525601,
            "codex.sessionMinutes": 0,
            "grok.plans": {},
            "grok.failurePrefixes": [""],
            "grok.quotaCodes": "usage_limit_reached",
            "grok.periods": [],
            "grok.periods.0.minDays": True,
            "grok.periods.0.maxDays": 1,  # below minDays
            "grok.periods.0.minutes": 1.5,
            "muse.weekMinutes": True,
            "muse.quotaCode": [],
            "antigravity.plans": [],
            "antigravity.failurePrefixes": [None],
            "antigravity.wholeNotices": "notice",
        }
        for key, value in bad.items():
            for missing in (True, False):
                table = json.loads(source)
                row = table["harnesses"] if "." in key else table
                *parents, field = key.split(".")
                for part in parents:
                    row = row[int(part)] if isinstance(row, list) else row[part]
                if missing:
                    del row[field]
                else:
                    row[field] = value
                with self.subTest(key=key, missing=missing), patch.object(Path, "read_text", return_value=json.dumps(table)):
                    with self.assertRaisesRegex(RuntimeError, r"Invalid quota\.json.*rebuild"):
                        runpy.run_path(quota_rules.__file__)

    def test_plan_classes_are_disjoint_and_normalized(self):
        self.assertEqual(set(RULES), {"claude", "codex", "grok", "muse", "antigravity"})
        self.assertEqual(set(PAID_PLANS), {"codex", "grok", "antigravity"})
        for harness, plans in PAID_PLANS.items():
            self.assertTrue(plans.isdisjoint(DISALLOWED_PLANS))
            for plan in plans:
                self.assertEqual(backends.subscription(harness, plan.upper()), plan.upper())
        self.assertEqual(backends.subscription("grok", "Super Grok-Pro"), "Super Grok-Pro")
        self.assertEqual(backends.subscription("antigravity", "Google_AI Ultra"), "Google_AI Ultra")
        for name in ("go", "plus", "pro", "ProLite", "ProMax"):
            self.assertTrue(codex_account.matches_personal("a", "A", name))
        self.assertFalse(codex_account.matches_personal("a", "A", "team"))
        self.assertFalse(codex_account.matches_personal("a", "B", "pro"))

    def test_disallowed_candidate_beats_a_paid_one_but_unknown_is_not_revoked(self):
        for name in ("free tier", "Google AI Free", "API_key", "selfservebusinessusagebased",
                     "enterprise_cbp_usage_based"):
            with self.assertRaises(backends.Failure) as caught:
                backends.subscription("codex", "plus", name)
            self.assertTrue(caught.exception.revoked)
        with self.assertRaises(backends.Failure) as caught:
            backends.subscription("codex", "new-tier")
        self.assertFalse(caught.exception.revoked)

    def test_typed_errors_take_precedence_over_text(self):
        for provider, field, value in (("codex", "codexErrorInfo", "usageLimitExceeded"),
                                       ("grok", "kind", "usage_pool_exhausted")):
            error = {"message": "Usage limit reached.", "data": {field: value}}
            self.assertTrue(backends.turn_quota(provider, error))
            self.assertFalse(backends.turn_quota(provider, dict(error, code=403)))
            error["data"][field] = "different"
            self.assertFalse(backends.turn_quota(provider, error))
        self.assertTrue(backends.turn_quota("muse", {"quota": {"limitKind": "tierLimit"}}))
        self.assertFalse(backends.turn_quota("muse", {"message": "Out of credits."}))
        for prefix in ("You've hit", "You have hit", "You've reached", "You have reached"):
            self.assertTrue(backends.turn_quota("codex", {"message": prefix + " your usage limit!"}))
        self.assertFalse(backends.turn_quota("codex", {"message": "Usage limit reached elsewhere."}))

    def test_the_same_window_list_drives_lookup_and_turn(self):
        snapshot = {"third": {"usedPercent": 93, "windowDurationMins": 300}}
        with patch.dict(RULES["codex"], windows=["third"]):
            self.assertEqual(usage.codex_reading({"rateLimits": snapshot})[2], 93)
            turn = Mock()
            backends.codex_quota(turn, snapshot)
            turn.quota.assert_called_once_with(300, 93)

    def test_grok_period_cutoffs_and_unclassified_period(self):
        for days, minutes in ((6.5, 10080), (7.5, 10080), (27.5, 43200), (31.5, 43200), (10, 14400)):
            turn = Mock()
            period = {"start": 0, "end": days * 86400}
            backends.grok_quota(turn, {"config": {"currentPeriod": period, "creditUsagePercent": 80}})
            turn.quota.assert_called_once_with(minutes, 80)
