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

    def test_a_fault_changes_the_trace(self):
        faults = (("zero-on-success", 1), ("blind", 1), ("park-reap", 4), ("no-note", 4), ("ignore-kill", 4))
        with tempfile.TemporaryDirectory(dir=HERE) as folder:
            done = self.walks(folder, [("good-1", 1), ("good-4", 4)]
                              + [(fault, seed, f"--faulty-{fault}") for fault, seed in faults])
            for fault, seed in faults:
                self.assertNotEqual(done[f"good-{seed}"][0], done[fault][0], fault)


if __name__ == "__main__":
    unittest.main()
