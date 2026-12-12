"""Synthetic reporter and roster checks. Does not launch any driver."""

from collections import Counter
from pathlib import Path
import runpy
import unittest

gate = runpy.run_path(str(Path(__file__).with_name("driver-conformance.py")))


class Contract(unittest.TestCase):
    def test_reporters(self):
        parse = gate["passed"]
        self.assertEqual(parse("rpc", "ok         0.00s  test_a.Suite.test_one"), "test_a.Suite.test_one")
        self.assertEqual(parse("claude", "ok 9 - two"), "two")
        self.assertEqual(parse("claude", "✔ three (0.123ms)"), "three")
        self.assertIsNone(parse("rpc", "SKIPPED    0.00s  test_a.Suite.test_one"))
        self.assertIsNone(parse("claude", "not ok 9 - two"))

    def test_missing_or_repeated_case(self):
        for index, driver in enumerate(("rpc", "claude")):
            counts = Counter(pair[index] for pair in gate["CASES"].values())
            if driver == "rpc":
                counts["test_agents_md_cases.AgentsMdCases.test_every_harness_has_a_case_and_every_case_a_driver"] = 1
            check = gate["require_passes"]
            self.assertIn("wake", check(driver, counts))
            for n in (0, 2):
                counts[gate["CASES"]["wake"][index]] = n
                with self.assertRaisesRegex(ValueError, "wake"):
                    check(driver, counts)

    def test_missing_or_extra_harness(self):
        roster = {"claude", "codex", "grok", "antigravity", "muse"}
        for changed in (roster - {"muse"}, roster | {"new"}):
            with self.assertRaises(ValueError):
                gate["require_roster"]("slots", changed)


if __name__ == "__main__":
    unittest.main()
