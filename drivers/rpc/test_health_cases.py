"""The shared nexus_health cases (tests/driver/health_cases.json), answered by this driver for Codex, Grok, Antigravity
and Muse through Turn.health, as the served call runs it: the tools' drops from its tool link, the bus asked once for
pending (5 s at most) when the server answers bus queries, else named by the kind of bus the AI has, and the slots'
readout. drivers/claude/test/unit/health-cases.test.ts answers the same cases for Claude. The bus is a fake: no real
time, no server, no network."""
import asyncio
import json
import unittest
from pathlib import Path
from types import SimpleNamespace

import test_driver
from nexus_rpc.driver import HEALTH_WAIT, Turn
from nexus_rpc.health import SessionMeter, health_text

CORPUS = json.loads((Path(__file__).resolve().parents[2] / "tests" / "driver" / "health_cases.json").read_text())
# The harnesses the Claude driver answers (health-cases.test.ts); every other harness of a case is this driver's.
ANSWERED_ELSEWHERE = {"claude"}


def turn_for(case, asked):
    turn = Turn.__new__(Turn)
    turn.harness = case["harness"]
    turn.tool_link = SimpleNamespace(drops=[tuple(d) for d in case["drops"]])
    turn.capacity = lambda: case["capacity"]
    bus = case["bus"]
    turn.bus_status = bus["kind"] == "query"
    turn.native_bus = bus["kind"] in ("query", "native")
    turn.bus_sender = "ai@127.0.0.1:6379" if bus["kind"] == "sender" else None
    meter = SessionMeter()
    m = case.get("meter")
    if isinstance(m, dict):
        meter.set_context(m.get("context_used"), m.get("context_window"))
        t = m.get("tokens")
        if isinstance(t, dict):
            meter.set_total_tokens(t.get("input"), t.get("output"), t.get("cached_read"), t.get("cached_write"))
        if "cost_usd" in m:
            meter.set_cost(m["cost_usd"])
        for q in m.get("quota") or ():
            meter.record_quota(q["minutes"], q["used_percent"], q.get("model", ""))
    turn.meter = meter

    async def query_bus(args, wait=30):
        asked.append((args, wait))
        return {"isError": bus["error"], "content": [{"type": "text", "text": bus["text"]}]}
    turn.query_bus = query_bus
    return turn


class HealthCases(unittest.TestCase):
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
                asked = []
                answer = asyncio.run(turn_for(case, asked).health())
                self.assertFalse(answer["isError"])
                self.assertEqual(answer["content"][0]["text"], case["answer"])
                self.assertEqual(asked, [({"action": "pending"}, HEALTH_WAIT)] if case["bus"]["kind"] == "query" else [])
        self.assertGreater(answered, 0)

    def test_the_answer_is_the_same_words_for_every_harness(self):
        for case in CORPUS["cases"]:
            with self.subTest(case["name"]):
                self.assertEqual(health_text(case["drops"], case["bus"], case["capacity"], case.get("meter")),
                                 case["answer"])


if __name__ == "__main__":
    unittest.main()
