"""The project's AGENTS.md reaches every harness (tests/driver/agents_md_cases.json), as this driver gives it to Codex,
Antigravity, Grok and Muse: the launcher's startup context, with the block in it, handed to each fake harness the way
that harness takes instructions. drivers/claude/test/unit/agents-md-cases.test.ts does the same for Claude, and
policy/test_policy.py launches every harness named in the corpus. No real time, no network."""
import json
import unittest
from pathlib import Path

import test_driver
from nexus_rpc.backends import BACKENDS

CORPUS = json.loads((Path(__file__).resolve().parents[2] / "tests" / "driver" / "agents_md_cases.json").read_text())
# The harnesses the Claude driver answers (agents-md-cases.test.ts); every other harness of a case is this driver's.
ANSWERED_ELSEWHERE = {"claude"}
BLOCK = CORPUS["block"]
CONTEXT = ("Standing instructions from a synthetic home.\n\n" + BLOCK["begin"] + "\nThe project's rules, from /p/AGENTS.md:\n\n"
           + BLOCK["rule"] + "\n" + BLOCK["end"] + "\n").encode()


class AgentsMdCases(unittest.TestCase):
    driver = test_driver.Protocol.driver
    reply = test_driver.Protocol.reply
    read = staticmethod(test_driver.Protocol.read)
    send = staticmethod(test_driver.Protocol.send)

    def test_every_harness_has_a_case_and_every_case_a_driver(self):
        harnesses = {case["harness"] for case in CORPUS["cases"]}
        self.assertEqual(harnesses, set(BACKENDS) | ANSWERED_ELSEWHERE)
        self.assertEqual(harnesses, set(test_driver.HARNESSES) | ANSWERED_ELSEWHERE)
        for case in CORPUS["cases"]:
            self.assertTrue(case["new"], case["harness"])

    def test_the_block_reaches_each_harness_once_as_that_harness_takes_it(self):
        for case in CORPUS["cases"]:
            harness = case["harness"]
            if harness in ANSWERED_ELSEWHERE:
                continue
            for resumed in (False, True):
                args = ["--resume", "provider-session"] if resumed else []
                with self.subTest(harness=harness, resumed=resumed), self.driver(harness, *args, context=CONTEXT) as (p, home):
                    self.assertEqual(self.reply(p, 1)[-1]["outcome"], "ok")
                    said = [json.loads(line) for line in (home / "instructions.jsonl").read_text().splitlines()] \
                        if (home / "instructions.jsonl").exists() else []
                    given = [text for text in said if BLOCK["begin"] in text]
                    if case["resumed" if resumed else "new"]:
                        self.assertEqual(len(given), 1, case["how"])
                        self.assertEqual(given[0].count(BLOCK["begin"]), 1)
                        self.assertEqual(given[0].count(BLOCK["end"]), 1)
                        self.assertIn(BLOCK["rule"], given[0])
                    else:
                        self.assertEqual(given, [], case["how"])
