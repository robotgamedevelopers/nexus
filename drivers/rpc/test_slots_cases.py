"""The shared sub-agent capacity cases (tests/driver/slots_cases.json), answered by this driver for Codex, Grok,
Antigravity and Muse; drivers/claude/test/unit/slots-cases.test.ts answers the same cases for Claude. A harness that
reports no slot count is read out by spawn_slots.running_readout, through the turn's own capacity() as nexus_health
calls it, from its tracker's labels; Muse by SpawnSlots.readout, used of the limit and who holds the slots. No real
time, no harness, no network."""
import json
import unittest
from pathlib import Path

import test_driver
from nexus_rpc.driver import Turn
from nexus_rpc.spawn_slots import SpawnSlots, running_readout

CORPUS = json.loads((Path(__file__).resolve().parents[2] / "tests" / "driver" / "slots_cases.json").read_text())
# The harnesses the Claude driver answers (slots-cases.test.ts); every other harness of a case is this driver's.
ANSWERED_ELSEWHERE = {"claude"}


class Tracker:
    """A harness's agent tracker, as backends keeps one: the labels of the running agents."""

    def __init__(self, labels):
        self.said = labels

    def labels(self):
        return list(self.said)


def turn_for(case):
    turn = Turn.__new__(Turn)
    turn.harness = case["harness"]
    if case["harness"] == "muse":
        turn.slots = SpawnSlots(case["limit"])
        for i, (label, status, objective) in enumerate(case["holders"]):
            turn.slots.holders[f"c{i}"] = (label, objective, status)
        turn.slots.occupied = case["occupied"]
    else:
        turn.agent_count = len(case["labels"])
        turn.agents = Tracker(case["labels"])
        turn.programs = {f"p{i}" for i in range(case["programs"])}
        if "max_subagents" in case:
            turn.max_subagents = case["max_subagents"]
    return turn


class SlotsCases(unittest.TestCase):
    def test_every_harness_has_a_case_and_every_case_a_driver(self):
        harnesses = {case["harness"] for case in CORPUS["cases"]}
        self.assertEqual(harnesses, set(test_driver.HARNESSES) | ANSWERED_ELSEWHERE)

    def test_every_case_of_this_drivers_harnesses(self):
        answered = 0
        for case in CORPUS["cases"]:
            if case["harness"] in ANSWERED_ELSEWHERE:
                continue
            answered += 1
            with self.subTest(case["name"]):
                self.assertEqual(turn_for(case).capacity(), case["readout"])
        self.assertGreater(answered, 0)

    def test_the_readout_is_the_same_words_for_every_harness(self):
        # Claude's cases, said by this driver's function too: one wording, two implementations.
        for case in CORPUS["cases"]:
            if case["harness"] != "muse":
                with self.subTest(case["name"]):
                    self.assertEqual(running_readout(case["harness"], case["labels"], case["programs"],
                                                     case.get("max_subagents")), case["readout"])


if __name__ == "__main__":
    unittest.main()
