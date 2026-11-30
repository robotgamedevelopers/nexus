import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent


class TurnWalk(unittest.TestCase):
    """turn_walk.py, the trace models/TurnStopTrace.tla checks (the nightly's tlc_turn_stop_trace_*), runs and is a pure
    function of its arguments: the same seed writes the same trace, the walk reaches every step of the turn, its
    steering and its stop, and each planted fault changes the trace."""

    def walk(self, folder, name, *args):
        out = Path(folder) / name
        done = subprocess.run([sys.executable, "turn_walk.py", "1", "600", str(out), *args], cwd=HERE,
                              capture_output=True, text=True, timeout=60)
        self.assertEqual(done.returncode, 0, done.stderr)
        return out.read_text(), json.loads(done.stdout)

    def test_the_same_seed_writes_the_same_trace(self):
        with tempfile.TemporaryDirectory(dir=HERE) as folder:
            first, summary = self.walk(folder, "a.tla")
            second, _ = self.walk(folder, "b.tla")
            self.assertEqual(first, second)
            self.assertTrue(first.startswith("-" * 25 + " MODULE TurnStopTraceData "))
            for step in ("start", "queue", "tool", "tool-ends", "spawn", "agent-ends", "steer", "accept", "refuse",
                         "complete", "finish", "press", "arrive", "cancel", "reap"):
                self.assertGreater(summary["steps"].get(step, 0), 0, (step, summary))

    def test_a_fault_changes_the_trace(self):
        with tempfile.TemporaryDirectory(dir=HERE) as folder:
            good, _ = self.walk(folder, "a.tla")
            for fault in ("ends-unanswered", "interrupt-kills", "tool-survives"):
                bad, _ = self.walk(folder, f"{fault}.tla", f"--faulty-{fault}")
                self.assertNotEqual(good, bad, fault)


if __name__ == "__main__":
    unittest.main()
