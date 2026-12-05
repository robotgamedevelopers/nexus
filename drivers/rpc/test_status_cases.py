"""The shared status cases (tests/driver/status_cases.json), answered by this driver for Codex, Antigravity, Grok and
Muse; drivers/claude/test/unit/status-cases.test.ts answers the same cases for Claude. Every harness says what its AI is
doing in one vocabulary (docs/driver-protocol.md `status`; Glenn, 2026-12-05: "Let's learn what we can from rex and
incorporate its good ideas"): a turn that opens is working, one that ends well is done, and one that ends in an error
is blocked on auth, credits or an error in the harness's own words, never a cause the driver made up. Written only to a
server whose server line named "status": with none, the driver writes no status line at all. The harness is a fake and
the time now is the corpus's: no real time, no network."""
import json
import os
import unittest
from pathlib import Path
from unittest import mock

import test_driver
from nexus_rpc import status

CORPUS = json.loads((Path(__file__).resolve().parents[2] / "tests" / "driver" / "status_cases.json").read_text())
NOW = CORPUS["now"]
ANSWERED_ELSEWHERE = {"claude"}


def turn(case, p, send, read):
    """The case's one turn: every line from the send to its done (settled left in), then the status lines after it."""
    send(p, "send", turn=1, prompt="Example?")
    events = []
    while not events or events[-1]["kind"] != "done":
        events.append(read(p))
    if case["event"] != "signed-out":
        # The status a done brings is written just after it; a turn that ends well has nothing else to say.
        events.append(read(p))
    else:
        tail = p.stdout.read()      # the driver exits after no-credential (protocol rule 11)
        events += [json.loads(line) for line in tail.splitlines() if line.strip()]
    return events


class StatusCases(unittest.TestCase):
    driver = test_driver.Protocol.driver
    read = staticmethod(test_driver.Protocol.read)
    send = staticmethod(test_driver.Protocol.send)

    def test_every_harness_has_every_event_and_every_case_a_driver(self):
        harnesses = {case["harness"] for case in CORPUS["cases"]}
        self.assertEqual(harnesses, set(test_driver.HARNESSES) | ANSWERED_ELSEWHERE)
        for harness in harnesses:
            events = sorted(c["event"] for c in CORPUS["cases"] if c["harness"] == harness)
            self.assertEqual(events, sorted(CORPUS["events"]), harness)

    def test_each_case_says_its_statuses(self):
        for case in CORPUS["cases"]:
            harness = case["harness"]
            if harness in ANSWERED_ELSEWHERE:
                continue
            name = f'{harness} {case["event"]}'
            with self.subTest(name), mock.patch.dict(os.environ, {"NEXUS_TEST_NOW": str(NOW)}), \
                    self.driver(harness, rejected=case["event"] == "signed-out") as (p, home):
                self.send(p, "server", features=["status"])
                if "error" in case:
                    (home / "prompt-errors.json").write_text(json.dumps({"response": {"error": case["error"]}}))
                events = turn(case, p, self.send, self.read)
                said = [{k: v for k, v in e.items() if k not in ("kind", "msg")} for e in events if e["kind"] == "status"]
                self.assertEqual(said, case["statuses"], events)
                self.assertEqual(events[0]["kind"], "status", events)     # working before anything of the turn
                last = [e for e in events if e["kind"] == "status"][-1]
                if "msg_has" in case:
                    self.assertIn(case["msg_has"], last.get("msg", ""), events)
                if last["state"] == "blocked":
                    errors = [e for e in events if e["kind"] == "error"]
                    self.assertEqual(last.get("msg"), status.one_line(errors[-1]["cause"]), events)

    def test_no_status_without_the_server_feature(self):
        for harness in test_driver.HARNESSES:
            with self.subTest(harness), self.driver(harness) as (p, _):
                events = test_driver.Protocol.reply(self, p, 1)
                self.assertEqual([e for e in events if e["kind"] == "status"], [], events)


class Voice(unittest.TestCase):
    """status.StatusVoice alone: the same rules as drivers/claude/src/status.ts."""

    def test_rules(self):
        v = status.StatusVoice()
        self.assertEqual(v.opened(), [{"kind": "status", "state": "working"}])
        self.assertEqual(v.wrote({"kind": "error", "code": "session-not-found", "cause": "x", "turn": 1}), [])
        self.assertEqual(v.wrote({"kind": "error", "code": "harness", "cause": "two\nlines", "turn": 1}), [])
        self.assertEqual(v.wrote({"kind": "done", "turn": 1, "outcome": "error"}),
                         [{"kind": "status", "state": "blocked", "blocked_on": "error", "msg": "two lines"}])
        self.assertEqual(v.opened(), [{"kind": "status", "state": "working"}])
        self.assertEqual(v.wrote({"kind": "done", "turn": 2, "outcome": "stopped"}), [{"kind": "status", "state": "idle"}])
        # The harness's own work with no turn open: working, then idle; a done before it is not erased by a busy false.
        self.assertEqual(v.wrote({"kind": "busy", "busy": True}), [{"kind": "status", "state": "working"}])
        self.assertEqual(v.wrote({"kind": "busy", "busy": False}), [{"kind": "status", "state": "idle"}])
        v.opened()
        self.assertEqual(v.wrote({"kind": "done", "turn": 3, "outcome": "ok"}), [{"kind": "status", "state": "done"}])
        self.assertEqual(v.wrote({"kind": "busy", "busy": False}), [])
        # An error with no turn open says itself at once; a usage limit is credits with its reset.
        self.assertEqual(v.wrote({"kind": "error", "code": "no-credential", "cause": "Signed out."}),
                         [{"kind": "status", "state": "blocked", "blocked_on": "auth", "msg": "Signed out."}])
        v.opened()
        v.wrote({"kind": "error", "code": "usage-limit", "cause": "limit", "turn": 4, "resets_at": 7})
        self.assertEqual(v.wrote({"kind": "done", "turn": 4, "outcome": "error"}),
                         [{"kind": "status", "state": "blocked", "blocked_on": "credits", "msg": "limit", "resets_at": 7}])
        self.assertLessEqual(len(status.one_line("é" * 400).encode()), status.MAX_MSG)


if __name__ == "__main__":
    unittest.main()
