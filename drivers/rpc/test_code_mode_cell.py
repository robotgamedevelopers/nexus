"""What Nexus sees of a Codex code-mode cell (the `exec` tool's JavaScript) that outlives its turn.

Recorded from Codex 0.167.2's app server against a scripted Responses API (fixtures/codex-0.167.2-code-mode-cell.json):
the AI starts a cell that runs a nested `tools.exec_command` every two seconds; the cell yields after a second and the
turn ends with it running. The app server tells no one: no item names the cell, the thread goes idle, and nothing at all
comes between the turns; the cell's next nested command runs only once the next turn has begun. So the driver cannot
count a cell, and need not: a turn that ends with nothing it counts reaps the app server, and the cell with it, before
its done (driver.Turn, `keep`), and one it keeps it says busy for (models/RpcWake.tla TurnEndWith). Either way no cell
runs while the driver says idle and not busy, which is what the server's retire-at-idle for Codex rests on
(src/server/drivers.h kRetireAtIdleHarnesses; models/Supervisor.tla reports).
"""

import json
import unittest

from nexus_rpc import backends, driver

import test_driver   # its Protocol's helpers, not its tests (a name imported here would be collected again)

FIXTURES = test_driver.HERE / "fixtures"


def calls(pairs):
    return [{"method": method, "params": params} for method, params in pairs]


class CodeModeCell(unittest.TestCase):
    driver = test_driver.Protocol.driver
    read = staticmethod(test_driver.Protocol.read)
    send = staticmethod(test_driver.Protocol.send)
    reply = test_driver.Protocol.reply

    def setUp(self):
        self.recorded = json.loads((FIXTURES / "codex-0.167.2-code-mode-cell.json").read_text())

    def test_the_app_server_reports_no_cell(self):
        r = self.recorded
        # Nothing between the turns, though the cell ran on: its nested commands after the first (tick 1 on) ran only
        # once the next turn had begun.
        self.assertEqual(r["after_turn"], [])
        self.assertGreaterEqual(r["ticks_s"][1] * 1000, r["turn2_start_ms"] - 1000)
        self.assertLess(r["ticks_s"][0] * 1000, r["turn_end_ms"])
        # No item of either turn is the cell: only the prompt, the cell's nested commands and the AI's message.
        kinds = {p["item"]["type"] for m, p in r["notifications"] + r["next_turn"] if m.startswith("item/")}
        self.assertEqual(kinds, {"userMessage", "commandExecution", "agentMessage"})
        # The thread is idle at the turn's end, the cell running.
        statuses = [p["status"]["type"] for m, p in r["notifications"] if m == "thread/status/changed"]
        self.assertEqual(statuses[-1], "idle")
        # codex_programs sees the nested command of the first turn start and end within it: nothing runs at its end.
        seen = []
        turn = type("Turn", (), {"program": lambda self, key, running: seen.append((key, running))})()
        for method, params in r["notifications"]:
            backends.codex_programs(turn, backends.CodexAgents("provider-session"), method, params)
        running = {}
        for key, on in seen:
            running[key] = on
        self.assertFalse(any(running.values()), seen)

    def test_a_turn_that_leaves_a_cell_reaps_the_app_server(self):
        # The recorded turn replayed through the driver: no child agents or programs counted at its end, never busy,
        # and the next turn runs on a new app server (a second initialize): the one the cell ran in was ended before
        # the first turn's done.
        with self.driver("codex") as (p, home):
            (home / "codex-events.json").write_text(json.dumps(calls(self.recorded["notifications"])))
            events = self.reply(p, 1)
            self.assertEqual(events[-1]["outcome"], "ok", events)
            counts = [e["count"] for e in events if e["kind"] == "child-agents"]
            self.assertTrue(not counts or counts[-1] == 0, events)
            self.assertNotIn({"kind": "busy", "busy": True}, events)
            (home / "codex-events.json").unlink()
            events = self.reply(p, 2)
            self.assertEqual(events[-1]["outcome"], "ok", events)
            methods = (home / "methods.log").read_text().splitlines()
            self.assertEqual(methods.count("initialize"), 2, methods)

    def test_a_kept_app_server_is_said_busy(self):
        # The contrast (fixtures/codex-0.167.2-background-program.json): a program still running at the turn's end is
        # counted, the app server is kept for it and said busy before the done, and the next turn runs on the same one.
        recorded = json.loads((FIXTURES / "codex-0.167.2-background-program.json").read_text())
        with self.driver("codex") as (p, home):
            (home / "codex-events.json").write_text(json.dumps(calls(recorded["notifications"])))
            events = self.reply(p, 1)
            self.assertEqual(events[-1]["outcome"], "ok", events)
            self.assertEqual([e["count"] for e in events if e["kind"] == "child-agents"], [1])
            self.assertEqual(events[-2], {"kind": "busy", "busy": True})
            (home / "codex-events.json").unlink()
            events = self.reply(p, 2)
            self.assertEqual(events[-1]["outcome"], "ok", events)
            methods = (home / "methods.log").read_text().splitlines()
            self.assertEqual(methods.count("initialize"), 1, methods)

    def test_every_harness_is_reaped_at_a_turn_end_with_nothing_counted(self):
        # The rule the server's retire-at-idle rests on, for each harness of the rpc driver: a turn that ends with no
        # child agent or program counted ends the harness's process before its done, never said busy; the next turn
        # starts another (a second initialize). Antigravity is parked instead (driver.PARKS): its process stays with
        # nothing on it, never said busy, and the next turn runs in it; Turn.parked_idle ends it the moment it does
        # work of its own, so a retirement at idle still cuts nothing (models/RpcChildAgents.tla ParkedQuiet).
        for harness in test_driver.HARNESSES:
            with self.subTest(harness=harness), self.driver(harness) as (p, home):
                for turn in (1, 2):
                    events = self.reply(p, turn)
                    self.assertEqual(events[-1]["outcome"], "ok", events)
                    self.assertNotIn({"kind": "busy", "busy": True}, events)
                methods = (home / "methods.log").read_text().splitlines()
                self.assertEqual(methods.count("initialize"), 1 if harness in driver.PARKS else 2, methods)
                self.assertEqual(harness in backends.IDLE, harness != "antigravity")


if __name__ == "__main__":
    unittest.main()
