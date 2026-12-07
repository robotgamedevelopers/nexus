"""The shared sub-agent limit cases (tests/driver/subagent_limit_cases.json), answered by this driver for Codex, Grok,
Antigravity and Muse (nexus_rpc.subagent_limit); drivers/claude/test/unit/subagent-limit-cases.test.ts answers the same
cases for Claude. Each harness's setting is applied to a command and an environment as the driver's start applies them
(test_driver's test_the_sub_agent_limit_reaches_each_harness starts the driver on a fake harness and reads what it was
given), and the readout nexus_health gives names the same limit. No real time, no harness, no network."""
import json
import unittest
from pathlib import Path

import test_driver
from nexus_rpc import subagent_limit
from nexus_rpc.spawn_slots import SpawnSlots, running_readout

CORPUS = json.loads((Path(__file__).resolve().parents[2] / "tests" / "driver" / "subagent_limit_cases.json").read_text())
# The harnesses the Claude driver answers (subagent-limit-cases.test.ts); every other harness of a case is this driver's.
ANSWERED_ELSEWHERE = {"claude"}


class SubagentLimitCases(unittest.TestCase):
    def test_every_harness_has_a_case_and_every_case_a_driver(self):
        harnesses = {case["harness"] for case in CORPUS["cases"]}
        self.assertEqual(harnesses, set(test_driver.HARNESSES) | ANSWERED_ELSEWHERE)
        self.assertEqual(set(subagent_limit.KNOBS), set(test_driver.HARNESSES))
        self.assertEqual(CORPUS["default"], subagent_limit.DEFAULT)

    def test_every_case_of_this_drivers_harnesses(self):
        answered = 0
        for case in CORPUS["cases"]:
            if case["harness"] in ANSWERED_ELSEWHERE:
                continue
            answered += 1
            with self.subTest(case["name"]):
                command, env = ["harness", "serve", "-c", "other=1"], {"HOME": "/h"}
                out = subagent_limit.apply(case["harness"], case["max_subagents"], command, env)
                self.assertEqual(out[:4], command)
                self.assertEqual(out[4:], case["args"])
                self.assertEqual({k: v for k, v in env.items() if k != "HOME"}, case["env"])
                self.assertEqual(subagent_limit.knob(case["harness"]), case["knob"])
        self.assertGreater(answered, 0)

    def test_the_readout_names_the_limit_given(self):
        for case in CORPUS["cases"]:
            if case["harness"] in ANSWERED_ELSEWHERE:
                continue
            with self.subTest(case["name"]):
                if case["harness"] == "muse":
                    want = min(case["max_subagents"] + 1, subagent_limit.MUSE_MOST_CAPACITY)
                    self.assertEqual(case["args"], ["-c", f"agents.execution_capacity={want}"])
                    slots = SpawnSlots(subagent_limit.muse_capacity(case["max_subagents"]))
                    self.assertIn(f"1 of {want} in use", slots.readout())
                    continue
                limit = case["max_subagents"] if case["knob"] else None
                said = running_readout(case["harness"], [], 0, limit)
                if case["knob"]:
                    self.assertEqual(said, f"Sub-agents: none running; at most {case['max_subagents']} at once.")
                else:
                    self.assertIn("has no setting for how many run at once, so nexus sets none", said)

    def test_a_value_out_of_range_is_refused(self):
        for bad in ("0", "1025", "-1", "2.5", "", "x"):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                subagent_limit.parse(bad)
        self.assertEqual(subagent_limit.parse("1"), 1)
        self.assertEqual(subagent_limit.parse("1024"), 1024)


if __name__ == "__main__":
    unittest.main()
