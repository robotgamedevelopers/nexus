"""The harness smoke: each harness the rpc driver runs, started against its offline fake (fake_harness.py) with every
tool binding on, must build its toolbox from the driver's own MCP server (initialize, tools/list over the socket the
driver gives the harness) and answer a turn. A harness builds its toolbox as a session opens, and one tool it refuses
ends the session before any turn (Emma, 2026-12-01: "building toolbox: tool mcp_nexus_project_nexus_sprint advertises
an invalid parameter schema"). The fake refuses as the harness does (fake_harness.toolbox: Antigravity, a pattern Go's
regexp lacks; every harness, arguments that are not an object). Offline: the fake is a local process, the tools are
listed and never called, and nothing leaves the machine.

The harnesses with an offline fake are the four of HARNESSES; the Claude driver's own fake harness and its listing are
drivers/claude's (test/unit/sprint.test.ts and the tool-schemas job). What is missing for a harness is said in
docs/ci-tiers.md, "The harness smoke"."""

import json
import unittest
from unittest import mock

import test_driver
from test_driver import HARNESSES

# Every binding the server line can give (driver.py, the "server" kind): the helpers are never run, only listed.
_X = "/nonexistent/nexus-smoke"
SERVER = {"features": ["native-bus", "bus-status"], "roadmap": _X, "toolkit": _X, "nova": _X, "sandbox": _X,
          "toolPrincipal": "ada", "sprint": _X, "sprintServices": _X, "cairn": _X, "cairnStore": _X,
          "reserve": _X, "reserveContext": _X, "vault": _X, "vaultContext": _X, "fleetConfig": _X, "fleetStore": _X}
# nexus_sprint's action pattern as it shipped on 2026-11-30.
LOOKAHEAD = r"^(?!(?:run|worker|dash)(?: |$))[a-z][a-z-]{0,31}( [a-z][a-z-]{0,31}){0,2}$"


class HarnessSmoke(unittest.TestCase):
    # The driver's own test harness (test_driver.Protocol), borrowed so its tests are not run here again.
    driver = test_driver.Protocol.driver
    read = staticmethod(test_driver.Protocol.read)
    send = staticmethod(test_driver.Protocol.send)
    reply = test_driver.Protocol.reply

    def turn(self, harness):
        with self.driver(harness) as (p, account):
            self.send(p, "server", **SERVER)
            events = self.reply(p, 1)
            listed = json.loads((account / "toolbox.json").read_text()) if (account / "toolbox.json").exists() else []
            return events, listed

    def test_every_harness_builds_its_toolbox_from_the_driver_and_answers(self):
        for harness in HARNESSES:
            with self.subTest(harness=harness):
                events, listed = self.turn(harness)
                self.assertEqual(events[-1]["outcome"], "ok", events)
                self.assertEqual([e["delta"] for e in events if e["kind"] == "text"], ["Reply ✅"])
                for name in ("nexus_sprint", "nexus_bus_send", "nexus_bus_status", "nexus_roadmap", "nexus_tools",
                             "nexus_cairn", "nexus_reserve", "nexus_secrets", "nexus_config", "nexus_fleet"):
                    self.assertIn(name, listed)

    def test_a_schema_antigravity_refuses_stops_its_turn(self):
        # The reversed witness: the pattern of 2026-11-30 planted in nexus_sprint, and Antigravity's toolbox refused,
        # so no turn runs, as it did for Emma; the harnesses that take it still answer.
        with mock.patch.dict("os.environ", {"NEXUS_TEST_PLANT_SPRINT_PATTERN": LOOKAHEAD}):
            events, listed = self.turn("antigravity")
            self.assertIn("nexus_sprint", listed)
            self.assertNotEqual(events[-1]["outcome"], "ok", events)
            self.assertEqual([e for e in events if e["kind"] == "text"], [])
            events, _ = self.turn("codex")
            self.assertEqual(events[-1]["outcome"], "ok", events)


if __name__ == "__main__":
    unittest.main()
