import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent


class ChildAgentsWalk(unittest.TestCase):
    """child_agents_walk.py, the trace models/RpcChildAgentsTrace.tla checks (tlc_rpc_child_agents_trace_*), runs and is
    a pure function of its arguments: the same seed writes the same trace, each seed's harness reaches every step the
    model's properties are about (a start, an end reported and one never reported, the turn's end however it ends, a
    kept host and its release, the driver's crash), and each planted fault changes the trace."""

    def walks(self, folder, runs):
        """Runs each walk (name, seed, arguments) at once, and returns each one's trace and summary by name."""
        started = {}
        for name, seed, *args in runs:
            out = Path(folder) / f"{name}.tla"
            started[name] = (out, subprocess.Popen(
                [sys.executable, "child_agents_walk.py", str(seed), "600", str(out), *args], cwd=HERE,
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True))
        done = {}
        for name, (out, proc) in started.items():
            stdout, stderr = proc.communicate(timeout=60)
            self.assertEqual(proc.returncode, 0, (name, stderr))
            done[name] = (out.read_text(), json.loads(stdout))
        return done

    def test_the_same_seed_writes_the_same_trace(self):
        with tempfile.TemporaryDirectory(dir=HERE) as folder:
            done = self.walks(folder, [("a", 1), ("b", 1)])
            self.assertEqual(done["a"][0], done["b"][0])
            self.assertTrue(done["a"][0].startswith("-" * 23 + " MODULE RpcChildAgentsTraceData "))
            self.assertEqual(done["a"][1]["harness"], "codex")

    def test_each_harness_reaches_every_step(self):
        common = ("send", "start", "finish-untold", "complete", "read", "end", "fail", "serve", "crash", "restart")
        harnesses = ("codex", "grok", "muse", "antigravity")
        with tempfile.TemporaryDirectory(dir=HERE) as folder:
            done = self.walks(folder, [(harness, seed) for seed, harness in enumerate(harnesses, 1)])
            for harness in harnesses:
                trace, summary = done[harness]
                self.assertEqual(summary["harness"], harness)
                # Antigravity's parked host is released when it does work of its own or closes; all four harnesses
                # reach reported sub-agent ends (manage_subagents kill/list for Antigravity).
                steps = common + ("release", "finish-told")
                for step in steps:
                    self.assertGreater(summary["steps"].get(step, 0), 0, (harness, step, summary))
                self.assertIn(f"TraceKeeps == {'FALSE' if harness == 'antigravity' else 'TRUE'}", trace)
                self.assertIn(f"TraceParks == {'TRUE' if harness == 'antigravity' else 'FALSE'}", trace)
                self.assertEqual("keep |-> TRUE" in trace, harness != "antigravity", harness)
                # Antigravity's new host after a stop, a failure or its own work carries the note; no other's ever does.
                self.assertEqual("noted |-> TRUE" in trace, harness == "antigravity", harness)
                # The stall timer passing: Antigravity's child with no step, and Muse's spawn admitted and never
                # started (MuseAgents.check_stalls); Codex and Grok have no timer.
                self.assertEqual(summary["steps"].get("stall", 0) > 0, harness in ("muse", "antigravity"),
                                 (harness, summary))
                # Spawn calls are Muse's alone: no other harness's trace has one, or any state the driver keeps of
                # them.
                self.assertEqual("TraceCalls == {}" in trace, harness != "muse", harness)
                for step in ("call", "callok", "callfail"):
                    self.assertEqual(summary["steps"].get(step, 0) > 0, harness == "muse", (harness, step, summary))
                if harness != "muse":
                    for field in ("waiting", "spawns", "tied", "named"):
                        self.assertNotIn(f"{field} |-> {{\"", trace.replace("{[", '{"'), (harness, field))

    def test_muses_walks_reach_the_states_of_its_spawn_calls(self):
        # The seeds tests/driver/CMakeLists.txt checks for Muse (tlc_rpc_child_agents_trace_seed_3, _7 and _11). A
        # trace check that never reaches a state says nothing of it, so each seed must reach every one of: a call
        # tied by another of its task name; a tied call that fails, stalling nothing; a call that fails alone and
        # stalls the item it made; a failed call with nothing to stall; and a stalled item reported again unchanged,
        # which stays stalled. Between them they reach three calls tied at once, and a stalled item brought back by
        # a change of its status.
        seeds = (3, 7, 11)
        each = ("call-tied", "fail-tied", "fail-stalled", "fail-alone", "report-unchanged")
        with tempfile.TemporaryDirectory(dir=HERE) as folder:
            done = self.walks(folder, [(f"muse-{seed}", seed) for seed in seeds])
            total = {}
            for seed in seeds:
                trace, summary = done[f"muse-{seed}"]
                self.assertEqual(summary["harness"], "muse")
                for state in each:
                    self.assertGreater(summary["reached"].get(state, 0), 0, (seed, state, summary))
                for state, count in summary["reached"].items():
                    total[state] = total.get(state, 0) + count
                # The driver's state of them is in the trace TLC compares (RpcChildAgentsTrace.tla TraceMatches).
                for field in ('waiting |-> {"', 'spawns |-> {[call |-> "', 'tied |-> {"', 'named |-> {"',
                              'stalled |-> {"', 'w |-> TRUE'):
                    self.assertIn(field, trace, (seed, field))
            for state in ("three-tied", "report-revived"):
                self.assertGreater(total.get(state, 0), 0, (state, total))

    def test_a_fault_changes_the_trace(self):
        faults = (("zero-on-success", 1), ("blind", 1), ("park-reap", 4), ("no-note", 4), ("ignore-kill", 4),
                  ("untied", 3), ("revive", 3))
        with tempfile.TemporaryDirectory(dir=HERE) as folder:
            done = self.walks(folder, [("good-1", 1), ("good-3", 3), ("good-4", 4)]
                              + [(fault, seed, f"--faulty-{fault}") for fault, seed in faults])
            for fault, seed in faults:
                self.assertNotEqual(done[f"good-{seed}"][0], done[fault][0], fault)


if __name__ == "__main__":
    unittest.main()
