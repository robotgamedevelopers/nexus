"""Frozen comparison with ca5e37e before the t-mn-3 extraction.

These inputs and expected decisions stay independent of quota.json. The reference
covers only the synthetic inputs below, so CI needs neither Git history nor a
second installed driver. Update this oracle deliberately when policy changes.
"""

from itertools import product
import re
import unittest

from nexus_rpc import backends

PAID = {
    "codex": {"go", "plus", "pro", "prolite", "promax", "team", "selfservebusinessprolite",
              "business", "enterprise", "edu", "eduplus", "edupro"},
    "antigravity": {"googleaipro", "googleaiultra"},
    "grok": {"supergrok", "supergrokheavy", "supergrokpro", "premium", "xpremium+"},
}
REFUSED = {"api", "free", "SelfServe Business Usage Based", "none", "Enterprise CBP Usage Based"}
NOTICE = ("individual quota reached. please upgrade your subscription to increase your limits.",
          "your ai credits balance is too low to continue.")
PREFIXES = {
    "codex": r"usage limit reached|you(?:'ve| have) (?:hit|reached) your usage limit",
    "grok": r"usage limit reached|usage balance exhausted|out of credits",
    "antigravity": r"individual quota reached|out of (?:ai )?credits|your ai credits balance is too low to continue",
}
# Retain phrases shared by two providers twice to reproduce the original 6,405 comparisons.
PHRASES = (
    "usage limit reached", "you've hit your usage limit", "you've reached your usage limit",
    "you have hit your usage limit", "you have reached your usage limit",
    "usage limit reached", "usage balance exhausted", "out of credits",
    "individual quota reached", "out of credits", "out of ai credits", "your ai credits balance is too low to continue",
    *NOTICE,
)


def old_subscription(harness, first, second):
    if first in REFUSED or second in REFUSED:
        return "no-credential", True, "This account does not report subscription billing for chat."
    # A repeated normalized name keeps its last spelling at its first position.
    names = {p.lower().replace(" ", ""): p for p in (first, second) if p}
    for name, spelling in names.items():
        if name in PAID[harness]:
            return spelling
    return "harness", False, "The provider did not identify a supported paid subscription. Check the account's plan."


def old_quota(harness, words, fields):
    if harness == "muse":
        return "quota" in fields
    if harness == "codex" and "codexErrorInfo" in fields:
        return False  # The corpus supplies an unrelated code to override the words.
    if harness == "grok" and "errorKind" in fields:
        return True  # The corpus supplies the typed exhaustion code.
    return bool(re.match(rf"^(?:{PREFIXES[harness]})(?:[.!:]|$)", words))


class QuotaOracle(unittest.TestCase):
    def test_plan_decisions(self):
        self.assertEqual(backends.PAID_PLANS, PAID)
        first = sorted(set().union(*PAID.values(), REFUSED, {"new"}))
        second = ("free", "Google AI Pro", "Business", "Pro", "SuperGrok", "unknown", None)
        for h, p, q in product(PAID, first, second):
            try:
                got = backends.subscription(h, p, q)
            except backends.Failure as exc:
                got = exc.code, exc.revoked, str(exc)
            self.assertEqual(got, old_subscription(h, p, q), (h, p, q))

    def test_failure_and_reply_decisions(self):
        fields = ({}, {"codexErrorInfo": "bad"}, {"errorKind": "usage_pool_exhausted"},
                  {"quota": {"limitKind": "tierLimit"}})
        ends = ("", "!", ".", ": reset", "s", " reset", " Resets in 24h.")
        for h, phrase, mark, end in product((*PAID, "muse"), PHRASES, ("", "⚠ ", "quoted: "), ends):
            message = mark + phrase + end
            words = message.removeprefix("⚠ ")
            for data in fields:
                got = backends.turn_quota(h, {"message": message, "data": data})
                self.assertEqual(got, old_quota(h, words, data), (h, message, data))
            notice = backends.quota_notice(h, message, 123)
            expected = None
            if h == "antigravity":
                if words in NOTICE:
                    expected = ("usage-limit", None)
                elif words.removesuffix(" Resets in 24h.") in NOTICE:
                    expected = ("usage-limit", 123 + 86400)
            self.assertEqual((notice.code, notice.resets_at) if notice else None, expected, (h, message))
